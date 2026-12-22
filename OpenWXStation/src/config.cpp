// ---------------------------------------------------------------
//  config.cpp - YAML subset parser + AppConfig loader
// ---------------------------------------------------------------
#include "config.h"
#include <cstdlib>
#include <cstring>
#include <algorithm>

AppConfig cfg;

// ---------- helpers ----------
static std::string trim(const std::string& s) {
  size_t a = s.find_first_not_of(" \t\r\n");
  if (a == std::string::npos) return "";
  size_t b = s.find_last_not_of(" \t\r\n");
  return s.substr(a, b - a + 1);
}

// Remove a trailing "# comment" that is not inside quotes.
static std::string stripComment(const std::string& s) {
  char quote = 0;
  for (size_t i = 0; i < s.size(); i++) {
    char c = s[i];
    if (quote) {
      if (c == quote) quote = 0;
    } else if (c == '"' || c == '\'') {
      quote = c;
    } else if (c == '#' && (i == 0 || s[i - 1] == ' ' || s[i - 1] == '\t')) {
      return s.substr(0, i);
    }
  }
  return s;
}

static std::string unquote(const std::string& v) {
  if (v.size() >= 2 && ((v.front() == '"' && v.back() == '"') || (v.front() == '\'' && v.back() == '\'')))
    return v.substr(1, v.size() - 2);
  return v;
}

static int clampInt(long v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : (int)v); }

// ---------- SimpleYaml ----------
bool SimpleYaml::parse(const std::string& text) {
  kv_.clear();
  std::string section;
  size_t pos = 0;
  while (pos <= text.size()) {
    size_t nl = text.find('\n', pos);
    if (nl == std::string::npos) nl = text.size();
    std::string raw = text.substr(pos, nl - pos);
    pos = nl + 1;

    std::string line = stripComment(raw);
    if (trim(line).empty() || trim(line) == "---") continue;

    size_t indent = line.find_first_not_of(" \t");
    std::string body = trim(line);
    size_t colon = body.find(':');
    if (colon == std::string::npos) continue;  // not a key/value line -> ignore

    std::string key = trim(body.substr(0, colon));
    std::string value = trim(body.substr(colon + 1));

    if (indent == 0) {
      if (value.empty()) {  // "section:"
        section = key;
        continue;
      }
      section.clear();  // top-level "key: value"
      kv_.emplace_back(key, unquote(value));
    } else {
      kv_.emplace_back(section.empty() ? key : section + "." + key, unquote(value));
    }
  }
  return !kv_.empty();
}

const std::string* SimpleYaml::find(const std::string& key) const {
  for (auto it = kv_.rbegin(); it != kv_.rend(); ++it)  // last definition wins
    if (it->first == key) return &it->second;
  return nullptr;
}

void SimpleYaml::set(const std::string& key, const std::string& value) {
  for (auto& kv : kv_)
    if (kv.first == key) {
      kv.second = value;
      return;
    }
  kv_.emplace_back(key, value);
}

bool SimpleYaml::has(const std::string& key) const { return find(key) != nullptr; }

std::string SimpleYaml::getString(const std::string& key, const std::string& def) const {
  const std::string* v = find(key);
  return v ? *v : def;
}

long SimpleYaml::getInt(const std::string& key, long def) const {
  const std::string* v = find(key);
  if (!v || v->empty()) return def;
  char* end = nullptr;
  long r = strtol(v->c_str(), &end, 10);
  return (end == v->c_str()) ? def : r;
}

float SimpleYaml::getFloat(const std::string& key, float def) const {
  const std::string* v = find(key);
  if (!v || v->empty()) return def;
  char* end = nullptr;
  float r = strtof(v->c_str(), &end);
  return (end == v->c_str()) ? def : r;
}

bool SimpleYaml::getBool(const std::string& key, bool def) const {
  const std::string* v = find(key);
  if (!v) return def;
  std::string s = *v;
  for (auto& c : s) c = (char)tolower((unsigned char)c);
  if (s == "true" || s == "yes" || s == "on" || s == "1") return true;
  if (s == "false" || s == "no" || s == "off" || s == "0") return false;
  return def;
}

std::vector<int> SimpleYaml::getIntList(const std::string& key) const {
  std::vector<int> out;
  const std::string* v = find(key);
  if (!v) return out;
  std::string s = *v;
  if (!s.empty() && s.front() == '[') s.erase(0, 1);
  if (!s.empty() && s.back() == ']') s.pop_back();
  size_t p = 0;
  while (p < s.size()) {
    size_t c = s.find(',', p);
    if (c == std::string::npos) c = s.size();
    std::string item = trim(s.substr(p, c - p));
    if (!item.empty()) out.push_back(atoi(item.c_str()));
    p = c + 1;
  }
  return out;
}

