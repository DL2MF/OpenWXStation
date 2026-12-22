// ===============================================================
//  OpenWX Weather Station - LilyGO T-Display S3
//  (C) DL2MF - based on the T-Display S3 weather station by Volos Projects
//  Weather data: Open-Meteo (no API key)   Config: SPIFFS /config.yaml
//  Web configuration: http://<ip>/  or  http://<hostname>.local/
//
//  Buttons
//    KEY  (GPIO14, button 1) short: next page (weather 1-4 / radiosonde / system info / boot screen)
//                            hold 2 s + release: next brightness level
//                            hold 5 s: radiosonde toggle time 5 s <-> 10 s (saved to config.yaml)
//    BOOT (GPIO0, button 2)  short: refresh weather + radiosondes now     long (3 s): WiFi setup portal
//    Hold BOOT while the board starts -> erase stored WiFi credentials
// ===============================================================
#include <WiFi.h>
#include <WiFiManager.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <TFT_eSPI.h>
#include <time.h>

// loop() runs the web server; the receiver test and JSON building need more than the default 8 kB
SET_LOOP_TASK_STACK_SIZE(16 * 1024);

#include "src/config.h"
#include "src/buttons.h"
#include "src/webconfig.h"
#include "src/sondeapi.h"
#include "src/tinyFont.h"
#include "src/midleFont.h"
#include "src/bigFont.h"
#include "src/font18.h"

#define FW_VERSION "1.7.2"

// ---- T-Display S3 pins ----
#define PIN_POWER_ON 15   // LCD + battery power rail
#define PIN_LCD_BL 38     // backlight (PWM)
#define PIN_BAT_ADC 4     // battery voltage / 2
#define PIN_BUTTON_BOOT 0
#define PIN_BUTTON_KEY 14

// ---- OpenWX colours (same as OpenWXTTGO boot screen / web UI) ----
#define COL_OPENWX 0x4D3F  // #4DA6FF
#define COL_WHITE 0xFFFF
#define COL_GREY 0xA514    // #A0A0A0

#define MAX_HISTORY 24
#define NUM_PAGES 7
#define PAGE_WEATHER 0   // screen 1: classic weather station
#define PAGE_WX2 1       // screen 2: data tiles
#define PAGE_WX3 2       // screen 3: temperature + humidity graphs
#define PAGE_WX4 3       // screen 4: pressure + wind graphs
#define PAGE_SONDE 4
#define PAGE_INFO 5
#define PAGE_BOOT 6      // boot / logo screen (display.boot_screen)
#define COL_BAR 0x18E3     // #1C1C1C status bars
#define COL_ORANGE 0xFD20
#define COL_RED 0xF9A6

TFT_eSPI tft = TFT_eSPI();
TFT_eSprite sprite = TFT_eSprite(&tft);
TFT_eSprite errSprite = TFT_eSprite(&tft);
TFT_eSprite prevSprite = TFT_eSprite(&tft);  // last radiosonde frame (slide animation)
TFT_eSprite animSprite = TFT_eSprite(&tft);  // composed animation frame
bool animOk = false;
TFT_eSprite* lastFrame = nullptr;  // what the display shows now (for the web "Device screen")

void pushFrame(TFT_eSprite& spr) {
  spr.pushSprite(0, 0);
  lastFrame = &spr;
}

// radiosonde page rotation
#define SONDE_DWELL_MS (cfg.toggleS * 1000UL)        // each active sonde stays this long (display.toggle_s)
#define SONDE_ANIM_MS 450                              // slide transition
#define SONDE_SUMMARY_MS (cfg.toggleS * 1000UL + 3000) // summary table at the end of the rotation
static const char* SUMMARY_KEY = "#summary";
char shownSerial[20] = "";
unsigned long shownSince = 0, animStart = 0;
bool animating = false;

Button btnBoot(PIN_BUTTON_BOOT, 3000);        // short: refresh, 3 s: WiFi portal
Button btnKey(PIN_BUTTON_KEY, 2000, 5000);   // short: next page, 2 s: brightness, 5 s: toggle time

// ---- weather data ----
struct WeatherData {
  bool valid = false;
  float temperature = 0, humidity = 0, pressure = 0, wind = 0;
  int code = -1;
  int isDay = -1;                    // Open-Meteo is_day: 1 day, 0 night, -1 unknown
  float feels = NAN, gusts = NAN, windDir = NAN, precip = NAN, cloud = NAN;  // screen 2
  float hist[MAX_HISTORY] = {0};     // temperature (device graph)
  float histHum[MAX_HISTORY] = {0};  // aligned with hist[], NAN = missing (web graphs)
  float histPres[MAX_HISTORY] = {0};
  float histWind[MAX_HISTORY] = {0};
  int histN = 0;
  float minT = 0, maxT = 0;
  time_t updated = 0;
} wx;

// ---- UI state ----
#define bck TFT_BLACK
unsigned short grays[13];

String Wmsg = "Initializing weather station...";
String cfgStatus;
int ani = 164;
int tickerWidth = 400;
int page = 0;
int updateCount = 0;
bool fetchNow = true;
unsigned long lastFetchMs = 0, nextFetchDelayMs = 0, lastFrameMs = 0;
String lastError;

String toastText;
unsigned long toastUntil = 0;
unsigned long rebootAt = 0;
// network watchdog state (see networkWatchdog())
unsigned long netOkMs = 0;         // last successful outbound request (weather)
int netFailStreak = 0;             // weather failures in a row
unsigned long wifiDownSince = 0, lastRecoverMs = 0, lastBeatMs = 0;
int wifiRecoveries = 0;
unsigned long bootScreenStart = 0;

// Extra fields on the WiFiManager setup page (initial setup of the location)
WiFiManagerParameter wmHeader("<hr><b>OpenWX location</b><br><small>Coordinates can also be searched later on the web page.</small>");
WiFiManagerParameter wmName("loc_name", "Location name", "", 20);
WiFiManagerParameter wmLat("loc_lat", "Latitude (e.g. 52.5200)", "", 12);
WiFiManagerParameter wmLon("loc_lon", "Longitude (e.g. 13.4050)", "", 12);

int userBrightness = 130;
int appliedBrightness = -1;
bool nightActive = false, nightOverride = false;

// ---- forward declarations (Arduino IDE generates them, plain builds need them) ----
bool pageEnabled(int p);
void nextPage();

// ===============================================================
//  helpers
// ===============================================================
static String S(const std::string& s) { return String(s.c_str()); }

void setBacklight(int value) {
  value = constrain(value, 0, 255);
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWrite(PIN_LCD_BL, value);
#else
  ledcWrite(0, value);
#endif
  appliedBrightness = value;
}

void initBacklight() {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcAttach(PIN_LCD_BL, 10000, 8);
#else
  ledcSetup(0, 10000, 8);
  ledcAttachPin(PIN_LCD_BL, 0);
#endif
}

bool timeValid() { return time(nullptr) > 1700000000; }  // after Nov 2023 -> NTP synced

String fmtTime(const char* fmt, time_t t = 0) {
  if (!timeValid()) return "--:--";
  if (t == 0) t = time(nullptr);
  struct tm tmv;
  localtime_r(&t, &tmv);
  char buf[32];
  strftime(buf, sizeof(buf), fmt, &tmv);
  return String(buf);
}

int localHour() {
  time_t t = time(nullptr);
  struct tm tmv;
  localtime_r(&t, &tmv);
  return tmv.tm_hour;
}

void showToast(const String& text, unsigned long ms = 1500) {
  toastText = text;
  toastUntil = millis() + ms;
}

float batteryVolts() { return analogReadMilliVolts(PIN_BAT_ADC) * 2.0f / 1000.0f; }

const char* weatherText(int code) {
  switch (code) {
    case 0: return "Clear sky";
    case 1: return "Mainly clear";
    case 2: return "Partly cloudy";
    case 3: return "Overcast";
    case 45: case 48: return "Fog";
    case 51: case 53: case 55: return "Drizzle";
    case 56: case 57: return "Freezing drizzle";
    case 61: return "Light rain";
    case 63: return "Rain";
    case 65: return "Heavy rain";
    case 66: case 67: return "Freezing rain";
    case 71: return "Light snow";
    case 73: return "Snow";
    case 75: return "Heavy snow";
    case 77: return "Snow grains";
    case 80: case 81: case 82: return "Rain showers";
    case 85: case 86: return "Snow showers";
    case 95: return "Thunderstorm";
    case 96: case 99: return "Thunderstorm, hail";
    default: return "--";
  }
}

void setTicker(const String& msg) {
  Wmsg = msg;
  tickerWidth = errSprite.textWidth(Wmsg);
}

// ===============================================================
//  OpenWX logo + boot screen (layout follows OpenWXTTGO welcome())
// ===============================================================
// WiFi glyph: three arcs and a dot, vertex at (cx, baseY), outer radius r.
void drawWifiIcon(TFT_eSPI& g, int cx, int baseY, int r, uint16_t col) {
  int rs[3] = {r, (r * 7) / 10, (r * 42) / 100};
  int th = max(2, r / 6);
  int dot = max(2, r / 7);
  for (int dy = -dot; dy <= r; dy++) {
    for (int dx = -r; dx <= r; dx++) {
      int adx = dx < 0 ? -dx : dx;
      int d2 = dx * dx + dy * dy;
      bool on = (d2 <= dot * dot);
      if (!on && dy >= 0 && dy * 10 >= adx * 9) {
        for (int k = 0; k < 3; k++) {
          int rr = rs[k];
          if (d2 <= rr * rr && d2 >= (rr - th) * (rr - th)) {
            on = true;
            break;
          }
        }
      }
      if (on) g.drawPixel(cx + dx, baseY - dy, col);
    }
  }
}

