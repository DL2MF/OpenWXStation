// ---------------------------------------------------------------
//  webconfig.cpp - small REST API + single page for editing config.yaml
//
//  GET  /               configuration page
//  GET  /api/config     current settings as flat JSON ("section.key": value, passwords hidden)
//  POST /api/config     form fields "section.key" -> validate, save config.yaml, apply
//  GET  /api/status     live status (weather, WiFi, memory)
//  GET  /config.yaml    download the stored file
//  POST /api/yaml       replace config.yaml with raw text (body)
//  POST /api/refresh    fetch weather now
//  POST /api/reboot     restart the board
//  GET  /screen.html    device screen viewer (popup, like OpenWXDeck)
//  GET  /api/screen     current screen, RLE RGB565 ("OWXS" format of OpenWXDeck)
//  POST /api/page       next display page (like KEY)
// ---------------------------------------------------------------
#include "webconfig.h"
#include <algorithm>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <ArduinoJson.h>
#include "config.h"
#include "webpage.h"
#include "sondeapi.h"

static WebServer server(80);
static bool running = false;

static bool isSecretKey(const std::string& k) { return k.find("password") != std::string::npos; }

static bool checkAuth() {
  if (cfg.webPassword.empty()) return true;
  if (server.authenticate(cfg.webUser.c_str(), cfg.webPassword.c_str())) return true;
  server.requestAuthentication(BASIC_AUTH, "OpenWX Weather Station");
  return false;
}

static void sendJson(int code, const String& body) {
  server.sendHeader("Cache-Control", "no-store");
  server.send(code, "application/json", body);
}

static void handleRoot() {
  if (!checkAuth()) return;
  server.sendHeader("Content-Encoding", "gzip");
  server.sendHeader("Cache-Control", "no-cache");
  server.send_P(200, "text/html; charset=utf-8", (const char*)WEB_PAGE_GZ, WEB_PAGE_GZ_LEN);
}

// All known keys = the keys cfg.toYaml() writes. Used for output and as input whitelist.
static SimpleYaml currentAsYaml() {
  SimpleYaml y;
  y.parse(cfg.toYaml(true));
  return y;
}

static void handleGetConfig() {
  if (!checkAuth()) return;
  SimpleYaml y = currentAsYaml();
  DynamicJsonDocument doc(4096);
  for (auto& kv : y.entries()) {
    if (isSecretKey(kv.first)) {
      doc[kv.first] = "";
      doc[kv.first + "_set"] = !kv.second.empty();
    } else {
      doc[kv.first] = kv.second;
    }
  }
  String out;
  serializeJson(doc, out);
  sendJson(200, out);
}

static void handlePostConfig() {
  if (!checkAuth()) return;
  SimpleYaml known = currentAsYaml();
  SimpleYaml in;
  int n = 0;
  for (auto& kv : known.entries()) {
    String k = kv.first.c_str();
    if (!server.hasArg(k)) continue;
    String v = server.arg(k);
    v.trim();
    if (isSecretKey(kv.first)) {
      if (server.hasArg(k + "_clear")) v = "";      // explicit "no password"
      else if (v.length() == 0) continue;           // empty field = keep current password
    }
    in.set(kv.first, v.c_str());
    n++;
  }
  AppConfig next = cfg;
  next.applyYaml(in);
  bool restart = next.hostname != cfg.hostname || next.webEnabled != cfg.webEnabled;
  cfg = next;
  bool ok = saveConfig();
  onConfigApplied();
  Serial.printf("[WEB] %d settings received, saved=%d\n", n, ok);
  sendJson(ok ? 200 : 500, String("{\"ok\":") + (ok ? "true" : "false") + ",\"restart\":" +
                               (restart ? "true" : "false") + "}");
}

static void handleGetYaml() {
  if (!checkAuth()) return;
  std::string text = readRawConfig();
  if (text.empty()) text = cfg.toYaml();
  server.sendHeader("Content-Disposition", "inline; filename=config.yaml");
  server.send(200, "text/plain; charset=utf-8", text.c_str());
}

static void handlePostYaml() {
  if (!checkAuth()) return;
  std::string err;
  std::string body = server.arg("plain").c_str();
  if (saveRawConfig(body, err)) {
    onConfigApplied();
    sendJson(200, "{\"ok\":true}");
  } else {
    sendJson(400, String("{\"ok\":false,\"error\":\"") + err.c_str() + "\"}");
  }
}