// ---------- AppConfig ----------
void AppConfig::applyYaml(const SimpleYaml& y) {
  locationName = y.getString("location.name", locationName);
  latitude = y.getFloat("location.latitude", latitude);
  longitude = y.getFloat("location.longitude", longitude);

  apiUrl = y.getString("weather.api_url", apiUrl);
  std::string units = y.getString("weather.units", imperial ? "imperial" : "metric");
  imperial = (units == "imperial");
  pressureMsl = y.getString("weather.pressure", pressureMsl ? "msl" : "surface") != "surface";
  updateIntervalS = (unsigned long)clampInt(y.getInt("weather.update_interval_s", (long)updateIntervalS), 60, 86400);
  retryIntervalS = (unsigned long)clampInt(y.getInt("weather.retry_interval_s", (long)retryIntervalS), 10, 3600);
  historyHours = clampInt(y.getInt("weather.history_hours", historyHours), 6, 24);

  timezone = y.getString("time.timezone", timezone);
  ntpServer = y.getString("time.ntp_server", ntpServer);

  rotation = (y.getInt("display.rotation", rotation) == 3) ? 3 : 1;
  brightness = clampInt(y.getInt("display.brightness", brightness), 0, 255);
  std::vector<int> levels = y.getIntList("display.brightness_levels");
  if (!levels.empty()) {
    brightnessLevelCount = 0;
    for (int l : levels) {
      if (brightnessLevelCount >= MAX_BRIGHTNESS_LEVELS) break;
      brightnessLevels[brightnessLevelCount++] = clampInt(l, 1, 255);
    }
  }
  nightBrightness = clampInt(y.getInt("display.night_brightness", nightBrightness), 0, 255);
  nightFrom = clampInt(y.getInt("display.night_from", nightFrom), 0, 23);
  nightTo = clampInt(y.getInt("display.night_to", nightTo), 0, 23);
  fps = clampInt(y.getInt("display.fps", fps), 5, 60);
  infoScreen = y.getBool("display.info_screen", infoScreen);
  bootScreen = y.getBool("display.boot_screen", bootScreen);
  toggleS = clampInt(y.getInt("display.toggle_s", toggleS), 2, 60);
  if (y.has("display.weather_screens")) {  // e.g. [2, 3, 4]; [] = only screen 1
    std::vector<int> ws = y.getIntList("display.weather_screens");
    for (int k = 2; k <= 4; k++) wxScreen[k] = std::find(ws.begin(), ws.end(), k) != ws.end();
  }

  hostname = y.getString("wifi.hostname", hostname);
  apName = y.getString("wifi.ap_name", apName);
  apPassword = y.getString("wifi.ap_password", apPassword);
  if (!apPassword.empty() && apPassword.size() < 8) apPassword = "password";  // WPA2 needs >= 8 chars
  portalTimeoutS = (unsigned long)clampInt(y.getInt("wifi.portal_timeout_s", (long)portalTimeoutS), 30, 3600);

  sondeEnabled = y.getBool("sonde.enabled", sondeEnabled);
  sondeIntervalS = (unsigned long)clampInt(y.getInt("sonde.update_interval_s", (long)sondeIntervalS), 3, 600);
  sondeMaxAgeS = (unsigned long)clampInt(y.getInt("sonde.max_age_s", (long)sondeMaxAgeS), 30, 86400);

  auto normSource = [](std::string src, const std::string& def) {
    for (auto& c : src) c = (char)tolower((unsigned char)c);
    if (src == "sdr") src = "openwxsdr";
    if (src == "ttgo") src = "openwxttgo";
    if (src == "deck") src = "openwxdeck";
    return (src == "openwxsdr" || src == "openwxttgo" || src == "openwxdeck") ? src : def;
  };
  // v1.3 had a single receiver under "sonde:" -> becomes rx1
  if (!y.getString("sonde.host", "").empty() && !y.has("rx1.host")) {
    RxConfig& r = rx[0];
    r.enabled = true;
    r.source = normSource(y.getString("sonde.source", r.source), r.source);
    r.host = y.getString("sonde.host", "");
    r.port = clampInt(y.getInt("sonde.port", 0), 0, 65535);
    r.name = y.getString("sonde.gateway_name", "");
    r.user = y.getString("sonde.user", "");
    r.password = y.getString("sonde.password", "");
  }
  for (int i = 0; i < MAX_RX; i++) {
    RxConfig& r = rx[i];
    std::string p = "rx" + std::to_string(i + 1) + ".";
    r.enabled = y.getBool(p + "enabled", r.enabled);
    r.source = normSource(y.getString(p + "source", r.source), r.source);
    r.host = y.getString(p + "host", r.host);
    r.port = clampInt(y.getInt(p + "port", r.port), 0, 65535);
    r.name = y.getString(p + "name", r.name);
    r.user = y.getString(p + "user", r.user);
    r.password = y.getString(p + "password", r.password);
    // trim a pasted "http://" and trailing slashes
    if (r.host.rfind("http://", 0) == 0) r.host.erase(0, 7);
    while (!r.host.empty() && (r.host.back() == '/' || r.host.back() == ' ')) r.host.pop_back();
    while (!r.host.empty() && r.host.front() == ' ') r.host.erase(0, 1);
    if (r.host.empty()) r = RxConfig();  // removed receiver: clear the whole slot (no stale password)
  }

  webEnabled = y.getBool("web.enabled", webEnabled);
  webUser = y.getString("web.user", webUser);
  webPassword = y.getString("web.password", webPassword);
  if (webUser.empty()) webUser = "admin";
}