// Boot screen: "Open" (blue) "WX" (white) [WiFi] "Station" (blue), credits, status bar.
// Rendered into the sprite only; drawBootScreen() (start-up) and drawBootPage() push it.
void renderBootScreen(const String& status) {
  TFT_eSprite& s = sprite;
  s.fillSprite(TFT_BLACK);

  const int gap = 6, ir = 19, iw = (ir * 3) / 2 + 2, y = 12;
  s.loadFont(tinyFont);
  int w1 = s.textWidth("Open"), w2 = s.textWidth("WX"), w3 = s.textWidth("Station");
  int x = (320 - (w1 + w2 + gap + iw + gap + w3)) / 2;
  s.setTextDatum(TL_DATUM);
  s.setTextColor(COL_OPENWX, TFT_BLACK);
  s.drawString("Open", x, y);
  x += w1;
  s.setTextColor(COL_WHITE, TFT_BLACK);
  s.drawString("WX", x, y);
  x += w2 + gap;
  drawWifiIcon(s, x + iw / 2, y + 33, ir, COL_OPENWX);  // y + 33 = text baseline (tinyFont ascent 35)
  x += iw + gap;
  s.setTextColor(COL_OPENWX, TFT_BLACK);
  s.drawString("Station", x, y);
  s.unloadFont();

  s.setTextDatum(TC_DATUM);
  s.setTextColor(COL_GREY, TFT_BLACK);
  s.drawString("Weather display for LilyGO T-Display S3", 160, 56, 1);

  s.loadFont(font18);
  s.setTextColor(COL_WHITE, TFT_BLACK);
  s.drawString("Copyright (C) by DL2MF@darc.de", 160, 74);
  s.unloadFont();
  s.setTextColor(COL_GREY, TFT_BLACK);
  s.drawString("Based on T-Display S3 weather station", 160, 98, 2);
  s.drawString("by Volos Projects", 160, 114, 2);
  s.drawString("Weather data by Open-Meteo.com", 160, 130, 2);

  // status bar
  s.fillRect(0, 152, 320, 18, COL_BAR);
  s.setTextDatum(ML_DATUM);
  s.setTextColor(grays[4], COL_BAR);
  s.drawString("v" FW_VERSION, 6, 161, 2);
  s.setTextDatum(MR_DATUM);
  s.setTextColor(COL_OPENWX, COL_BAR);
  s.drawString(status, 314, 161, 2);
  s.setTextDatum(TL_DATUM);
}

void drawBootScreen(const String& status) {
  renderBootScreen(status);
  pushFrame(sprite);
  Serial.println("[BOOT] " + status);
}

void drawToast();
// Boot screen as a normal page at the end of the manual page cycle
void drawBootPage() {
  renderBootScreen(WiFi.status() == WL_CONNECTED ? S(cfg.hostname) + "  " + WiFi.localIP().toString()
                                                 : String("WiFi disconnected"));
  drawToast();
  pushFrame(sprite);
}

// ===============================================================
//  brightness / night mode
// ===============================================================
bool isNightTime() {
  if (cfg.nightFrom == cfg.nightTo || !timeValid()) return false;
  int h = localHour();
  if (cfg.nightFrom < cfg.nightTo) return h >= cfg.nightFrom && h < cfg.nightTo;
  return h >= cfg.nightFrom || h < cfg.nightTo;  // over midnight, e.g. 22..6
}

void updateBrightness() {
  bool night = isNightTime();
  if (night != nightActive) {  // day/night switch resets a manual override
    nightActive = night;
    nightOverride = false;
  }
  int target = (nightActive && !nightOverride) ? cfg.nightBrightness : userBrightness;
  if (target != appliedBrightness) setBacklight(target);
}

void cycleBrightness() {
  int next = cfg.brightnessLevels[0];
  for (int i = 0; i < cfg.brightnessLevelCount; i++) {
    if (cfg.brightnessLevels[i] > appliedBrightness) {
      next = cfg.brightnessLevels[i];
      break;
    }
  }
  userBrightness = next;
  if (nightActive) nightOverride = true;
  updateBrightness();
  showToast("Brightness " + String(next * 100 / 255) + "%");
}

// ===============================================================
//  weather
// ===============================================================
String buildUrl() {
  String u = S(cfg.apiUrl);
  u += (u.indexOf('?') < 0) ? "?" : "&";
  u += "latitude=" + String(cfg.latitude, 4) + "&longitude=" + String(cfg.longitude, 4);
  const char* presVar = cfg.pressureMsl ? "pressure_msl" : "surface_pressure";
  u += "&current=temperature_2m,relative_humidity_2m,wind_speed_10m,weather_code,is_day,"
       "apparent_temperature,precipitation,cloud_cover,wind_direction_10m,wind_gusts_10m,";
  u += presVar;
  u += "&hourly=temperature_2m,relative_humidity_2m,wind_speed_10m,";
  u += presVar;
  u += "&past_hours=" + String(cfg.historyHours) + "&forecast_hours=1";
  u += cfg.imperial ? "&temperature_unit=fahrenheit&wind_speed_unit=mph&precipitation_unit=inch" : "&wind_speed_unit=ms";
  return u;
}

bool getData() {
  if (WiFi.status() != WL_CONNECTED) {
    lastError = "WiFi disconnected";
    setTicker("#" + lastError + "  #retry in " + String(cfg.retryIntervalS) + " s");
    return false;
  }

  String url = buildUrl();
  Serial.println("[WX] GET " + url);

  HTTPClient http;
  WiFiClientSecure secure;
  bool ok = false;
  http.setTimeout(8000);
  http.setConnectTimeout(5000);
  if (url.startsWith("https")) {
    secure.setInsecure();  // no certificate pinning - fine for public weather data
    http.begin(secure, url);
  } else {
    http.begin(url);
  }

  int code = http.GET();
  if (code == 200) {
    String payload = http.getString();
    DynamicJsonDocument doc(16384);
    DeserializationError err = deserializeJson(doc, payload);
    if (!err) {
      JsonObject cur = doc["current"];
      wx.temperature = cur["temperature_2m"] | 0.0f;
      wx.humidity = cur["relative_humidity_2m"] | 0.0f;
      wx.pressure = cur[cfg.pressureMsl ? "pressure_msl" : "surface_pressure"] | 0.0f;
      wx.wind = cur["wind_speed_10m"] | 0.0f;
      wx.code = cur["weather_code"] | -1;
      wx.isDay = cur["is_day"].isNull() ? -1 : (cur["is_day"].as<int>() ? 1 : 0);
      auto fv = [](JsonVariant v) { return v.isNull() ? NAN : v.as<float>(); };
      wx.feels = fv(cur["apparent_temperature"]);
      wx.precip = fv(cur["precipitation"]);
      wx.cloud = fv(cur["cloud_cover"]);
      wx.windDir = fv(cur["wind_direction_10m"]);
      wx.gusts = fv(cur["wind_gusts_10m"]);

      // temperature history for the bar graph (last N hourly values)
      JsonArray h = doc["hourly"]["temperature_2m"];
      JsonArray hh = doc["hourly"]["relative_humidity_2m"];
      JsonArray hp = doc["hourly"][cfg.pressureMsl ? "pressure_msl" : "surface_pressure"];
      JsonArray hw = doc["hourly"]["wind_speed_10m"];
      auto val = [](JsonArray a, int i) { return (a.isNull() || i >= (int)a.size() || a[i].isNull()) ? NAN : a[i].as<float>(); };
      int total = h.size();
      int start = max(0, total - cfg.historyHours);
      wx.histN = 0;
      for (int i = start; i < total && wx.histN < MAX_HISTORY; i++) {
        if (h[i].isNull()) continue;
        wx.histHum[wx.histN] = val(hh, i);
        wx.histPres[wx.histN] = val(hp, i);
        wx.histWind[wx.histN] = val(hw, i);
        wx.hist[wx.histN++] = h[i].as<float>();
      }
      if (wx.histN > 0) {
        wx.minT = wx.maxT = wx.hist[0];
        for (int i = 1; i < wx.histN; i++) {
          wx.minT = min(wx.minT, wx.hist[i]);
          wx.maxT = max(wx.maxT, wx.hist[i]);
        }
      }

      wx.valid = true;
      wx.updated = time(nullptr);
      lastError = "";
      ok = true;
      setTicker("#" + S(cfg.locationName) + "  #" + weatherText(wx.code) + "  #Updated " +
                fmtTime("%H:%M") + "  #Open-Meteo");
      Serial.printf("[WX] %.1f  %.0f%%  %.0f hPa  %.1f wind  code %d  history %d\n", wx.temperature,
                    wx.humidity, wx.pressure, wx.wind, wx.code, wx.histN);
    } else {
      lastError = String("JSON error: ") + err.c_str();
    }
  } else {
    lastError = (code < 0) ? "HTTP " + http.errorToString(code) : "HTTP error " + String(code);
  }
  http.end();

  if (!ok) {
    Serial.println("[WX] " + lastError);
    setTicker("#" + lastError + "  #retry in " + String(cfg.retryIntervalS) + " s");
  }
  return ok;
}

// ===============================================================
//  WiFi
// ===============================================================
void configModeCallback(WiFiManager* wm) {
  setBacklight(max(userBrightness, 60));
  tft.fillScreen(TFT_BLACK);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.drawString("WiFi setup mode", 10, 10, 4);
  tft.drawString("Join WiFi:  " + wm->getConfigPortalSSID(), 10, 50, 2);
  tft.drawString("Password:   " + (cfg.apPassword.empty() ? String("(open)") : S(cfg.apPassword)), 10, 70, 2);
  tft.drawString("Open:       http://192.168.4.1", 10, 90, 2);
  tft.drawString("Timeout " + String(cfg.portalTimeoutS) + " s", 10, 130, 2);
  Serial.println("[WIFI] Config portal started: " + wm->getConfigPortalSSID());
}

// Location entered on the WiFiManager page -> config.yaml
void saveParamsCallback() {
  SimpleYaml y;
  if (strlen(wmName.getValue())) y.set("location.name", wmName.getValue());
  if (strlen(wmLat.getValue())) y.set("location.latitude", wmLat.getValue());
  if (strlen(wmLon.getValue())) y.set("location.longitude", wmLon.getValue());
  if (y.entries().empty()) return;
  cfg.applyYaml(y);
  saveConfig();
  Serial.printf("[WIFI] Location from setup portal: %s (%.4f, %.4f)\n", cfg.locationName.c_str(), cfg.latitude,
                cfg.longitude);
}