// Test a receiver with the (unsaved) form values:
// /api/sondetest?slot=1..10&source=&host=&port=&user=&password=
static void handleSondeTest() {
  if (!checkAuth()) return;
  RxConfig rc;
  int slot = server.arg("slot").toInt();
  rc.source = server.arg("source").c_str();
  rc.host = server.arg("host").c_str();
  rc.port = server.arg("port").toInt();
  rc.user = server.arg("user").c_str();
  rc.password = server.arg("password").c_str();
  if (rc.password.empty() && slot >= 1 && slot <= MAX_RX) rc.password = cfg.rx[slot - 1].password;  // stored one
  SondeData newest;
  RxInfo info;
  int count = 0;
  unsigned long t0 = millis();
  String err = rc.host.empty() ? String("no host") : sondeApiTest(rc, newest, count, info);
  DynamicJsonDocument d(768);
  d["ok"] = err.length() == 0;
  d["error"] = err;
  d["ms"] = millis() - t0;
  d["count"] = count;
  d["serial"] = newest.serial;
  d["type"] = newest.type;
  d["name"] = info.name;
  d["version"] = info.version;
  String out;
  serializeJson(d, out);
  sendJson(200, out);
}

// Everything the radiosonde monitor page shows (receivers, health, merged sondes)
static void handleRadiosonde() {
  if (!checkAuth()) return;
  sondeApiWebActive();  // poll at the configured interval while someone is watching
  DynamicJsonDocument doc(40960);
  sondeApiBuildJson(doc);
  String out;
  serializeJson(doc, out);
  sendJson(200, out);
}

static void handleStatus() {
  if (!checkAuth()) return;
  sendJson(200, webStatusJson());
}

// Device screen popup (like OpenWXDeck's screen.html)
static void handleScreenPage() {
  if (!checkAuth()) return;
  server.sendHeader("Content-Encoding", "gzip");
  server.sendHeader("Cache-Control", "no-cache");
  server.send_P(200, "text/html; charset=utf-8", (const char*)SCREEN_PAGE_GZ, SCREEN_PAGE_GZ_LEN);
}

static void handleScreen() {
  if (!checkAuth()) return;
  size_t len = 0;
  uint8_t* img = screenImage(len);
  if (!img) {
    server.send(503, "text/plain", "no screen image yet");
    return;
  }
  server.sendHeader("Cache-Control", "no-store");
  server.setContentLength(len);
  server.send(200, "application/octet-stream", "");
  // small pieces; stop if the browser went away instead of blocking the loop
  WiFiClient cl = server.client();
  for (size_t off = 0; off < len && cl.connected();) {
    size_t n = std::min((size_t)2048, len - off);
    size_t w = cl.write(img + off, n);
    if (w == 0) break;
    off += w;
  }
  free(img);
}

static void handleNextPage() {
  if (!checkAuth()) return;
  requestNextPage();
  sendJson(200, "{\"ok\":true}");
}

static void handleRefresh() {
  if (!checkAuth()) return;
  requestWeatherRefresh();
  sendJson(200, "{\"ok\":true}");
}

static void handleReboot() {
  if (!checkAuth()) return;
  sendJson(200, "{\"ok\":true}");
  requestReboot();
}

void startWebServer() {
  if (!cfg.webEnabled || running) return;
  if (MDNS.begin(cfg.hostname.c_str())) {
    MDNS.addService("http", "tcp", 80);
    Serial.printf("[WEB] mDNS: http://%s.local/\n", cfg.hostname.c_str());
  }
  static bool routesAdded = false;  // server may be stopped/started around the WiFi portal
  if (!routesAdded) {
    server.on("/", HTTP_GET, handleRoot);
    server.on("/api/config", HTTP_GET, handleGetConfig);
    server.on("/api/config", HTTP_POST, handlePostConfig);
    server.on("/api/status", HTTP_GET, handleStatus);
    server.on("/api/sondetest", HTTP_GET, handleSondeTest);
    server.on("/api/radiosonde", HTTP_GET, handleRadiosonde);
    server.on("/config.yaml", HTTP_GET, handleGetYaml);
    server.on("/api/yaml", HTTP_POST, handlePostYaml);
    server.on("/api/refresh", HTTP_POST, handleRefresh);
    server.on("/api/reboot", HTTP_POST, handleReboot);
    server.on("/screen.html", HTTP_GET, handleScreenPage);
    server.on("/api/screen", HTTP_GET, handleScreen);
    server.on("/api/page", HTTP_POST, handleNextPage);
    server.onNotFound([]() { server.send(404, "text/plain", "Not found"); });
    routesAdded = true;
  }
  server.begin();
  running = true;
  Serial.println("[WEB] Config page: http://" + WiFi.localIP().toString() + "/");
}

void stopWebServer() {
  if (!running) return;
  server.stop();
  MDNS.end();
  running = false;
}

void handleWebServer() {
  if (running) server.handleClient();
}