// ---------- YAML writer ----------
static std::string q(const std::string& v) {  // quote strings safely for SimpleYaml
  if (v.find('"') == std::string::npos) return "\"" + v + "\"";
  if (v.find('\'') == std::string::npos) return "'" + v + "'";
  std::string r = v;
  for (auto& c : r)
    if (c == '"') c = '\'';
  return "\"" + r + "\"";
}
static std::string num(double v, int decimals) {
  char b[32];
  snprintf(b, sizeof(b), "%.*f", decimals, v);
  return b;
}
static std::string num(long v) { return std::to_string(v); }

std::string AppConfig::toYaml(bool allSlots) const {
  std::string y;
  y += "# ---------------------------------------------------------------\n";
  y += "#  OpenWX T-Display S3 weather station - configuration\n";
  y += "#  Edit on the device web page (http://<ip>/) or here and run\n";
  y += "#  PlatformIO \"Upload Filesystem Image\" (pio run -t uploadfs).\n";
  y += "# ---------------------------------------------------------------\n\n";
  y += "location:\n";
  y += "  name: " + q(locationName) + "\n";
  y += "  latitude: " + num(latitude, 4) + "\n";
  y += "  longitude: " + num(longitude, 4) + "\n\n";
  y += "weather:\n";
  y += "  api_url: " + q(apiUrl) + "\n";
  y += std::string("  units: ") + (imperial ? "imperial" : "metric") + "               # metric | imperial\n";
  y += std::string("  pressure: ") + (pressureMsl ? "msl" : "surface") + "                # msl | surface\n";
  y += "  update_interval_s: " + num((long)updateIntervalS) + "\n";
  y += "  retry_interval_s: " + num((long)retryIntervalS) + "\n";
  y += "  history_hours: " + num((long)historyHours) + "            # 6..24\n\n";
  y += "time:\n";
  y += "  timezone: " + q(timezone) + "   # POSIX TZ string\n";
  y += "  ntp_server: " + q(ntpServer) + "\n\n";
  y += "display:\n";
  y += "  rotation: " + num((long)rotation) + "                 # 1 = USB right, 3 = USB left\n";
  y += "  brightness: " + num((long)brightness) + "\n";
  y += "  brightness_levels: [";
  for (int i = 0; i < brightnessLevelCount; i++) y += (i ? ", " : "") + num((long)brightnessLevels[i]);
  y += "]\n";
  y += "  night_brightness: " + num((long)nightBrightness) + "\n";
  y += "  night_from: " + num((long)nightFrom) + "               # night_from = night_to disables dimming\n";
  y += "  night_to: " + num((long)nightTo) + "\n";
  y += "  fps: " + num((long)fps) + "\n";
  y += "  weather_screens: [";
  bool first = true;
  for (int k = 2; k <= 4; k++)
    if (wxScreen[k]) {
      y += (first ? "" : ", ") + num((long)k);
      first = false;
    }
  y += "]   # extra screens: 2 = data tiles, 3 = temp + humidity, 4 = pressure + wind\n";
  y += "  info_screen: " + std::string(infoScreen ? "true" : "false") + "         # system info page\n";
  y += "  boot_screen: " + std::string(bootScreen ? "true" : "false") + "         # boot / logo screen as last page\n";
  y += "  toggle_s: " + num((long)toggleS) + "                # radiosonde rotation: seconds per sonde\n\n";
  y += "wifi:\n";
  y += "  hostname: " + q(hostname) + "\n";
  y += "  ap_name: " + q(apName) + "\n";
  y += "  ap_password: " + q(apPassword) + "\n";
  y += "  portal_timeout_s: " + num((long)portalTimeoutS) + "\n\n";
  y += "sonde:\n";
  y += std::string("  enabled: ") + (sondeEnabled ? "true" : "false") + "              # radiosonde page + monitor\n";
  y += "  update_interval_s: " + num((long)sondeIntervalS) + "\n";
  y += "  max_age_s: " + num((long)sondeMaxAgeS) + "             # older sondes move to 'recently received'\n\n";
  y += "# Receivers: up to 10 sections rx1: .. rx10:  source = openwxsdr | openwxttgo | openwxdeck\n";
  y += "# port 0 = default (OpenWXSDR 5000, OpenWXTTGO / OpenWXDeck 80); name empty = read from receiver\n";
  for (int i = 0; i < MAX_RX; i++) {
    const RxConfig& r = rx[i];
    if (!r.used() && !allSlots) continue;
    y += "rx" + std::to_string(i + 1) + ":\n";
    y += std::string("  enabled: ") + (r.enabled ? "true" : "false") + "\n";
    y += "  source: " + r.source + "\n";
    y += "  host: " + q(r.host) + "\n";
    y += "  port: " + num((long)r.port) + "\n";
    y += "  name: " + q(r.name) + "\n";
    y += "  user: " + q(r.user) + "\n";
    y += "  password: " + q(r.password) + "\n";
  }
  y += "\n";
  y += "web:\n";
  y += std::string("  enabled: ") + (webEnabled ? "true" : "false") + "\n";
  y += "  user: " + q(webUser) + "\n";
  y += "  password: " + q(webPassword) + "            # empty = no login\n";
  return y;
}