void setupWiFiManager(WiFiManager& wm) {
  static char lat[16], lon[16];
  snprintf(lat, sizeof(lat), "%.4f", cfg.latitude);
  snprintf(lon, sizeof(lon), "%.4f", cfg.longitude);
  wmName.setValue(cfg.locationName.c_str(), 20);
  wmLat.setValue(lat, 12);
  wmLon.setValue(lon, 12);
  wm.addParameter(&wmHeader);
  wm.addParameter(&wmName);
  wm.addParameter(&wmLat);
  wm.addParameter(&wmLon);
  wm.setSaveParamsCallback(saveParamsCallback);
  wm.setTitle("OpenWX Weather Station");
  wm.setHostname(cfg.hostname.c_str());
  wm.setAPCallback(configModeCallback);
  wm.setConfigPortalTimeout(cfg.portalTimeoutS);
}

const char* apPass() { return cfg.apPassword.empty() ? nullptr : cfg.apPassword.c_str(); }

void startPortalOnDemand() {
  Serial.println("[WIFI] Portal requested by button");
  stopWebServer();  // WiFiManager needs port 80
  WiFiManager wm;
  setupWiFiManager(wm);
  wm.startConfigPortal(cfg.apName.c_str(), apPass());  // blocks until saved or timeout
  tft.fillScreen(TFT_BLACK);
  fetchNow = true;
  appliedBrightness = -1;  // re-apply brightness
  WiFi.setSleep(false);
  if (WiFi.status() == WL_CONNECTED) startWebServer();
}

// ===============================================================
//  web page hooks (see webconfig.h)
// ===============================================================
String webStatusJson() {
  DynamicJsonDocument d(8192);
  d["fw"] = FW_VERSION;
  d["location"] = cfg.locationName.c_str();
  d["ssid"] = WiFi.SSID();
  d["rssi"] = WiFi.RSSI();
  d["ip"] = WiFi.localIP().toString();
  d["hostname"] = cfg.hostname.c_str();
  d["time"] = fmtTime("%Y-%m-%d %H:%M:%S");
  d["uptime"] = millis() / 1000;
  d["updates"] = updateCount;
  d["error"] = lastError;
  d["battery"] = batteryVolts();
  d["heap"] = ESP.getFreeHeap() / 1024;
  d["psram"] = ESP.getFreePsram() / 1024;
  JsonObject w = d.createNestedObject("weather");
  w["valid"] = wx.valid;
  w["temperature"] = wx.temperature;
  w["humidity"] = wx.humidity;
  w["pressure"] = wx.pressure;
  w["wind"] = wx.wind;
  w["condition"] = weatherText(wx.code);
  w["tunit"] = cfg.imperial ? "F" : "C";
  w["wunit"] = cfg.imperial ? "mph" : "m/s";
  if (wx.valid) w["updated"] = fmtTime("%H:%M:%S", wx.updated);

  w["code"] = wx.code;
  w["history_hours"] = cfg.historyHours;
  w["pressure_type"] = cfg.pressureMsl ? "msl" : "surface";
  if (wx.histN > 0) {
    w["min"] = wx.minT;
    w["max"] = wx.maxT;
    JsonArray h = w.createNestedArray("hist");
    JsonArray hh = w.createNestedArray("hist_hum");
    JsonArray hp = w.createNestedArray("hist_pres");
    JsonArray hw = w.createNestedArray("hist_wind");
    auto add = [](JsonArray a, float v, int dec) {
      if (std::isnan(v)) a.add(nullptr);
      else a.add(serialized(String(v, dec)));
    };
    for (int i = 0; i < wx.histN; i++) {
      add(h, wx.hist[i], 1);
      add(hh, wx.histHum[i], 0);
      add(hp, wx.histPres[i], 1);
      add(hw, wx.histWind[i], 1);
    }
  }
  if (wx.isDay >= 0) w["is_day"] = wx.isDay == 1;
  d["lat"] = cfg.latitude;
  d["lon"] = cfg.longitude;
  d["next_update_s"] = max(0L, ((long)nextFetchDelayMs - (long)(millis() - lastFetchMs)) / 1000);
  d["brightness"] = appliedBrightness;
  d["page"] = page;
  d["wifi_rssi"] = WiFi.RSSI();
  d["wifi_recoveries"] = wifiRecoveries;
  d["heap_internal"] = heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024;
  d["rx_configured"] = cfg.rxConfigured();

  SondeSummary ss = sondeApiSummary();
  JsonObject so = d.createNestedObject("sonde");
  so["enabled"] = ss.enabled;
  so["rx_online"] = ss.rxOnline;
  so["rx_total"] = ss.rxTotal;
  so["active"] = ss.active;
  so["total"] = ss.total;
  so["error"] = ss.error;
  so["valid"] = ss.valid;
  if (ss.valid) {
    so["serial"] = ss.d.serial;
    so["type"] = ss.d.type;
    so["launchsite"] = ss.d.launchsite;
    so["gateway"] = ss.rx;
    so["age_s"] = ss.ageS;
    if (!std::isnan(ss.d.freqMHz)) so["freq"] = ss.d.freqMHz;
    if (!std::isnan(ss.d.alt)) so["alt"] = ss.d.alt;
  }
  String out;
  serializeJson(d, out);
  return out;
}

void onConfigApplied() {
  configTzTime(cfg.timezone.c_str(), cfg.ntpServer.c_str());
  tft.setRotation(cfg.rotation);
  userBrightness = cfg.brightness;
  nightOverride = false;
  appliedBrightness = -1;
  cfgStatus = "saved via web page";
  fetchNow = true;  // new location / units -> fetch now
  sondeApiConfigChanged();
  if (!pageEnabled(page)) page = PAGE_WEATHER;
  showToast("Settings saved");
}

void requestWeatherRefresh() {
  fetchNow = true;
  sondeApiRequestNow();
  showToast("Refreshing...");
}

void requestReboot() { rebootAt = millis() + 800; }  // let the HTTP reply go out first

bool pageEnabled(int p) {
  if (p == PAGE_WX2) return cfg.wxScreen[2];
  if (p == PAGE_WX3) return cfg.wxScreen[3];
  if (p == PAGE_WX4) return cfg.wxScreen[4];
  if (p == PAGE_INFO) return cfg.infoScreen;
  if (p == PAGE_BOOT) return cfg.bootScreen;
  return true;
}

void nextPage() {
  for (int k = 0; k < NUM_PAGES; k++) {
    page = (page + 1) % NUM_PAGES;
    if (pageEnabled(page)) return;
  }
}

void requestNextPage() { nextPage(); }

// Current screen for the web "Device screen" (same format as OpenWXDeck GET /api/screen):
// "OWXS", u16 width, u16 height (little endian), then runs of (u16 count, u16 RGB565).
// Taken from the frame buffer in RAM - the display itself is never read back.
uint8_t* screenImage(size_t& len) {
  len = 0;
  if (!lastFrame || !lastFrame->created()) return nullptr;
  const uint16_t* px = (const uint16_t*)lastFrame->getPointer();
  const int w = lastFrame->width(), h = lastFrame->height(), total = w * h;
  // pass 1: count runs, pass 2: write them (no guessing at the buffer size)
  size_t runs = 0;
  for (int i = 0; i < total;) {
    int k = 1;
    while (i + k < total && px[i + k] == px[i] && k < 65535) k++;
    runs++;
    i += k;
  }
  len = 8 + runs * 4;
  uint8_t* out = (uint8_t*)ps_malloc(len);
  if (!out) {
    len = 0;
    return nullptr;
  }
  memcpy(out, "OWXS", 4);
  out[4] = w & 0xFF; out[5] = w >> 8; out[6] = h & 0xFF; out[7] = h >> 8;
  uint8_t* o = out + 8;
  for (int i = 0; i < total;) {
    int k = 1;
    while (i + k < total && px[i + k] == px[i] && k < 65535) k++;
    uint16_t c = (uint16_t)((px[i] >> 8) | (px[i] << 8));  // sprites keep RGB565 byte-swapped
    o[0] = k & 0xFF; o[1] = k >> 8; o[2] = c & 0xFF; o[3] = c >> 8;
    o += 4;
    i += k;
  }
  return out;
}

// ===============================================================
//  drawing
// ===============================================================
void drawToast() {
  if (millis() > toastUntil) return;
  // one or two lines ("\n"), box grows with the text (200..304 px)
  int nl = toastText.indexOf('\n');
  String l1 = nl < 0 ? toastText : toastText.substring(0, nl);
  String l2 = nl < 0 ? String() : toastText.substring(nl + 1);
  sprite.setTextDatum(MC_DATUM);
  sprite.loadFont(font18);
  int w = min(304, max(200, (int)max(sprite.textWidth(l1), sprite.textWidth(l2)) + 24));
  int h = l2.length() ? 64 : 50, y = 85 - h / 2;
  sprite.fillSmoothRoundRect(160 - w / 2, y, w, h, 6, grays[1], bck);
  sprite.setTextColor(TFT_BLACK, grays[1]);
  if (l2.length()) {
    sprite.drawString(l1, 160, y + 20);
    sprite.drawString(l2, 160, y + 44);
  } else {
    sprite.drawString(l1, 160, y + 26);
  }
  sprite.unloadFont();
  sprite.setTextDatum(TL_DATUM);
}

void drawTicker() {
  errSprite.fillSprite(grays[10]);
  errSprite.setTextColor(grays[1], grays[10]);
  errSprite.drawString(Wmsg, ani, 4);
}

static String fmtVal(float v, int dec, const char* unit = "");

// Left half of screens 1 and 2: logo, temperature, town, clock, seconds
void drawLeftPanel() {
  const char* tUnit = cfg.imperial ? "F" : "C";
  sprite.drawLine(138, 10, 138, 164, grays[6]);
  sprite.drawLine(100, 108, 134, 108, grays[6]);
  sprite.setTextDatum(TL_DATUM);

  // --- LEFT PANEL ---
  // "OpenWX" logo + "WEATHER STATION"
  sprite.loadFont(midleFont);
  sprite.setTextColor(COL_OPENWX, TFT_BLACK);
  sprite.drawString("Open", 6, 10);
  int wOpen = sprite.textWidth("Open");
  sprite.setTextColor(COL_WHITE, TFT_BLACK);
  sprite.drawString("WX", 6 + wOpen, 10);
  int wLogo = wOpen + sprite.textWidth("WX");
  sprite.unloadFont();

  sprite.loadFont(font18);
  sprite.setTextColor(grays[7], TFT_BLACK);
  sprite.drawString("TOWN:", 6, 110);
  sprite.setTextColor(grays[2], TFT_BLACK);
  sprite.drawString(tUnit, 14, 50);
  sprite.setTextColor(grays[3], TFT_BLACK);
  sprite.drawString(S(cfg.locationName), 46, 110);
  sprite.fillCircle(8, 52, 2, grays[2]);
  sprite.unloadFont();

  sprite.loadFont(tinyFont);
  sprite.setTextColor(grays[4], TFT_BLACK);
  sprite.drawString(fmtTime("%H:%M"), 6, 132);
  sprite.unloadFont();

  sprite.setTextColor(grays[3], TFT_BLACK);
  sprite.drawString("WEATHER", 12 + wLogo, 11);
  sprite.drawString("STATION", 12 + wLogo, 21);
  sprite.setTextColor(grays[7], TFT_BLACK);
  sprite.drawString("SECONDS", 92, 157);

  sprite.setTextDatum(MC_DATUM);
  sprite.loadFont(bigFont);
  sprite.setTextColor(grays[0], TFT_BLACK);
  if (wx.valid) sprite.drawFloat(wx.temperature, 1, 69, 80);
  else sprite.drawString("--.-", 69, 80);
  sprite.unloadFont();

  sprite.fillRoundRect(90, 132, 42, 22, 2, grays[2]);
  sprite.loadFont(font18);
  sprite.setTextColor(TFT_BLACK, grays[2]);
  sprite.drawString(timeValid() ? fmtTime("%S") : String("--"), 111, 144);
  sprite.unloadFont();
  sprite.setTextDatum(TL_DATUM);
}

void drawMain() {
  const char* labels[] = {"HUM %", "PRES hPa", cfg.imperial ? "WIND mph" : "WIND m/s"};
  float vals[] = {wx.humidity, wx.pressure, wx.wind};

  drawTicker();
  sprite.fillSprite(TFT_BLACK);
  drawLeftPanel();

  // --- RIGHT PANEL ---
  sprite.loadFont(font18);
  sprite.setTextColor(grays[1], TFT_BLACK);
  sprite.drawString("LAST " + String(cfg.historyHours) + " H", 144, 10);
  sprite.unloadFont();

  sprite.fillRect(144, 28, 84, 2, grays[10]);
  sprite.setTextColor(grays[3], TFT_BLACK);
  sprite.drawString("MIN:" + (wx.histN ? String(wx.minT, 1) : String("--")), 254, 10);
  sprite.drawString("MAX:" + (wx.histN ? String(wx.maxT, 1) : String("--")), 254, 20);

  sprite.fillSmoothRoundRect(144, 34, 174, 60, 3, grays[10], bck);
  sprite.drawLine(170, 39, 170, 88, TFT_WHITE);
  sprite.drawLine(170, 88, 314, 88, TFT_WHITE);

  // bar graph: up to 24 columns in 144 px, 12 levels of 4 px
  if (wx.histN > 0) {
    int colW = 144 / wx.histN;
    int barW = max(2, colW - 2);
    for (int j = 0; j < wx.histN; j++) {
      int level = 6;
      if (wx.maxT > wx.minT) level = 1 + (int)lroundf((wx.hist[j] - wx.minT) / (wx.maxT - wx.minT) * 11.0f);
      for (int i = 0; i < level; i++) sprite.fillRect(173 + j * colW, 83 - i * 4, barW, 3, grays[2]);
    }
  }

  sprite.setTextDatum(MC_DATUM);
  sprite.setTextColor(grays[2], grays[10]);
  sprite.drawString("MAX", 158, 42);
  sprite.drawString("MIN", 158, 86);
  sprite.loadFont(font18);
  sprite.setTextColor(grays[7], grays[10]);
  sprite.drawString("T", 158, 58);
  sprite.unloadFont();

  for (int i = 0; i < 3; i++) {
    int x = 144 + i * 60;
    sprite.fillSmoothRoundRect(x, 100, 54, 32, 3, grays[9], bck);
    sprite.setTextColor(grays[3], grays[9]);
    sprite.drawString(labels[i], x + 27, 107);
    sprite.setTextColor(grays[2], grays[9]);
    String v = !wx.valid ? String("--")
               : (i == 2 && vals[i] < 10) ? String(vals[i], 1)
                                          : String((int)lroundf(vals[i]));
    sprite.loadFont(font18);
    sprite.drawString(v, x + 27, 123);
    sprite.unloadFont();
  }

  sprite.fillSmoothRoundRect(144, 148, 174, 16, 2, grays[10], bck);
  errSprite.pushToSprite(&sprite, 148, 150);

  sprite.setTextColor(grays[4], bck);
  sprite.drawString("CURRENT WEATHER", 190, 141);
  sprite.setTextColor(grays[9], bck);
  sprite.drawString(String(updateCount % 1000), 306, 141);

  drawToast();
  pushFrame(sprite);
}

// ---------------------------------------------------------------
//  Weather screens 2-4
// ---------------------------------------------------------------
// Sunrise / sunset (UTC) - same method as SunCalc (V. Agafonkin, BSD-2). false = polar day/night.
static bool sunTimesUtc(time_t when, double lat, double lon, time_t& rise, time_t& set) {
  const double rad = M_PI / 180.0, J1970 = 2440588.0, J2000 = 2451545.0;
  double jd = when / 86400.0 - 0.5 + J1970;
  double lw = -lon * rad, phi = lat * rad, d = jd - J2000;
  double n = round(d - 0.0009 - lw / (2 * M_PI)), ds = 0.0009 + lw / (2 * M_PI) + n;
  double M = rad * (357.5291 + 0.98560028 * ds);
  double C = rad * (1.9148 * sin(M) + 0.02 * sin(2 * M) + 0.0003 * sin(3 * M));
  double L = M + C + rad * 102.9372 + M_PI;
  double dec = asin(sin(L) * sin(rad * 23.4397));
  double jNoon = J2000 + ds + 0.0053 * sin(M) - 0.0069 * sin(2 * L);
  double cw = (sin(-0.833 * rad) - sin(phi) * sin(dec)) / (cos(phi) * cos(dec));
  if (cw < -1 || cw > 1) return false;
  double w = acos(cw);
  double jSet = J2000 + 0.0009 + (w + lw) / (2 * M_PI) + n + 0.0053 * sin(M) - 0.0069 * sin(2 * L);
  double jRise = jNoon - (jSet - jNoon);
  rise = (time_t)((jRise + 0.5 - J1970) * 86400.0);
  set = (time_t)((jSet + 0.5 - J1970) * 86400.0);
  return true;
}

static float dewPoint(float t, float rh) {  // Magnus formula, t in the display unit
  if (std::isnan(t) || std::isnan(rh) || rh <= 0) return NAN;
  float tc = cfg.imperial ? (t - 32) / 1.8f : t;
  const float a = 17.62f, b = 243.12f;
  float g = logf(rh / 100.0f) + a * tc / (b + tc);
  float td = b * g / (a - g);
  return cfg.imperial ? td * 1.8f + 32 : td;
}

static const char* compass(float deg) {
  static const char* n[] = {"N", "NNE", "NE", "ENE", "E", "ESE", "SE", "SSE",
                            "S", "SSW", "SW", "WSW", "W", "WNW", "NW", "NNW"};
  if (std::isnan(deg)) return "--";
  return n[(int)((fmodf(deg, 360) + 11.25f) / 22.5f) % 16];
}

static float pressureTrend3h() {
  if (wx.histN < 4) return NAN;
  float a = wx.histPres[wx.histN - 4], b = wx.histPres[wx.histN - 1];
  return (std::isnan(a) || std::isnan(b)) ? NAN : b - a;
}

// Screen 2: left half as screen 1, right half 2 x 4 data tiles
void drawWx2() {
  sprite.fillSprite(TFT_BLACK);
  drawLeftPanel();

  const char* tu = cfg.imperial ? "F" : "C";
  const char* wu = cfg.imperial ? "mph" : "m/s";
  String sun = "--";
  time_t r, st;
  if (timeValid() && sunTimesUtc(time(nullptr), cfg.latitude, cfg.longitude, r, st))
    sun = fmtTime("%H:%M", r) + " " + fmtTime("%H:%M", st);
  float tr = pressureTrend3h();
  String dir = std::isnan(wx.windDir) ? String("--") : String(compass(wx.windDir)) + " " + String((int)lroundf(wx.windDir));

  struct Tile { String label, value; bool small; };
  Tile t[8] = {
      {String("FEELS LIKE ") + tu, wx.valid ? fmtVal(wx.feels, 1) : "--", false},
      {String("DEW POINT ") + tu, wx.valid ? fmtVal(dewPoint(wx.temperature, wx.humidity), 1) : "--", false},
      {String("GUSTS ") + wu, wx.valid ? fmtVal(wx.gusts, 1) : "--", false},
      {"WIND FROM", wx.valid ? dir : "--", false},
      {cfg.imperial ? "RAIN in" : "RAIN mm", wx.valid ? fmtVal(wx.precip, cfg.imperial ? 2 : 1) : "--", false},
      {"CLOUDS %", wx.valid ? fmtVal(wx.cloud, 0) : "--", false},
      {"SUNRISE  SUNSET", sun, true},
      {"PRESS 3H hPa", std::isnan(tr) ? String("--") : String(tr > 0 ? "+" : "") + String(tr, 1), false},
  };
  sprite.setTextDatum(MC_DATUM);
  for (int i = 0; i < 8; i++) {
    int x = 144 + (i % 2) * 90, y = 8 + (i / 2) * 39;
    sprite.fillSmoothRoundRect(x, y, 84, 35, 3, grays[9], bck);
    sprite.setTextColor(grays[3], grays[9]);
    sprite.drawString(t[i].label, x + 42, y + 7);
    uint16_t col = grays[1];
    if (i == 7 && !std::isnan(tr)) col = tr > 1 ? COL_OPENWX : (tr < -1 ? COL_ORANGE : grays[1]);
    if (t[i].small) {
      sprite.setTextColor(col, grays[9]);
      sprite.drawString(t[i].value, x + 42, y + 23, 2);
    } else {
      sprite.loadFont(font18);
      sprite.setTextColor(col, grays[9]);
      sprite.drawString(t[i].value, x + 42, y + 23);
      sprite.unloadFont();
    }
  }
  sprite.setTextDatum(TL_DATUM);
  drawToast();
  pushFrame(sprite);
}