// ---------- loader (ESP32 only) ----------
#ifdef ARDUINO
#include <Arduino.h>
#include <SPIFFS.h>

bool loadConfig(std::string& status) {
  if (!SPIFFS.begin(false)) {  // do not auto-format: keeps boot fast, shows a clear message
    status = "No SPIFFS - defaults used";
    Serial.println("[CFG] SPIFFS mount failed -> upload the filesystem image (pio run -t uploadfs)");
    return false;
  }
  File f = SPIFFS.open("/config.yaml", "r");
  if (!f) {
    status = "No config.yaml - defaults used";
    Serial.println("[CFG] /config.yaml not found -> built-in defaults");
    return false;
  }
  std::string text;
  text.reserve(f.size() + 1);
  while (f.available()) text += (char)f.read();
  f.close();

  SimpleYaml y;
  if (!y.parse(text)) {
    status = "config.yaml empty - defaults used";
    return false;
  }
  cfg.applyYaml(y);
  Serial.printf("[CFG] config.yaml loaded (%u keys)\n", (unsigned)y.entries().size());
  for (auto& kv : y.entries()) {
    bool secret = kv.first.find("password") != std::string::npos;
    Serial.printf("[CFG]   %s = %s\n", kv.first.c_str(), secret ? "***" : kv.second.c_str());
  }
  status = "config.yaml loaded";
  return true;
}

static bool ensureFs() {
  if (SPIFFS.begin(false)) return true;
  Serial.println("[CFG] Formatting SPIFFS (first use) ...");
  return SPIFFS.begin(true);
}

static bool writeFile(const std::string& text) {
  if (!ensureFs()) return false;
  File f = SPIFFS.open("/config.yaml.tmp", "w");
  if (!f) return false;
  size_t n = f.write((const uint8_t*)text.data(), text.size());
  f.close();
  if (n != text.size()) return false;
  SPIFFS.remove("/config.yaml");
  return SPIFFS.rename("/config.yaml.tmp", "/config.yaml");
}

bool saveConfig() {
  bool ok = writeFile(cfg.toYaml());
  Serial.println(ok ? "[CFG] config.yaml saved" : "[CFG] ERROR: saving config.yaml failed");
  return ok;
}

bool saveRawConfig(const std::string& text, std::string& error) {
  SimpleYaml y;
  if (!y.parse(text)) {
    error = "No valid 'key: value' entries found";
    return false;
  }
  if (!writeFile(text)) {
    error = "Writing SPIFFS failed";
    return false;
  }
  AppConfig fresh;  // start from defaults so removed keys fall back cleanly
  fresh.applyYaml(y);
  cfg = fresh;
  return true;
}

std::string readRawConfig() {
  std::string text;
  if (!SPIFFS.begin(false)) return text;
  File f = SPIFFS.open("/config.yaml", "r");
  if (!f) return text;
  text.reserve(f.size() + 1);
  while (f.available()) text += (char)f.read();
  f.close();
  return text;
}
#endif