// One 24 h graph over the full width. kind: 0 bars, 1 area, 2 line
static void drawGraph(int y, int h, const char* title, const char* unit, const float* v, int n, uint16_t col, int kind,
                      float fixMin, float fixMax, float minSpan, int dec, float now, bool hourAxis) {
  const int L = 34, R = 314, top = y + 13, bot = y + h - (hourAxis ? 11 : 6);
  // valid range
  float mn = NAN, mx = NAN;
  for (int i = 0; i < n; i++)
    if (!std::isnan(v[i])) {
      mn = std::isnan(mn) ? v[i] : min(mn, v[i]);
      mx = std::isnan(mx) ? v[i] : max(mx, v[i]);
    }
  // title row: NAME unit   now   min .. max
  sprite.setTextDatum(TL_DATUM);
  sprite.setTextColor(col, TFT_BLACK);
  sprite.drawString(title, 4, y + 1);
  int tw = sprite.textWidth(title);
  sprite.setTextColor(grays[5], TFT_BLACK);
  sprite.drawString(unit, 8 + tw, y + 1);
  sprite.setTextDatum(TR_DATUM);
  sprite.setTextColor(grays[4], TFT_BLACK);
  if (!std::isnan(mn)) sprite.drawString("min " + String(mn, dec) + "  max " + String(mx, dec), R, y + 1);
  sprite.setTextDatum(TL_DATUM);
  sprite.setTextColor(grays[1], TFT_BLACK);
  if (!std::isnan(now)) sprite.drawString(String(now, dec), 12 + tw + sprite.textWidth(unit) + 4, y - 3, 2);
  if (std::isnan(mn) || n < 2) {
    sprite.setTextDatum(MC_DATUM);
    sprite.setTextColor(grays[6], TFT_BLACK);
    sprite.drawString("no history yet", 160, (top + bot) / 2, 2);
    sprite.setTextDatum(TL_DATUM);
    return;
  }
  float lo = std::isnan(fixMin) ? mn : fixMin, hi = std::isnan(fixMax) ? mx : fixMax;
  if (hi - lo < minSpan) {
    float mid = (hi + lo) / 2;
    lo = std::isnan(fixMin) ? mid - minSpan / 2 : lo;
    hi = std::isnan(fixMax) ? lo + minSpan : hi;
  }
  auto Y = [&](float val) { return bot - (int)lroundf((val - lo) / (hi - lo) * (bot - top)); };
  float step = (R - L) / (float)n;
  auto X = [&](int i) { return L + (int)(step * (i + 0.5f)); };
  // frame + left scale
  sprite.drawFastHLine(L, bot, R - L, grays[8]);
  sprite.drawFastHLine(L, top, R - L, grays[10]);
  sprite.drawFastHLine(L, (top + bot) / 2, R - L, grays[10]);
  sprite.setTextDatum(MR_DATUM);
  sprite.setTextColor(grays[5], TFT_BLACK);
  int sd = (hi - lo) < 5 ? 1 : 0;
  sprite.drawString(String(hi, sd), L - 3, top);
  sprite.drawString(String((hi + lo) / 2, sd), L - 3, (top + bot) / 2);
  sprite.drawString(String(lo, sd), L - 3, bot);
  // data
  uint16_t dim = tft.alphaBlend(kind == 0 ? 150 : 90, col, TFT_BLACK);  // bars brighter than area fill
  int bw = max(2, (int)(step * 0.6f));
  int px = -1, py = -1;
  for (int i = 0; i < n; i++) {
    if (std::isnan(v[i])) { px = -1; continue; }
    int x = X(i), yv = constrain(Y(v[i]), top, bot);
    if (kind == 0) {
      int yb = constrain(Y(max(lo, 0.0f)), top, bot);
      if (!std::isnan(fixMin) || lo > 0) yb = bot;
      sprite.fillRect(x - bw / 2, min(yv, yb), bw, max(1, abs(yb - yv)), (v[i] == mx) ? col : dim);
    } else {
      if (px >= 0) {
        if (kind == 1)  // area: fill each column down to the axis
          for (int xx = px; xx <= x; xx++) {
            int yy = py + (yv - py) * (xx - px) / max(1, x - px);
            sprite.drawFastVLine(xx, yy, bot - yy, dim);
          }
        sprite.drawWideLine(px, py, x, yv, 2, col, TFT_BLACK);
      }
      px = x;
      py = yv;
    }
  }
  // hour axis
  if (hourAxis) {
    sprite.setTextDatum(TC_DATUM);
    sprite.setTextColor(grays[5], TFT_BLACK);
    time_t nowT = time(nullptr);
    for (int i = 0; i < n; i++) {
      if ((n - 1 - i) % 6) continue;
      String hh = timeValid() ? fmtTime("%H", nowT - (time_t)(n - 1 - i) * 3600) : String("-") + String(n - 1 - i) + "h";
      sprite.drawString(hh, X(i), bot + 3);
    }
  }
  sprite.setTextDatum(TL_DATUM);
}

// Screens 3 and 4: two 24 h graphs each
void drawWxGraphs(bool pressureWind) {
  sprite.fillSprite(TFT_BLACK);
  const int COL_HUM = 0x2539, COL_PRES = 0x9CDC, COL_WIND = 0x3E73;
  if (!pressureWind) {
    drawGraph(2, 82, "TEMPERATURE", cfg.imperial ? "F" : "C", wx.hist, wx.histN, COL_OPENWX, 0, NAN, NAN, 4, 1,
              wx.valid ? wx.temperature : NAN, false);
    drawGraph(87, 83, "HUMIDITY", "%", wx.histHum, wx.histN, COL_HUM, 1, 0, 100, 10, 0,
              wx.valid ? wx.humidity : NAN, true);
  } else {
    drawGraph(2, 82, "PRESSURE", "hPa", wx.histPres, wx.histN, COL_PRES, 2, NAN, NAN, 6, 1,
              wx.valid ? wx.pressure : NAN, false);
    drawGraph(87, 83, "WIND", cfg.imperial ? "mph" : "m/s", wx.histWind, wx.histN, COL_WIND, 0, 0, NAN, 3, 1,
              wx.valid ? wx.wind : NAN, true);
  }
  sprite.drawFastHLine(0, 85, 320, grays[10]);
  drawToast();
  pushFrame(sprite);
}

// ---------------------------------------------------------------
//  Radiosonde page (OpenWXSDR / OpenWXTTGO / OpenWXDeck)
// ---------------------------------------------------------------
static String fmtVal(float v, int dec, const char* unit) {
  return std::isnan(v) ? String("--") : String(v, dec) + unit;
}

void pushSondeFrame(bool startAnim);

// Where we are in the rotation: dots (summary = square) + dwell progress under the header
void drawRotationDots(int idx, int items, bool lastIsSummary, unsigned long dwell) {
  int nd = min(items, 11), x0 = 160 - (nd - 1) * 5;
  int cur = min(idx, nd - 1);
  for (int i = 0; i < nd; i++) {
    int x = x0 + i * 10;
    bool sq = lastIsSummary && i == nd - 1;
    if (i == cur) {
      if (sq) sprite.fillRect(x - 3, 158, 7, 7, COL_OPENWX);
      else sprite.fillCircle(x, 161, 3, COL_OPENWX);
    } else {
      if (sq) sprite.drawRect(x - 2, 159, 5, 5, grays[5]);
      else sprite.drawCircle(x, 161, 2, grays[5]);
    }
  }
  unsigned long el = min(dwell, millis() - shownSince);
  sprite.drawFastHLine(6, 25, (int)(308UL * el / dwell), COL_OPENWX);
}

// badge colours per sonde family (same as the web panel / OpenWXDeck)
static uint16_t sondeTypeColor(const char* t) {
  if (!strncmp(t, "RS41", 4)) return 0x3C3B;
  if (!strncmp(t, "RS92", 4)) return 0x4D3F;
  if (!strncmp(t, "DFM", 3)) return strstr(t, "17") ? 0xEC21 : 0xF4E0;
  if (!strncmp(t, "M10", 3)) return 0x474F;
  if (!strncmp(t, "M20", 3)) return 0x3ED5;
  return 0xCEBC;
}

static String shortAge(long s) {
  if (s < 0) return "?";
  if (s < 120) return String(s) + "s";
  if (s < 7200) return String(s / 60) + "m";
  return String(s / 3600) + "h";
}

static String fitText(String t, int maxW, int font) {
  if (sprite.textWidth(t, font) <= maxW) return t;
  while (t.length() > 1 && sprite.textWidth(t + ".", font) > maxW) t.remove(t.length() - 1);
  return t + ".";
}

// Summary table: up to 8 sondes, last heard first
void drawSondeSummary(const SondeSummary& ss, int idx, int items, unsigned long dwell) {
  static SondeView rows[8];
  int m = sondeApiRecent(rows, 8);
  sprite.fillSprite(TFT_BLACK);
  sprite.setTextDatum(TL_DATUM);

  // header: OpenWX RADIOSONDE ...... LAST HEARD [n/m RX]
  sprite.loadFont(font18);
  sprite.setTextColor(COL_OPENWX, TFT_BLACK);
  sprite.drawString("Open", 6, 4);
  int wl = sprite.textWidth("Open");
  sprite.setTextColor(COL_WHITE, TFT_BLACK);
  sprite.drawString("WX", 6 + wl, 4);
  wl += sprite.textWidth("WX");
  sprite.unloadFont();
  sprite.setTextColor(grays[3], TFT_BLACK);
  sprite.drawString("RADIOSONDE", 12 + wl, 9);
  String badge = String(ss.rxOnline) + "/" + String(ss.rxTotal) + " RX";
  int bw = sprite.textWidth(badge) + 10;
  uint16_t bcol = ss.rxOnline == ss.rxTotal ? grays[9] : ss.rxOnline ? COL_ORANGE : COL_RED;
  sprite.fillSmoothRoundRect(314 - bw, 5, bw, 14, 3, bcol, bck);
  sprite.setTextDatum(MC_DATUM);
  sprite.setTextColor(bcol == grays[9] ? grays[1] : TFT_BLACK, bcol);
  sprite.drawString(badge, 314 - bw / 2, 12);
  sprite.setTextDatum(TR_DATUM);
  sprite.setTextColor(COL_OPENWX, TFT_BLACK);
  sprite.drawString("LAST HEARD", 308 - bw, 4, 2);
  sprite.drawLine(6, 24, 314, 24, grays[9]);

  // column heads
  const int xF = 4, xS = 62, xT = 139, xL = 187, xA = 291, xG = 316;
  sprite.setTextColor(grays[6], TFT_BLACK);
  sprite.setTextDatum(TL_DATUM);
  sprite.drawString("MHz", xF, 28);
  sprite.drawString("SONDE", xS, 28);
  sprite.drawString("TYPE", xT, 28);
  sprite.drawString("LAUNCH", xL, 28);
  sprite.setTextDatum(TR_DATUM);
  sprite.drawString("ALT m", xA, 28);
  sprite.drawString("AGE", xG, 28);

  uint16_t zebra = tft.color565(22, 26, 32);
  for (int r = 0; r < m; r++) {
    const SondeView& v = rows[r];
    int y0 = 37 + r * 14, ym = y0 + 7;
    if (r % 2) sprite.fillRect(0, y0, 320, 14, zebra);
    uint16_t bg = (r % 2) ? zebra : TFT_BLACK;
    bool old = v.ageS > (long)cfg.sondeMaxAgeS;
    uint16_t txt = old ? grays[5] : grays[1];
    sprite.setTextDatum(ML_DATUM);
    sprite.setTextColor(txt, bg);
    sprite.drawString(std::isnan(v.d.freqMHz) ? String("---.---") : String(v.d.freqMHz, 3), xF, ym + 1, 2);
    sprite.setTextColor(old ? grays[4] : TFT_WHITE, bg);
    sprite.drawString(fitText(v.d.serial, xT - xS - 4, 2), xS, ym + 1, 2);
    // type badge
    String ty = v.d.type[0] ? String(v.d.type) : String("?");
    if (ty.length() > 7) ty = ty.substring(0, 7);
    uint16_t tc = old ? grays[7] : sondeTypeColor(v.d.type);
    sprite.fillSmoothRoundRect(xT, y0 + 2, 44, 11, 3, tc, bg);
    sprite.setTextDatum(MC_DATUM);
    sprite.setTextColor(TFT_BLACK, tc);
    sprite.drawString(ty, xT + 22, ym + 1, 1);
    // launch site
    sprite.setTextDatum(ML_DATUM);
    sprite.setTextColor(old ? grays[6] : grays[3], bg);
    sprite.drawString(fitText(v.d.launchsite[0] ? String(v.d.launchsite) : String("--"), xA - 42 - xL, 1), xL, ym, 1);
    // altitude, age
    sprite.setTextDatum(MR_DATUM);
    sprite.setTextColor(txt, bg);
    sprite.drawString(std::isnan(v.d.alt) ? String("--") : String((long)lroundf(v.d.alt)), xA, ym + 1, 2);
    uint16_t ac = v.ageS >= 0 && v.ageS <= 60 ? COL_OPENWX : old ? grays[6] : grays[2];
    sprite.setTextColor(ac, bg);
    sprite.drawString(shortAge(v.ageS), xG, ym, 1);
  }
  if (m == 0) {
    sprite.setTextDatum(MC_DATUM);
    sprite.setTextColor(grays[5], TFT_BLACK);
    sprite.drawString("No sonde received in the last 24 h", 160, 90, 2);
  }

  // status bar
  sprite.fillRect(0, 152, 320, 18, COL_BAR);
  sprite.setTextDatum(ML_DATUM);
  sprite.setTextColor(grays[3], COL_BAR);
  sprite.drawString(String(ss.active) + " active", 6, 161, 2);
  sprite.setTextDatum(MR_DATUM);
  sprite.setTextColor(grays[4], COL_BAR);
  sprite.drawString(String(m) + " of " + String(ss.total) + " in 24 h", 314, 161, 2);
  if (items > 1) drawRotationDots(idx, items, true, dwell);
  sprite.setTextDatum(TL_DATUM);
}

void drawSonde() {
  SondeSummary ss = sondeApiSummary();

  // --- choose the sonde: rotate through the active ones, each for >= SONDE_DWELL_MS ---
  // rotation items: every active sonde, then the summary table (if any sonde is known)
  static SondeView list[12];
  int n = ss.enabled ? sondeApiActive(list, 12) : 0;
  bool haveSum = ss.enabled && ss.total > 0;
  int items = n + (haveSum ? 1 : 0);
  int idx = -1;
  bool changed = false;
  if (haveSum && !strcmp(shownSerial, SUMMARY_KEY)) idx = n;
  for (int i = 0; i < n; i++)
    if (!strcmp(list[i].d.serial, shownSerial)) idx = i;
  unsigned long dwell = (idx == n) ? SONDE_SUMMARY_MS : SONDE_DWELL_MS;
  if (items > 0) {
    if (idx < 0) {  // first item, or the shown sonde is no longer active
      idx = 0;
      changed = shownSerial[0] != 0;
    } else if (items > 1 && millis() - shownSince >= dwell && !animating) {
      idx = (idx + 1) % items;
      changed = true;
    }
    const char* key = (idx == n) ? SUMMARY_KEY : list[idx].d.serial;
    if (strcmp(shownSerial, key)) {
      strncpy(shownSerial, key, sizeof(shownSerial) - 1);
      shownSerial[sizeof(shownSerial) - 1] = 0;
      shownSince = millis();
    }
    dwell = (idx == n) ? SONDE_SUMMARY_MS : SONDE_DWELL_MS;
    if (idx < n) {
      ss.valid = true;
      ss.d = list[idx].d;
      ss.ageS = list[idx].ageS;
      strncpy(ss.rx, list[idx].rx, sizeof(ss.rx) - 1);
    }
  } else {
    shownSerial[0] = 0;  // no active sonde: show the newest one (summary), no rotation
  }
  // keep the frame on screen for the slide: one 109 kB copy per sonde change, not per frame
  // (WiFi/lwIP buffers live in PSRAM too - constant PSRAM traffic hurt the network)
  if (changed && animOk && !animating && lastFrame == &sprite)
    memcpy(prevSprite.getPointer(), sprite.getPointer(), (size_t)320 * 170 * 2);
  else if (changed && lastFrame != &sprite)
    changed = false;  // coming from another page: no slide
  if (haveSum && idx == n) {
    drawSondeSummary(ss, idx, items, dwell);
    drawToast();
    pushSondeFrame(changed);
    return;
  }
  const SondeData& s = ss.d;
  sprite.fillSprite(TFT_BLACK);
  sprite.setTextDatum(TL_DATUM);

  // --- header: OpenWX RADIOSONDE ............ receiver [n/m RX] ---
  sprite.loadFont(font18);
  sprite.setTextColor(COL_OPENWX, TFT_BLACK);
  sprite.drawString("Open", 6, 4);
  int wl = sprite.textWidth("Open");
  sprite.setTextColor(COL_WHITE, TFT_BLACK);
  sprite.drawString("WX", 6 + wl, 4);
  wl += sprite.textWidth("WX");
  sprite.unloadFont();
  sprite.setTextColor(grays[3], TFT_BLACK);
  sprite.drawString("RADIOSONDE", 12 + wl, 9);

  String badge = !ss.enabled ? String("OFF") : String(ss.rxOnline) + "/" + String(ss.rxTotal) + " RX";
  int bw = sprite.textWidth(badge) + 10;
  uint16_t bcol = (!ss.enabled || ss.rxTotal == 0) ? grays[9] : ss.rxOnline == ss.rxTotal ? grays[9] : ss.rxOnline ? COL_ORANGE : COL_RED;
  sprite.fillSmoothRoundRect(314 - bw, 5, bw, 14, 3, bcol, bck);
  sprite.setTextDatum(MC_DATUM);
  sprite.setTextColor(bcol == grays[9] ? grays[1] : TFT_BLACK, bcol);
  sprite.drawString(badge, 314 - bw / 2, 12);
  sprite.setTextDatum(TR_DATUM);
  sprite.setTextColor(COL_OPENWX, TFT_BLACK);
  if (ss.valid) sprite.drawString(ss.rx, 308 - bw, 4, 2);
  sprite.drawLine(6, 24, 314, 24, grays[9]);

  sprite.fillRect(0, 152, 320, 18, COL_BAR);

  if (!ss.enabled) {
    sprite.setTextDatum(MC_DATUM);
    sprite.loadFont(font18);
    sprite.setTextColor(grays[2], TFT_BLACK);
    bool haveRx = cfg.rxConfigured() > 0;
    sprite.drawString(haveRx ? "Radiosonde page disabled" : "Radiosonde page not configured", 160, 62);
    sprite.unloadFont();
    sprite.setTextColor(grays[4], TFT_BLACK);
    if (haveRx) {
      sprite.drawString(String(cfg.rxConfigured()) + " receiver(s) configured - enable the page in", 160, 90, 2);
      sprite.drawString("System > Settings > Radiosonde receiver", 160, 108, 2);
    } else {
      sprite.drawString("Add receivers (OpenWXSDR / TTGO / Deck)", 160, 90, 2);
      sprite.drawString("in the web panel: System > Settings", 160, 108, 2);
    }
    sprite.setTextColor(COL_OPENWX, TFT_BLACK);
    sprite.drawString("http://" + WiFi.localIP().toString() + "/", 160, 130, 2);
    sprite.setTextColor(grays[4], COL_BAR);
    sprite.drawString("BOOT: next page", 160, 161, 1);
    drawToast();
    pushFrame(sprite);
    return;
  }

  if (!ss.valid) {
    sprite.setTextDatum(MC_DATUM);
    sprite.loadFont(font18);
    sprite.setTextColor(grays[2], TFT_BLACK);
    sprite.drawString(ss.anyUpdate ? "No sonde received yet" : "Connecting to receivers...", 160, 70);
    sprite.unloadFont();
    sprite.setTextColor(grays[5], TFT_BLACK);
    sprite.drawString(String(ss.rxTotal) + (ss.rxTotal == 1 ? " receiver" : " receivers") + " configured", 160, 100, 2);
  } else {
    // --- frequency + type ---
    sprite.setTextDatum(TL_DATUM);
    sprite.loadFont(midleFont);
    sprite.setTextColor(grays[0], TFT_BLACK);
    String fq = std::isnan(s.freqMHz) ? String("---.---") : String(s.freqMHz, 3);
    sprite.drawString(fq, 6, 30);
    int fw = sprite.textWidth(fq);
    sprite.unloadFont();
    sprite.setTextColor(grays[5], TFT_BLACK);
    sprite.drawString("MHz", 10 + fw, 42, 2);

    sprite.loadFont(font18);
    String ty = s.type[0] ? String(s.type) : String("?");
    int tw = sprite.textWidth(ty) + 16;
    sprite.fillSmoothRoundRect(314 - tw, 30, tw, 24, 4, COL_OPENWX, bck);
    sprite.setTextDatum(MC_DATUM);
    sprite.setTextColor(TFT_BLACK, COL_OPENWX);
    sprite.drawString(ty, 314 - tw / 2, 43);

    // --- launch site (left) and radiosonde id (right), same font and colour ---
    sprite.setTextDatum(TR_DATUM);
    sprite.setTextColor(grays[2], TFT_BLACK);
    sprite.drawString(s.serial, 314, 63);
    int serW = sprite.textWidth(s.serial);
    String site = s.launchsite[0] ? String(s.launchsite) : String("--");
    int maxW = 314 - serW - 10 - 48;
    while (site.length() > 3 && sprite.textWidth(site) > maxW) site.remove(site.length() - 1);
    sprite.setTextDatum(TL_DATUM);
    sprite.drawString(site, 48, 63);
    sprite.unloadFont();
    sprite.setTextColor(grays[6], TFT_BLACK);
    sprite.drawString("LAUNCH", 6, 68);
    sprite.drawLine(6, 86, 314, 86, grays[10]);

    // --- position (left) ---
    String lat = std::isnan(s.lat) ? String("--") : String(fabs(s.lat), 5) + (s.lat >= 0 ? " N" : " S");
    String lon = std::isnan(s.lon) ? String("--") : String(fabs(s.lon), 5) + (s.lon >= 0 ? " E" : " W");
    String alt = std::isnan(s.alt) ? String("--") : String((long)lroundf(s.alt)) + " m";
    String vv = std::isnan(s.vv) ? String("--") : String(s.vv > 0 ? "+" : "") + String(s.vv, 1) + " m/s";
    const char* lbl[] = {"LAT", "LON", "ALT", "VV"};
    String val[] = {lat, lon, alt, vv};
    for (int i = 0; i < 4; i++) {
      int y = 91 + i * 15;
      sprite.setTextColor(grays[6], TFT_BLACK);
      sprite.drawString(lbl[i], 6, y + 4);
      uint16_t c = grays[1];
      if (i == 3 && !std::isnan(s.vv)) c = s.vv < -1.0f ? COL_ORANGE : (s.vv > 1.0f ? COL_OPENWX : grays[1]);
      sprite.setTextColor(c, TFT_BLACK);
      sprite.drawString(val[i], 32, y, 2);
    }

    // --- PTU (right) ---
    const char* plbl[] = {"TEMP C", "HUM %", "PRES hPa"};
    String pval[] = {fmtVal(s.temp, 1), std::isnan(s.hum) ? String("--") : String((int)lroundf(s.hum)),
                     fmtVal(s.pres, (!std::isnan(s.pres) && s.pres < 100) ? 1 : 0)};
    sprite.setTextDatum(MC_DATUM);
    for (int i = 0; i < 3; i++) {
      int x = 146 + i * 57;
      sprite.fillSmoothRoundRect(x, 92, 54, 36, 3, grays[9], bck);
      sprite.setTextColor(grays[3], grays[9]);
      sprite.drawString(plbl[i], x + 27, 99);
      sprite.loadFont(font18);
      sprite.setTextColor(grays[1], grays[9]);
      sprite.drawString(pval[i], x + 27, 116);
      sprite.unloadFont();
    }
    sprite.setTextDatum(TL_DATUM);
    sprite.setTextColor(grays[5], TFT_BLACK);
    String extra = "BATT " + fmtVal(s.batt, 2, "V") + "   RSSI " + fmtVal(s.rssi, 0, " dBm");
    sprite.drawString(extra, 146, 136);
  }

  // --- status bar: age left, receivers / error right ---
  sprite.setTextDatum(ML_DATUM);
  if (ss.valid) {
    long age = ss.ageS;
    uint16_t c = age < 0 ? grays[4] : age <= 60 ? COL_OPENWX : age <= (long)cfg.sondeMaxAgeS ? grays[3] : COL_ORANGE;
    String a = age < 0 ? String("AGE ?") : age < 120 ? "AGE " + String(age) + " s" : age < 7200 ? "AGE " + String(age / 60) + " min" : "AGE " + String(age / 3600) + " h";
    if (age > (long)cfg.sondeMaxAgeS) a += "  (OLD)";
    sprite.setTextColor(c, COL_BAR);
    sprite.drawString(a, 6, 161, 2);
  }
  sprite.setTextDatum(MR_DATUM);
  if (ss.error[0]) {
    sprite.setTextColor(COL_RED, COL_BAR);
    sprite.drawString(String("RX: ") + ss.error, 314, 161, 2);
  } else if (ss.anyUpdate) {
    sprite.setTextColor(grays[4], COL_BAR);
    sprite.drawString(items > 1 ? String(ss.total) + " in 24 h" : String(ss.active) + " active  " + String(ss.total) + " in 24 h",
                      314, 161, 2);
  }
  if (items > 1) drawRotationDots(idx, items, haveSum, dwell);
  sprite.setTextDatum(TL_DATUM);
  drawToast();
  pushSondeFrame(changed);
}

// Push the radiosonde frame; on a sonde change slide the new content in from the right.
static float easeInOut(float t) { return t < 0.5f ? 4 * t * t * t : 1 - powf(-2 * t + 2, 3) / 2; }

void pushSondeFrame(bool startAnim) {
  const int W = 320, H = 170, TOP = 26, BOT = 152;  // header and status bar stay in place
  if (startAnim && animOk) {
    animating = true;
    animStart = millis();
  }
  if (animating && animOk) {
    float t = (millis() - animStart) / (float)SONDE_ANIM_MS;
    if (t >= 1.0f) {
      animating = false;
    } else {
      int dx = (int)(W * easeInOut(t));
      uint16_t* a = (uint16_t*)animSprite.getPointer();
      uint16_t* o = (uint16_t*)prevSprite.getPointer();
      uint16_t* nw = (uint16_t*)sprite.getPointer();
      memcpy(a, nw, (size_t)W * TOP * 2);
      for (int y = TOP; y < BOT; y++) {
        memcpy(a + y * W, o + y * W + dx, (size_t)(W - dx) * 2);  // old content moves out to the left
        memcpy(a + y * W + (W - dx), nw + y * W, (size_t)dx * 2);  // new content comes in from the right
      }
      memcpy(a + BOT * W, nw + BOT * W, (size_t)W * (H - BOT) * 2);
      pushFrame(animSprite);
      return;  // prevSprite keeps the old frame until the slide is done
    }
  }
  pushFrame(sprite);
}

void drawInfo();
void drawPage() {
  if (page == PAGE_WEATHER) drawMain();
  else if (page == PAGE_WX2) drawWx2();
  else if (page == PAGE_WX3) drawWxGraphs(false);
  else if (page == PAGE_WX4) drawWxGraphs(true);
  else if (page == PAGE_SONDE) drawSonde();
  else if (page == PAGE_BOOT) drawBootPage();
  else drawInfo();
}

void drawInfo() {
  sprite.fillSprite(TFT_BLACK);
  sprite.setTextDatum(TL_DATUM);
  sprite.loadFont(font18);
  sprite.setTextColor(grays[1], TFT_BLACK);
  sprite.drawString("SYSTEM INFO", 6, 6);
  sprite.unloadFont();
  sprite.setTextColor(grays[8], TFT_BLACK);
  sprite.drawString("v" FW_VERSION, 280, 8);
  sprite.drawLine(6, 26, 314, 26, grays[8]);

  unsigned long up = millis() / 1000;
  long nextIn = ((long)nextFetchDelayMs - (long)(millis() - lastFetchMs)) / 1000;
  String lines[] = {
      "WiFi:     " + (WiFi.status() == WL_CONNECTED ? WiFi.SSID() + "  (" + String(WiFi.RSSI()) + " dBm)"
                                                    : String("disconnected")),
      "IP:       " + WiFi.localIP().toString() + "   " + S(cfg.hostname),
      "Location: " + S(cfg.locationName) + "  " + String(cfg.latitude, 3) + ", " + String(cfg.longitude, 3),
      "Weather:  " + (wx.valid ? "updated " + fmtTime("%H:%M:%S", wx.updated) : String("no data")) +
          "  next " + String(max(0L, nextIn)) + " s",
      "Status:   " + (lastError.length() ? lastError : String("OK")) + "  (#" + String(updateCount) + ")",
      "Uptime:   " + String(up / 86400) + "d " + String((up / 3600) % 24) + "h " + String((up / 60) % 60) + "m",
      "Battery:  " + String(batteryVolts(), 2) + " V    Light: " + String(appliedBrightness * 100 / 255) + "%" +
          (nightActive ? " (night)" : ""),
      "Memory:   heap " + String(ESP.getFreeHeap() / 1024) + " kB   PSRAM " + String(ESP.getFreePsram() / 1024) + " kB",
      "Web:      http://" + WiFi.localIP().toString() + "/",
  };
  int y = 30;
  for (const String& l : lines) {
    sprite.setTextColor(grays[2], TFT_BLACK);
    sprite.drawString(l, 6, y, 2);
    y += 14;
  }
  sprite.setTextColor(grays[6], TFT_BLACK);
  sprite.drawString("KEY: page  2s: light  5s: toggle " + String(cfg.toggleS) + "s   BOOT: refresh  3s: WiFi", 6, 160);

  drawToast();
  pushFrame(sprite);
}

// ===============================================================
//  setup / loop
// ===============================================================
// ===============================================================
//  network watchdog (like OpenWXDeck's sonde_wifi) + diagnostics
// ===============================================================

void onWiFiEvent(WiFiEvent_t event, WiFiEventInfo_t info) {
  if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED)
    Serial.printf("[WIFI] disconnected, reason %d\n", info.wifi_sta_disconnected.reason);
  else if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP)
    Serial.println("[WIFI] got IP " + WiFi.localIP().toString());
  else if (event == ARDUINO_EVENT_WIFI_STA_LOST_IP)
    Serial.println("[WIFI] lost IP");
}

static void wifiRecover(const char* why) {
  wifiRecoveries++;
  lastRecoverMs = millis();
  Serial.printf("[WIFI] recovery #%d: %s -> reconnect\n", wifiRecoveries, why);
  WiFi.disconnect(false, false);
  delay(200);
  WiFi.begin();  // stored credentials (WiFiManager)
  WiFi.setSleep(false);
}

void networkWatchdog() {
  unsigned long now = millis();
  unsigned long sondeOk = sondeApiLastOkMs();
  unsigned long lastOk = netOkMs;
  if (sondeOk && (!lastOk || (long)(sondeOk - lastOk) > 0)) lastOk = sondeOk;

  if (WiFi.status() != WL_CONNECTED) {
    if (!wifiDownSince) wifiDownSince = now;
    // autoReconnect does not always come back (known ESP32 behaviour): help after 30 s
    if (now - wifiDownSince > 30000UL && now - lastRecoverMs > 30000UL) wifiRecover("WiFi down for 30 s");
  } else {
    wifiDownSince = 0;
    // "zombie" link: associated, but nothing has got through for 2.5 min while requests fail
    if (netFailStreak >= 3 && lastOk && now - lastOk > 150000UL && now - lastRecoverMs > 120000UL)
      wifiRecover("no successful request for 150 s");
  }
  // last resort: several recoveries and still nothing for 10 min
  if (wifiRecoveries >= 3 && lastOk && now - lastOk > 600000UL && now - lastRecoverMs > 60000UL) {
    Serial.println("[WIFI] network did not recover -> restart");
    sondeApiFlush();
    delay(100);
    ESP.restart();
  }

  if (now - lastBeatMs >= 60000UL) {  // heartbeat for diagnosis
    lastBeatMs = now;
    Serial.printf("[SYS] up %lu min | heap %u kB (internal %u kB, largest %u kB, min %u kB) | PSRAM %u kB | "
                  "RSSI %d | WiFi %s | last ok %lu s ago | recoveries %d\n",
                  now / 60000, ESP.getFreeHeap() / 1024, heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024,
                  heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024,
                  heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024, ESP.getFreePsram() / 1024,
                  WiFi.RSSI(), WiFi.status() == WL_CONNECTED ? "up" : "down", lastOk ? (now - lastOk) / 1000 : 0,
                  wifiRecoveries);
  }
}

void setup() {
  pinMode(PIN_POWER_ON, OUTPUT);
  digitalWrite(PIN_POWER_ON, HIGH);

  Serial.begin(115200);
  delay(1000);  // let USB-CDC enumerate
  Serial.println();
  Serial.println("[BOOT] OpenWX Weather Station v" FW_VERSION);
  Serial.printf("[BOOT] PSRAM: %u bytes, free heap: %u\n", ESP.getPsramSize(), ESP.getFreeHeap());

  std::string st;
  loadConfig(st);
  cfgStatus = S(st);
  userBrightness = cfg.brightness;

  btnBoot.begin();
  btnKey.begin();

  tft.init();
  tft.setRotation(cfg.rotation);
  tft.fillScreen(TFT_BLACK);
  initBacklight();

  if (!sprite.createSprite(320, 170)) Serial.println("[BOOT] ERROR: sprite allocation failed (PSRAM?)");
  if (!errSprite.createSprite(164, 15)) Serial.println("[BOOT] ERROR: ticker sprite allocation failed");
  animOk = prevSprite.createSprite(320, 170) && animSprite.createSprite(320, 170);  // PSRAM, 2 x 109 kB
  if (!animOk) Serial.println("[BOOT] no memory for sonde animation - switching without slide");

  int co = 210;
  for (int i = 0; i < 13; i++) {
    grays[i] = tft.color565(max(co, 0), max(co, 0), max(co, 0));  // no wrap-around below 0
    co -= 20;
  }
  setTicker(Wmsg);

  bootScreenStart = millis();
  drawBootScreen(cfgStatus);
  setBacklight(userBrightness);
  delay(1200);

  WiFiManager wm;
  setupWiFiManager(wm);

  if (btnBoot.isDown()) {  // BOOT held during start-up -> forget WiFi
    drawBootScreen("Resetting WiFi settings...");
    wm.resetSettings();
    delay(1500);
  }

  drawBootScreen("Connecting to WiFi...");
  if (!wm.autoConnect(cfg.apName.c_str(), apPass())) {
    Serial.println("[BOOT] WiFi not configured / timeout -> restart");
    ESP.restart();
  }
  WiFi.setAutoReconnect(true);
  WiFi.onEvent(onWiFiEvent);
  // Modem sleep (ESP32 default) delays every TCP round trip by up to a beacon interval; with the
  // 5.7 kB send buffer a 20 kB page needed seconds, blocking loop() (display froze) and
  // browsers aborted responses. A mains-powered display does not need it.
  WiFi.setSleep(false);
  drawBootScreen("WiFi " + WiFi.SSID() + "  " + WiFi.localIP().toString());
  startWebServer();
  sondeApiBegin();

  configTzTime(cfg.timezone.c_str(), cfg.ntpServer.c_str());
  for (int i = 0; i < 50 && !timeValid(); i++) delay(100);  // wait up to 5 s for NTP
  Serial.println("[BOOT] Time: " + fmtTime("%Y-%m-%d %H:%M:%S"));

  drawBootScreen("Loading weather...");
  getData();
  lastFetchMs = millis();
  nextFetchDelayMs = (wx.valid ? cfg.updateIntervalS : cfg.retryIntervalS) * 1000UL;
  if (wx.valid) updateCount++;
  fetchNow = false;

  while (millis() - bootScreenStart < 3000) delay(10);  // keep the logo visible for >= 3 s
  if (cfg.webEnabled) showToast(WiFi.localIP().toString(), 4000);
  Serial.println("[BOOT] Setup done");
}

// Radiosonde toggle time 5 s <-> 10 s (any other configured value -> 5 s), saved to config.yaml
void cycleToggleTime() {
  cfg.toggleS = (cfg.toggleS == 5) ? 10 : 5;
  bool ok = saveConfig();
  shownSince = millis();  // restart the dwell of the sonde on screen
  showToast("Toggle time " + String(cfg.toggleS) + " s" + (ok ? "" : " (not saved)"), 2500);
  Serial.printf("[BTN] toggle time %d s%s\n", cfg.toggleS, ok ? "" : " - saving config.yaml failed");
}

void handleButtons() {
  switch (btnBoot.update()) {
    case Button::SHORT_PRESS: requestWeatherRefresh(); break;
    case Button::LONG_PRESS: startPortalOnDemand(); break;
    default: break;
  }
  switch (btnKey.update()) {
    case Button::SHORT_PRESS: nextPage(); break;
    case Button::LONG_PRESS: cycleBrightness(); break;           // released after 1..5 s
    case Button::VERY_LONG_PRESS: cycleToggleTime(); break;      // held 5 s
    default: {
      // feedback while KEY is held: what happens on release / at 5 s
      uint32_t h = btnKey.heldMs();
      if (h >= 2000) {
        int left = (int)((5000 - min(h, (uint32_t)4999) + 999) / 1000);
        showToast("Release: brightness\nHold " + String(left) + " s: toggle time " +
                      String(cfg.toggleS == 5 ? 10 : 5) + " s", 300);
      }
      break;
    }
  }
}

void loop() {
  handleWebServer();
  handleButtons();
  sondeApiSetVisible(page == PAGE_SONDE);
  updateBrightness();
  if (rebootAt && (long)(millis() - rebootAt) >= 0) {
    sondeApiFlush();  // keep the last heard sondes
    ESP.restart();
  }

  unsigned long now = millis();
  if (fetchNow || now - lastFetchMs >= nextFetchDelayMs) {
    if (fetchNow && millis() < toastUntil) {  // show "Refreshing..." before the blocking request
      drawPage();
    }
    fetchNow = false;
    bool ok = getData();
    lastFetchMs = millis();
    nextFetchDelayMs = (ok ? cfg.updateIntervalS : cfg.retryIntervalS) * 1000UL;
    if (ok) updateCount++;
    if (ok) netOkMs = millis();
    else netFailStreak++;
    if (ok) netFailStreak = 0;
  }

  networkWatchdog();

  // full frame rate only where something moves (ticker, slide); 10 fps elsewhere
  unsigned long frameMs = (page == PAGE_WEATHER || animating) ? 1000UL / cfg.fps : 100UL;
  if (now - lastFrameMs >= frameMs) {
    lastFrameMs = now;
    if (--ani < -tickerWidth) ani = 164;
    drawPage();
  }
  delay(1);
}
