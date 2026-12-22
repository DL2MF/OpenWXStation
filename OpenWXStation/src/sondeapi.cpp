// ---------------------------------------------------------------
//  sondeapi.cpp - OpenWXSDR / OpenWXTTGO / OpenWXDeck multi-receiver client
// ---------------------------------------------------------------
#include "sondeapi.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cstdlib>

static void copyStr(char* dst, size_t n, const char* src) {
  if (!src) src = "";
  strncpy(dst, src, n - 1);
  dst[n - 1] = 0;
}

static float f(JsonVariantConst v) { return v.is<float>() ? v.as<float>() : NAN; }
static double d(JsonVariantConst v) { return v.is<double>() ? v.as<double>() : NAN; }
static const char* str(JsonVariantConst v) { return v.is<const char*>() ? v.as<const char*>() : ""; }

double toMHz(double fr) {
  if (std::isnan(fr) || fr <= 0) return NAN;
  if (fr > 1e6) return fr / 1e6;  // Hz
  if (fr > 1e4) return fr / 1e3;  // kHz
  return fr;                      // MHz
}

// ---- /lastheard.txt line format (host-testable) ----
static void putField(std::string& o, const char* v) {  // ';' and line breaks would break the format
  for (const char* p = v; *p; p++) o += (*p == ';' || *p == '\n' || *p == '\r') ? ',' : *p;
  o += ';';
}
static void putField(std::string& o, double v, int dec) {
  if (!std::isnan(v)) {
    char b[24];
    snprintf(b, sizeof(b), "%.*f", dec, v);
    o += b;
  }
  o += ';';
}

std::string lastheardLine(const SondeData& d, time_t heardUtc, const char* rx) {
  std::string o;
  putField(o, d.serial);
  putField(o, d.type);
  putField(o, d.freqMHz, 3);
  putField(o, d.launchsite);
  putField(o, d.lat, 5);
  putField(o, d.lon, 5);
  putField(o, d.alt, 0);
  putField(o, d.vv, 1);
  putField(o, d.temp, 1);
  putField(o, d.hum, 0);
  putField(o, d.pres, 1);
  putField(o, d.batt, 2);
  putField(o, d.rssi, 0);
  o += std::to_string((long long)heardUtc);
  o += ';';
  for (const char* p = rx ? rx : ""; *p; p++) o += (*p == ';' || *p == '\n' || *p == '\r') ? ',' : *p;
  return o;
}

bool parseLastheardLine(const char* line, SondeData& d, time_t& heardUtc, std::string& rx) {
  if (!line || !*line || *line == '#') return false;
  std::string fld[15];
  int n = 0;
  for (const char* p = line; n < 15; p++) {
    if (*p == ';' || *p == 0 || *p == '\r' || *p == '\n') {
      n++;
      if (*p != ';') break;
    } else {
      fld[n] += *p;
    }
  }
  if (n < 14 || fld[0].empty()) return false;
  auto num = [](const std::string& v) { return v.empty() ? NAN : atof(v.c_str()); };
  d = SondeData();
  copyStr(d.serial, sizeof(d.serial), fld[0].c_str());
  copyStr(d.type, sizeof(d.type), fld[1].c_str());
  d.freqMHz = num(fld[2]);
  copyStr(d.launchsite, sizeof(d.launchsite), fld[3].c_str());
  d.lat = num(fld[4]);
  d.lon = num(fld[5]);
  d.alt = (float)num(fld[6]);
  d.vv = (float)num(fld[7]);
  d.temp = (float)num(fld[8]);
  d.hum = (float)num(fld[9]);
  d.pres = (float)num(fld[10]);
  d.batt = (float)num(fld[11]);
  d.rssi = (float)num(fld[12]);
  heardUtc = (time_t)atoll(fld[13].c_str());
  rx = n >= 15 ? fld[14] : "";
  d.valid = true;
  return heardUtc > 0;
}

// days since 1970-01-01 for a civil date (Howard Hinnant's algorithm)
static long daysFromCivil(int y, unsigned m, unsigned dd) {
  y -= m <= 2;
  const long era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + dd - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (long)doe - 719468;
}

time_t parseIsoUtc(const char* s) {
  if (!s) return 0;
  int Y, M, D, h, m, sec;
  if (sscanf(s, "%d-%d-%dT%d:%d:%d", &Y, &M, &D, &h, &m, &sec) != 6 &&
      sscanf(s, "%d-%d-%d %d:%d:%d", &Y, &M, &D, &h, &m, &sec) != 6)
    return 0;
  if (Y < 2000 || M < 1 || M > 12 || D < 1 || D > 31) return 0;
  return (time_t)(daysFromCivil(Y, (unsigned)M, (unsigned)D) * 86400L + h * 3600L + m * 60L + sec);
}

// ===============================================================
//  sonde parsers
// ===============================================================
static void fleetOne(JsonObject s, SondeData& out, time_t t, time_t nowUtc) {
  const char* ser = s["serial"] | (const char*)nullptr;
  if (!ser) ser = s["id"] | "";
  copyStr(out.serial, sizeof(out.serial), ser);
  const char* type = str(s["type"]);
  const char* sub = str(s["subtype"]);  // e.g. RS41-SGP, DFM17
  copyStr(out.type, sizeof(out.type), *sub ? sub : type);
  copyStr(out.launchsite, sizeof(out.launchsite), str(s["launchsite"]));
  out.freqMHz = toMHz(d(s["frequency"]));
  out.lat = d(s["lat"]);
  out.lon = d(s["lon"]);
  out.alt = f(s["alt"]);
  out.vv = f(s["vel_v"]);
  out.temp = f(s["temp"]);
  out.hum = f(s["humidity"]);
  out.pres = f(s["pressure"]);
  out.batt = s["batt"].is<float>() ? f(s["batt"]) : f(s["battery"]);
  out.rssi = f(s["rssi"]);
  out.ageS = (t > 0 && nowUtc > 1600000000) ? (long)(nowUtc - t) : -1;
  if (out.ageS < -60) out.ageS = -1;  // clocks disagree -> unknown
  else if (out.ageS < 0) out.ageS = 0;
  out.valid = out.serial[0] != 0;
}

// OpenWXSDR and OpenWXTTGO share the fleet-monitor shape:
// {"sondes":[{"serial","type","frequency","lat","lon","alt","vel_v","temp","humidity","pressure",
//             "batt"|"battery","rssi","reception_time","launchsite"}...]}
int parseFleetSondesAll(JsonDocument& doc, SondeData* out, int max, time_t nowUtc, int* total) {
  JsonArray arr = doc["sondes"].as<JsonArray>();
  if (total) *total = arr.isNull() ? 0 : (int)arr.size();
  if (arr.isNull() || max <= 0) return 0;

  struct Item { JsonObject o; time_t t; int idx; };
  Item items[64];
  int n = 0, idx = 0;
  for (JsonObject s : arr) {
    if (n >= 64) break;
    const char* rt = s["reception_time"] | (const char*)nullptr;
    if (!rt) rt = s["timestamp"] | (const char*)nullptr;
    items[n++] = {s, parseIsoUtc(rt), idx++};
  }
  // newest reception first; entries without a time keep their order at the end
  std::stable_sort(items, items + n, [](const Item& a, const Item& b) { return a.t > b.t; });
  int w = 0;
  for (int i = 0; i < n && w < max; i++) {
    out[w] = SondeData();
    fleetOne(items[i].o, out[w], items[i].t, nowUtc);
    if (out[w].valid) out[w++].sondeCount = (int)arr.size();
  }
  return w;
}

bool parseFleetSondes(JsonDocument& doc, SondeData& out, time_t nowUtc) {
  out = SondeData();
  return parseFleetSondesAll(doc, &out, 1, nowUtc) == 1;
}

// OpenWXDeck /api/status: "sonde" block + "frequency.site_name"
bool parseDeckStatus(JsonDocument& doc, SondeData& out) {
  out = SondeData();
  JsonObject s = doc["sonde"];
  if (s.isNull()) return false;
  copyStr(out.serial, sizeof(out.serial), str(s["serial"]));
  copyStr(out.type, sizeof(out.type), str(s["type"]));
  const char* site = str(doc["frequency"]["site_name"]);
  if (!*site) site = str(doc["frequency"]["site"]);
  copyStr(out.launchsite, sizeof(out.launchsite), site);
  out.freqMHz = toMHz(d(s["rx_mhz"]));
  if (s["gps"] | true) {
    out.lat = d(s["lat"]);
    out.lon = d(s["lon"]);
  }
  out.alt = f(s["alt_m"]);
  out.vv = f(s["vel_v"]);
  out.temp = f(s["temp_c"]);
  out.hum = f(s["humidity"]);   // not reported by current firmware, kept for later versions
  out.pres = f(s["pressure"]);
  out.batt = f(s["batt_v"]);
  out.rssi = f(s["rssi_dbm"]);
  long ms = s["last_seen_ms"].is<long>() ? s["last_seen_ms"].as<long>() : -1L;
  out.ageS = ms >= 0 ? ms / 1000 : -1;
  out.sondeCount = out.serial[0] ? 1 : 0;
  out.valid = out.serial[0] != 0;
  return out.valid;
}

// ===============================================================
//  receiver info parsers
// ===============================================================
static void setIf(char* dst, size_t n, const char* v) {
  if (v && *v) copyStr(dst, n, v);
}

static void freqList(JsonVariantConst arr, char* dst, size_t n) {
  if (!arr.is<JsonArrayConst>()) return;
  std::string s;
  for (JsonVariantConst v : arr.as<JsonArrayConst>()) {
    double mhz = toMHz(v.as<double>());
    if (std::isnan(mhz)) continue;
    char b[16];
    snprintf(b, sizeof(b), "%.3f", mhz);
    if (!s.empty()) s += " ";
    s += b;
  }
  if (!s.empty()) copyStr(dst, n, s.c_str());
}

void parseSdrGateway(JsonDocument& doc, RxInfo& i) {
  const char* nm = str(doc["name"]);
  if (strcmp(nm, "Gateway")) setIf(i.name, sizeof(i.name), nm);  // "Gateway" = no callsign configured
  setIf(i.version, sizeof(i.version), str(doc["version"]));
  const char* hw = str(doc["hardware"]);
  const char* rcv = str(doc["receiver"]);
  char b[56];
  if (*hw && *rcv && strcmp(rcv, "Unknown")) {
    snprintf(b, sizeof(b), "%s / %s", hw, rcv);
    setIf(i.hardware, sizeof(i.hardware), b);
  } else {
    setIf(i.hardware, sizeof(i.hardware), *hw ? hw : rcv);
  }
  if (strcmp(str(doc["antenna"]), "Unknown")) setIf(i.antenna, sizeof(i.antenna), str(doc["antenna"]));
  double la = d(doc["lat"]), lo = d(doc["lon"]);
  if (!std::isnan(la) && !std::isnan(lo) && (la != 0 || lo != 0)) {
    i.lat = la;
    i.lon = lo;
  }
  if (doc["total_frames"].is<long>()) i.frames = doc["total_frames"].as<long>();
  if (doc["active_sondes"].is<int>()) i.active = doc["active_sondes"].as<int>();
}

// "station" block: OpenWXSDR /api/status (2026-09+) and /api/config (all versions), OpenWXDeck /api/config.
// The callsign always wins; receiver / antenna / position only fill gaps (the gateway's
// "Pi 4 / RTL-SDR" hardware text is more informative than the bare receiver name).
void parseStationBlock(JsonDocument& doc, RxInfo& i) {
  JsonObject st = doc["station"];
  if (st.isNull()) return;
  setIf(i.name, sizeof(i.name), str(st["callsign"]));
  if (!i.hardware[0]) setIf(i.hardware, sizeof(i.hardware), str(st["receiver"]));
  if (!i.antenna[0] && strcmp(str(st["antenna"]), "Unknown")) setIf(i.antenna, sizeof(i.antenna), str(st["antenna"]));
  double la = d(st["lat"]), lo = d(st["lon"]);
  if (std::isnan(i.lat) && !std::isnan(la) && !std::isnan(lo) && (la != 0 || lo != 0)) {
    i.lat = la;
    i.lon = lo;
  }
}

void parseFleetStatus(JsonDocument& doc, RxInfo& i) {
  parseStationBlock(doc, i);
  if (doc["uptime_seconds"].is<long>()) i.uptimeS = doc["uptime_seconds"].as<long>();
  if (doc["cpu_percent"].is<float>()) i.cpu = doc["cpu_percent"].as<float>();
  if (doc["memory_percent"].is<float>()) i.mem = doc["memory_percent"].as<float>();
  if (doc["total_frames"].is<long>()) i.frames = doc["total_frames"].as<long>();
  if (doc["active_sondes"].is<int>()) i.active = doc["active_sondes"].as<int>();
  if (!i.version[0]) setIf(i.version, sizeof(i.version), str(doc["software_version"]));
  freqList(doc["frequencies"], i.freqs, sizeof(i.freqs));
}

void parseTtgoLive(JsonDocument& doc, RxInfo& i) {
  JsonObject rx = doc["rx"];
  if (!rx.isNull()) {
    setIf(i.name, sizeof(i.name), str(rx["call"]));
    if (!i.name[0]) setIf(i.name, sizeof(i.name), str(rx["host"]));
    setIf(i.version, sizeof(i.version), str(rx["sw"]));
    setIf(i.hardware, sizeof(i.hardware), str(rx["board"]));
    setIf(i.antenna, sizeof(i.antenna), str(rx["antenna"]));
    if (rx["uptime"].is<long>()) i.uptimeS = rx["uptime"].as<long>();
    if (rx["cpu"].is<float>()) i.cpu = rx["cpu"].as<float>();
    if (rx["frames"].is<long>()) i.frames = rx["frames"].as<long>();
    long heap = rx["heap"] | -1L, size = rx["heapsize"] | -1L;
    if (heap >= 0 && size > 0) i.mem = 100.0f * (size - heap) / size;
  }
  double la = d(doc["gps"]["lat"]), lo = d(doc["gps"]["lon"]);
  if (!std::isnan(la) && !std::isnan(lo) && (la != 0 || lo != 0)) {
    i.lat = la;
    i.lon = lo;
  }
}

void parseDeckConfig(JsonDocument& doc, RxInfo& i) {
  JsonObject st = doc["station"];
  if (st.isNull()) return;
  setIf(i.name, sizeof(i.name), str(st["callsign"]));
  setIf(i.hardware, sizeof(i.hardware), str(st["receiver"]));
  setIf(i.antenna, sizeof(i.antenna), str(st["antenna"]));
  double la = d(st["lat"]), lo = d(st["lon"]);
  if (!std::isnan(la) && !std::isnan(lo) && (la != 0 || lo != 0)) {
    i.lat = la;
    i.lon = lo;
  }
}

void parseDeckStatusInfo(JsonDocument& doc, RxInfo& i) {
  setIf(i.version, sizeof(i.version), str(doc["version"]));
  JsonObject sys = doc["system"];
  if (sys["cpu"].is<float>()) i.cpu = sys["cpu"].as<float>();
  if (sys["ram"].is<float>()) i.mem = sys["ram"].as<float>();
  if (sys["uptime_s"].is<long>()) i.uptimeS = sys["uptime_s"].as<long>();
  if (doc["counters"]["valid"].is<long>()) i.frames = doc["counters"]["valid"].as<long>();
  double mhz = toMHz(d(doc["frequency"]["mhz"]));
  if (!std::isnan(mhz)) snprintf(i.freqs, sizeof(i.freqs), "%.3f", mhz);
  if (std::isnan(i.lat)) {  // the deck's own GPS if the config has no station position
    double la = d(doc["local"]["lat"]), lo = d(doc["local"]["lon"]);
    if (!std::isnan(la) && !std::isnan(lo) && (la != 0 || lo != 0)) {
      i.lat = la;
      i.lon = lo;
    }
  }
  i.active = (doc["sonde"]["heard"] | false) ? 1 : 0;
}

std::string normalizeHealth(JsonDocument& doc) {
  StaticJsonDocument<1024> out;
  JsonArray a = out.to<JsonArray>();
  JsonObject root = doc.as<JsonObject>();
  if (root.isNull()) return "[]";
  int n = 0;
  for (JsonPair kv : root) {
    const char* k = kv.key().c_str();
    if (!strcmp(k, "timestamp") || !strcmp(k, "last_frame_time") || !strcmp(k, "build") ||
        (!strcmp(k, "radio") && root.containsKey("rtlsdr")))
      continue;  // TTGO sends "radio" as a copy of "rtlsdr"
    JsonVariant v = kv.value();
    std::string val;
    if (v.is<const char*>()) {
      val = v.as<const char*>();
    } else if (v.is<JsonObject>() && v["status"].is<const char*>()) {
      val = v["status"].as<const char*>();
      if (v["active_decoders"].is<int>() && v["active_decoders"].as<int>() > 0)
        val += " (" + std::to_string(v["active_decoders"].as<int>()) + ")";
    } else if (v.is<bool>()) {
      val = v.as<bool>() ? "yes" : "no";
    } else {
      continue;  // numbers and counter blocks are not health states
    }
    if (val.size() > 40) val.resize(40);
    JsonArray it = a.createNestedArray();
    it.add(k);
    it.add(val);
    if (++n >= 14) break;
  }
  char buf[1024];
  size_t len = serializeJson(out, buf, sizeof(buf));
  return std::string(buf, len);
}

// ===============================================================
//  ESP32 polling task
// ===============================================================
#ifdef ARDUINO
#include <WiFi.h>
#include <HTTPClient.h>
#include <SPIFFS.h>

struct RxState {
  bool online = false;
  int fails = 0;
  char error[64] = "";
  int latencyMs = -1;
  unsigned long okMs = 0;      // last successful sonde poll
  RxInfo info;
  unsigned long infoMs = 0;    // last info/health fetch
  std::string health = "[]";
  int nSondes = 0, listed = 0;
  int compact = -1;        // 1 = OpenWXSDR sent the compact answer (?path=0), 0 = full answer
  size_t lastBytes = 0;    // size of the last sonde answer
};

struct StoredSonde {
  SondeData d;
  int64_t seenMs = 0;   // millis() of the frame (may be negative before boot)
  uint16_t rxMask = 0;  // receivers that heard it
  int8_t rxLast = -1;   // receiver with the newest frame
  char rxSaved[40] = "";  // receiver name from /lastheard.txt (entry loaded after a reboot)
};

// Settings copy for the task (the web page can replace `cfg` at any time).
struct TaskCfg {
  bool enabled = false;
  unsigned long intervalS = 10, maxAgeS = 600;
  RxConfig rx[MAX_RX];
};

static SemaphoreHandle_t mtx = nullptr;
static TaskHandle_t task = nullptr;
static TaskCfg shared, tc;          // shared: written by main loop under mtx; tc: task-local
static RxState rxs[MAX_RX];         // under mtx
static StoredSonde store[MAX_SONDE_STORE];
static int storeN = 0;
static volatile bool visible = false, wantNow = true, cfgChanged = true;
static volatile unsigned long webUntil = 0;
static unsigned long lastPoll[MAX_RX];

static void lock() { xSemaphoreTake(mtx, portMAX_DELAY); }
static void unlock() { xSemaphoreGive(mtx); }

static void snapshotConfig() {  // main loop context
  TaskCfg n;
  n.enabled = cfg.sondeEnabled;
  n.intervalS = cfg.sondeIntervalS;
  n.maxAgeS = cfg.sondeMaxAgeS;
  for (int i = 0; i < MAX_RX; i++) n.rx[i] = cfg.rx[i];
  lock();
  shared = n;
  unlock();
}

static const char* rxName(int i) {  // under mtx
  if (i < 0 || i >= MAX_RX) return "";
  if (!tc.rx[i].name.empty()) return tc.rx[i].name.c_str();
  if (rxs[i].info.name[0]) return rxs[i].info.name;
  return tc.rx[i].host.c_str();
}

static int64_t nowMs() { return (int64_t)millis(); }

static const char* storeRx(const StoredSonde& s) {  // under mtx
  return s.rxLast >= 0 ? rxName(s.rxLast) : s.rxSaved;
}

// ---- /lastheard.txt persistence ----
#define LASTHEARD_PATH "/lastheard.txt"
#define LASTHEARD_TMP "/lastheard.tmp"
#define LASTHEARD_SAVE_MS (5 * 60 * 1000UL)  // at most one flash write per 5 minutes
static bool lhLoaded = false, lhDirty = false;
static unsigned long lhSavedMs = 0;
static SemaphoreHandle_t fileMtx = nullptr;
static bool clockValid() { return time(nullptr) > 1600000000; }

static long storeAgeS(const StoredSonde& s) { return (long)((nowMs() - s.seenMs) / 1000); }

// Merge one receiver's sondes into the store (under mtx).
static void upsert(int rxIdx, const SondeData& sd, unsigned long fetchedMs) {
  int64_t seen = (int64_t)fetchedMs - (sd.ageS >= 0 ? (int64_t)sd.ageS * 1000 : 0);
  int slot = -1;
  for (int i = 0; i < storeN; i++)
    if (!strcmp(store[i].d.serial, sd.serial)) {
      slot = i;
      break;
    }
  if (slot < 0) {
    if (storeN < MAX_SONDE_STORE) {
      slot = storeN++;
    } else {  // replace the oldest
      slot = 0;
      for (int i = 1; i < storeN; i++)
        if (store[i].seenMs < store[slot].seenMs) slot = i;
    }
    store[slot] = StoredSonde();
    store[slot].seenMs = INT64_MIN;
  }
  StoredSonde& s = store[slot];
  s.rxMask |= (uint16_t)(1u << rxIdx);
  if (seen >= s.seenMs) {  // newer frame -> take its values (keep a known launch site)
    char site[sizeof(s.d.launchsite)];
    copyStr(site, sizeof(site), s.d.launchsite);
    s.d = sd;
    if (!s.d.launchsite[0]) copyStr(s.d.launchsite, sizeof(s.d.launchsite), site);
    s.seenMs = seen;
    s.rxLast = (int8_t)rxIdx;
    lhDirty = true;
  }
}

static void expireStore() {  // under mtx: drop sondes older than 24 h
  int w = 0;
  for (int i = 0; i < storeN; i++)
    if (nowMs() - store[i].seenMs < 86400000LL) store[w++] = store[i];
  if (w != storeN) lhDirty = true;
  storeN = w;
}

// Read /lastheard.txt once the clock is set (heard times are UTC). Entries older than 24 h are skipped;
// a sonde already heard since boot keeps its newer data.
static void loadLastheard() {
  lhLoaded = true;
  File f = SPIFFS.open(LASTHEARD_PATH, "r");
  if (!f) {
    Serial.println("[SONDE] no " LASTHEARD_PATH " yet");
    return;
  }
  time_t now = time(nullptr);
  int64_t nms = nowMs();
  int added = 0;
  char line[320];
  xSemaphoreTake(fileMtx, portMAX_DELAY);
  while (f.available()) {
    int n = f.readBytesUntil('\n', line, sizeof(line) - 1);
    line[n] = 0;
    SondeData d;
    time_t heard;
    std::string rx;
    if (!parseLastheardLine(line, d, heard, rx)) continue;
    long ageS = (long)(now - heard);
    if (ageS < 0) ageS = 0;
    if (ageS >= 86400) continue;
    int64_t seen = nms - (int64_t)ageS * 1000;
    lock();
    int slot = -1;
    for (int i = 0; i < storeN; i++)
      if (!strcmp(store[i].d.serial, d.serial)) slot = i;
    if (slot < 0 && storeN < MAX_SONDE_STORE) {
      slot = storeN++;
      store[slot] = StoredSonde();
      store[slot].d = d;
      store[slot].seenMs = seen;
      copyStr(store[slot].rxSaved, sizeof(store[slot].rxSaved), rx.c_str());
      added++;
    } else if (slot >= 0 && !store[slot].d.launchsite[0] && d.launchsite[0]) {
      copyStr(store[slot].d.launchsite, sizeof(store[slot].d.launchsite), d.launchsite);
    }
    unlock();
  }
  xSemaphoreGive(fileMtx);
  f.close();
  Serial.printf("[SONDE] %d sonde(s) restored from " LASTHEARD_PATH "\n", added);
}

// Write the store to /lastheard.txt (temp file + rename, so a reset while writing keeps the old file).
static void saveLastheard() {
  if (!lhLoaded || !clockValid()) return;  // never overwrite the file before it was read
  static StoredSonde tmp[MAX_SONDE_STORE];
  static char rxn[MAX_SONDE_STORE][40];
  lock();
  int n = storeN;
  for (int i = 0; i < n; i++) {
    tmp[i] = store[i];
    copyStr(rxn[i], sizeof(rxn[i]), storeRx(store[i]));
  }
  lhDirty = false;
  unlock();
  time_t now = time(nullptr);
  int64_t nms = nowMs();
  xSemaphoreTake(fileMtx, portMAX_DELAY);
  File f = SPIFFS.open(LASTHEARD_TMP, "w");
  bool ok = (bool)f;
  if (ok) {
    f.print("# OpenWX Station last heard radiosondes (" LASTHEARD_PATH ")\n");
    f.print("# serial;type;freq;launchsite;lat;lon;alt;vv;temp;hum;pres;batt;rssi;heard_utc;rx\n");
    for (int i = 0; i < n; i++) {
      time_t heard = now - (time_t)((nms - tmp[i].seenMs) / 1000);
      std::string l = lastheardLine(tmp[i].d, heard, rxn[i]);
      l += '\n';
      if (f.write((const uint8_t*)l.data(), l.size()) != l.size()) ok = false;
    }
    f.close();
  }
  if (ok) {
    SPIFFS.remove(LASTHEARD_PATH);
    ok = SPIFFS.rename(LASTHEARD_TMP, LASTHEARD_PATH);
  }
  xSemaphoreGive(fileMtx);
  lhSavedMs = millis();
  if (!ok) {
    lock();
    lhDirty = true;  // try again next time
    unlock();
  }
  Serial.printf("[SONDE] " LASTHEARD_PATH ": %d sonde(s) %s\n", n, ok ? "saved" : "NOT saved");
}

// ---- HTTP ----
static String baseUrl(const RxConfig& c) { return "http://" + String(c.host.c_str()) + ":" + String(c.effectivePort()); }

// Buffered reader for ArduinoJson (custom reader: read() + readBytes()).
// WiFiClient::read() fetches one byte per lwIP call, so skipping a large answer (OpenWXSDR sends the
// whole flight path of every sonde) kept this task busy for seconds and starved the IDLE task on
// core 0 -> task watchdog reset. This reads 1.4 kB blocks, yields between them and gives up on
// answers that are too large or too slow.
class YieldingReader {
 public:
  YieldingReader(WiFiClient& c, uint32_t timeoutMs, size_t maxBytes)
      : c_(c), timeoutMs_(timeoutMs), maxBytes_(maxBytes), startMs_(millis()) {}
  int read() {
    if (pos_ >= len_ && !fill()) return -1;
    return buf_[pos_++];
  }
  size_t readBytes(char* dst, size_t n) {
    size_t got = 0;
    while (got < n) {
      if (pos_ >= len_ && !fill()) break;
      size_t k = std::min(n - got, len_ - pos_);
      memcpy(dst + got, buf_ + pos_, k);
      pos_ += k;
      got += k;
    }
    return got;
  }
  bool aborted() const { return aborted_; }
  size_t total() const { return total_; }

 private:
  bool fill() {
    pos_ = len_ = 0;
    for (;;) {
      if (total_ >= maxBytes_ || millis() - startMs_ > timeoutMs_) {
        aborted_ = true;
        return false;
      }
      int avail = c_.available();
      if (avail > 0) {
        int r = c_.read(buf_, std::min((size_t)avail, sizeof(buf_)));
        if (r > 0) {
          len_ = (size_t)r;
          total_ += (size_t)r;
          if ((++chunks_ & 1) == 0) vTaskDelay(1);  // let IDLE (watchdog) and WiFi run
          return true;
        }
      } else if (!c_.connected()) {
        return false;  // end of body (HTTP/1.0: server closes the connection)
      }
      vTaskDelay(pdMS_TO_TICKS(2));  // waiting for data
    }
  }
  WiFiClient& c_;
  uint8_t buf_[1436];
  size_t len_ = 0, pos_ = 0, total_ = 0;
  uint32_t timeoutMs_, maxBytes_, startMs_;
  unsigned chunks_ = 0;
  bool aborted_ = false;
};

static String getJson(const RxConfig& c, const String& path, JsonDocument& doc, JsonDocument* filter,
                      size_t* bytes = nullptr) {
  HTTPClient http;
  WiFiClient client;
  http.useHTTP10(true);  // no chunked encoding -> stream can be parsed directly
  http.setConnectTimeout(2500);
  http.setTimeout(5000);
  if (!http.begin(client, baseUrl(c) + path)) return "bad URL";
  if (!c.user.empty()) http.setAuthorization(c.user.c_str(), c.password.c_str());
  int code = http.GET();
  String err;
  if (code == 200) {
    YieldingReader rd(http.getStream(), 20000, 3 * 1024 * 1024);  // max 20 s, 3 MB
    DeserializationError e = filter ? deserializeJson(doc, rd, DeserializationOption::Filter(*filter))
                                    : deserializeJson(doc, rd);
    if (bytes) *bytes = rd.total();
    if (rd.aborted()) err = "answer too large/slow (" + String(rd.total() / 1024) + " kB)";
    else if (e) err = String("JSON ") + e.c_str();
  } else {
    err = code < 0 ? http.errorToString(code) : "HTTP " + String(code);
  }
  http.end();
  return err;
}

static void deckStatusFilter(JsonDocument& fl) {
  JsonObject s = fl.createNestedObject("sonde");
  for (const char* k : {"serial", "type", "gps", "heard", "rx_mhz", "lat", "lon", "alt_m", "vel_v", "temp_c",
                        "humidity", "pressure", "batt_v", "rssi_dbm", "last_seen_ms"})
    s[k] = true;
  fl["frequency"]["site_name"] = true;
  fl["frequency"]["site"] = true;
  fl["frequency"]["mhz"] = true;
  fl["version"] = true;
  fl["system"]["cpu"] = true;
  fl["system"]["ram"] = true;
  fl["system"]["uptime_s"] = true;
  fl["counters"]["valid"] = true;
  fl["local"]["lat"] = true;
  fl["local"]["lon"] = true;
}

// Sondes of one receiver. Returns "" on success.
// compact: 1 = OpenWXSDR honoured ?path=0, 0 = old server (full answer), -1 = not applicable
static String fetchSondes(const RxConfig& c, SondeData* out, int& n, int& listed, RxInfo* deckInfo,
                          int* compact = nullptr, size_t* bytes = nullptr) {
  DynamicJsonDocument doc(16384);
  StaticJsonDocument<768> fl;
  n = 0;
  listed = 0;
  String err;
  if (c.source == "openwxdeck") {
    deckStatusFilter(fl);
    err = getJson(c, "/api/status", doc, &fl, bytes);
    if (compact) *compact = -1;
    if (err == "") {
      if (parseDeckStatus(doc, out[0])) n = 1;
      listed = n;
      if (deckInfo) parseDeckStatusInfo(doc, *deckInfo);
    }
  } else {
    // one filter entry applies to every array element; OpenWXSDR's "path" array is dropped
    JsonObject s = fl["sondes"].createNestedObject();
    for (const char* k : {"serial", "id", "type", "subtype", "frequency", "lat", "lon", "alt", "vel_v", "temp",
                          "humidity", "pressure", "batt", "battery", "rssi", "reception_time", "timestamp",
                          "launchsite"})
      s[k] = true;
    fl["path_omitted"] = true;
    // OpenWXSDR >= 2026-09 leaves out the track arrays with ?path=0 (older versions ignore the
    // parameter and send them; the filter + YieldingReader cope with that). TTGO has no tracks.
    bool sdr = c.source == "openwxsdr";
    err = getJson(c, sdr ? "/api/sondes?path=0" : "/api/sondes", doc, &fl, bytes);
    if (compact) *compact = sdr ? ((doc["path_omitted"] | false) ? 1 : 0) : -1;
    if (err == "") n = parseFleetSondesAll(doc, out, MAX_SONDES_PER_RX, time(nullptr), &listed);
  }
  return err;
}

static void logInfoErr(const RxConfig& c, const char* path, const String& e) {
  Serial.printf("[SONDE] %s:%d info %s -> %s\n", c.host.c_str(), c.effectivePort(), path, e.c_str());
}

// Identity, system figures and health (every 60 s)
static void fetchInfo(const RxConfig& c, RxInfo& info, std::string& health) {
  DynamicJsonDocument doc(4096);
  StaticJsonDocument<512> fl;
  String e;
  if (c.source == "openwxsdr") {
    // hardware / version; ?recent=0 skips the log folder scan (older servers ignore it)
    for (const char* k : {"name", "version", "hardware", "receiver", "antenna", "lat", "lon", "total_frames", "active_sondes"})
      fl[k] = true;
    e = getJson(c, "/api/gateway?recent=0", doc, &fl);
    if (e == "") parseSdrGateway(doc, info);
    else if (e != "HTTP 404") logInfoErr(c, "/api/gateway", e);  // 404: server older than v1.0.62
  } else if (c.source == "openwxttgo") {
    for (const char* k : {"call", "host", "sw", "board", "antenna", "uptime", "cpu", "frames", "heap", "heapsize"})
      fl["rx"][k] = true;
    fl["gps"]["lat"] = true;
    fl["gps"]["lon"] = true;
    e = getJson(c, "/live.json", doc, &fl);
    if (e == "") parseTtgoLive(doc, info);
    else logInfoErr(c, "/live.json", e);
  } else {
    for (const char* k : {"callsign", "receiver", "antenna", "lat", "lon"}) fl["station"][k] = true;
    e = getJson(c, "/api/config", doc, &fl);
    if (e == "") parseDeckConfig(doc, info);
    else logInfoErr(c, "/api/config", e);
  }
  if (c.source != "openwxdeck") {
    doc.clear();
    fl.clear();
    for (const char* k : {"uptime_seconds", "cpu_percent", "memory_percent", "total_frames", "active_sondes",
                          "software_version", "frequencies"})
      fl[k] = true;
    for (const char* k : {"callsign", "receiver", "antenna", "lat", "lon"}) fl["station"][k] = true;
    e = getJson(c, "/api/status", doc, &fl);
    if (e == "") parseFleetStatus(doc, info);  // OpenWXSDR 2026-09+: includes the station block
    else logInfoErr(c, "/api/status", e);
  }
  if (c.source == "openwxsdr" && !info.name[0]) {
    // older OpenWXSDR (v1.0.61 / v1.0.62): the callsign is only in /api/config "station"
    doc.clear();
    fl.clear();
    for (const char* k : {"callsign", "receiver", "antenna", "lat", "lon"}) fl["station"][k] = true;
    e = getJson(c, "/api/config", doc, &fl);
    if (e == "") parseStationBlock(doc, info);
    else logInfoErr(c, "/api/config", e);
  }
  doc.clear();
  if (getJson(c, "/api/health", doc, nullptr) == "") health = normalizeHealth(doc);
}

static void pollReceiver(int i) {
  const RxConfig& c = tc.rx[i];
  SondeData buf[MAX_SONDES_PER_RX];
  int n = 0, listed = 0;
  RxInfo deckInfo;
  int compact = -1;
  size_t bytes = 0;
  unsigned long t0 = millis();
  String err = fetchSondes(c, buf, n, listed, c.source == "openwxdeck" ? &deckInfo : nullptr, &compact, &bytes);
  unsigned long t1 = millis();

  bool infoDue;
  lock();
  infoDue = rxs[i].infoMs == 0 || t1 - rxs[i].infoMs > 60000UL;
  unlock();

  RxInfo info;
  std::string health;
  bool gotInfo = false;
  if (err == "" && infoDue) {
    if (c.source == "openwxdeck") info = deckInfo;
    fetchInfo(c, info, health);
    gotInfo = true;
  }

  lock();
  RxState& r = rxs[i];
  if (err == "") {
    r.online = true;
    r.fails = 0;
    r.error[0] = 0;
    r.latencyMs = (int)(t1 - t0);
    r.okMs = t1;
    r.nSondes = n;
    r.listed = listed;
    r.compact = compact;
    r.lastBytes = bytes;
    if (gotInfo) {
      r.info = info;
      if (!health.empty()) r.health = health;
      r.infoMs = millis();
    } else if (c.source == "openwxdeck") {  // live figures come with every deck status
      RxInfo keep = r.info;
      keep.cpu = deckInfo.cpu;
      keep.mem = deckInfo.mem;
      keep.uptimeS = deckInfo.uptimeS;
      keep.frames = deckInfo.frames;
      if (deckInfo.freqs[0]) copyStr(keep.freqs, sizeof(keep.freqs), deckInfo.freqs);
      keep.active = deckInfo.active;
      r.info = keep;
    }
    for (int k = 0; k < n; k++) upsert(i, buf[k], t1);
  } else {
    r.online = false;
    r.fails++;
    copyStr(r.error, sizeof(r.error), err.c_str());
  }
  expireStore();
  unlock();
  if (err != "") Serial.printf("[SONDE] rx%d %s -> %s\n", i + 1, c.host.c_str(), err.c_str());
}

static void sondeTask(void*) {
  for (;;) {
    if (!lhLoaded && clockValid()) loadLastheard();
    if (lhDirty && millis() - lhSavedMs >= LASTHEARD_SAVE_MS) saveLastheard();
    lock();
    if (cfgChanged) {
      cfgChanged = false;
      for (int i = 0; i < MAX_RX; i++) {  // receiver changed -> forget its state
        if (shared.rx[i].host != tc.rx[i].host || shared.rx[i].source != tc.rx[i].source ||
            shared.rx[i].effectivePort() != tc.rx[i].effectivePort()) {
          rxs[i] = RxState();
          lastPoll[i] = 0;
        }
      }
    }
    tc = shared;
    unlock();

    bool fast = visible || (long)(webUntil - millis()) > 0;
    if (tc.enabled && WiFi.status() == WL_CONNECTED) {
      bool now = wantNow;
      wantNow = false;
      for (int i = 0; i < MAX_RX; i++) {
        const RxConfig& c = tc.rx[i];
        if (!c.used() || !c.enabled) continue;
        unsigned long iv = (fast ? tc.intervalS : std::max(60UL, tc.intervalS)) * 1000UL;
        lock();
        int fails = rxs[i].fails;
        unlock();
        if (fails >= 3) iv = std::max(iv, 60000UL);  // unreachable receiver: back off
        if (now || lastPoll[i] == 0 || millis() - lastPoll[i] >= iv) {
          pollReceiver(i);
          lastPoll[i] = millis();
        }
      }
    }
    vTaskDelay(pdMS_TO_TICKS(250));
  }
}

void sondeApiBegin() {
  if (task) return;
  mtx = xSemaphoreCreateMutex();
  fileMtx = xSemaphoreCreateMutex();
  lhSavedMs = millis();
  snapshotConfig();
  xTaskCreatePinnedToCore(sondeTask, "sondeApi", 16384, nullptr, 1, &task, 0);  // core 0, UI runs on core 1
}

void sondeApiSetVisible(bool v) {
  if (v && !visible) wantNow = true;  // fresh data when the page opens
  visible = v;
}
void sondeApiWebActive() {
  if ((long)(webUntil - millis()) <= 0) wantNow = true;
  webUntil = millis() + 30000UL;
}
void sondeApiRequestNow() { wantNow = true; }
void sondeApiFlush() {
  if (!mtx) return;
  if (!lhLoaded && clockValid()) return;  // task has not read the file yet: keep it as it is
  if (lhDirty) saveLastheard();
}
void sondeApiConfigChanged() {
  if (!mtx) return;
  snapshotConfig();
  lock();
  cfgChanged = true;
  unlock();
  wantNow = true;
}

unsigned long sondeApiLastOkMs() {
  if (!mtx) return 0;
  unsigned long best = 0;
  lock();
  for (int i = 0; i < MAX_RX; i++)
    if (rxs[i].okMs && (best == 0 || (long)(rxs[i].okMs - best) > 0)) best = rxs[i].okMs;
  unlock();
  return best;
}

SondeSummary sondeApiSummary() {
  SondeSummary s;
  if (!mtx) return s;
  lock();
  const TaskCfg& c = shared;
  for (int i = 0; i < MAX_RX; i++) {
    if (!c.rx[i].used() || !c.rx[i].enabled) continue;
    s.rxTotal++;
    if (rxs[i].online) s.rxOnline++;
    if (rxs[i].okMs) s.anyUpdate = true;
    if (!rxs[i].online && rxs[i].error[0] && !s.error[0]) copyStr(s.error, sizeof(s.error), rxs[i].error);
  }
  if (s.rxOnline > 0) s.error[0] = 0;
  s.enabled = c.enabled && s.rxTotal > 0;
  int best = -1;
  for (int i = 0; i < storeN; i++) {
    s.total++;
    if (storeAgeS(store[i]) <= (long)c.maxAgeS) s.active++;
    if (best < 0 || store[i].seenMs > store[best].seenMs) best = i;
  }
  if (best >= 0) {
    s.valid = true;
    s.d = store[best].d;
    s.ageS = storeAgeS(store[best]);
    copyStr(s.rx, sizeof(s.rx), storeRx(store[best]));
  }
  unlock();
  return s;
}

int sondeApiRecent(SondeView* out, int max) {
  if (!mtx || max <= 0) return 0;
  static StoredSonde tmp[MAX_SONDE_STORE];
  int n;
  lock();
  n = storeN;
  for (int i = 0; i < n; i++) tmp[i] = store[i];
  for (int i = 0; i < n; i++) tmp[i].rxMask = 0;  // unused here
  std::sort(tmp, tmp + n, [](const StoredSonde& a, const StoredSonde& b) { return a.seenMs > b.seenMs; });
  int m = std::min(n, max);
  for (int i = 0; i < m; i++) {
    out[i].d = tmp[i].d;
    out[i].ageS = storeAgeS(tmp[i]);
    copyStr(out[i].rx, sizeof(out[i].rx), storeRx(tmp[i]));
  }
  unlock();
  return m;
}

int sondeApiActive(SondeView* out, int max) {
  if (!mtx || max <= 0) return 0;
  int n = 0;
  lock();
  for (int i = 0; i < storeN && n < max; i++) {
    long age = storeAgeS(store[i]);
    if (age > (long)shared.maxAgeS) continue;
    out[n].d = store[i].d;
    out[n].ageS = age;
    copyStr(out[n].rx, sizeof(out[n].rx), storeRx(store[i]));
    n++;
  }
  unlock();
  std::sort(out, out + n, [](const SondeView& a, const SondeView& b) { return strcmp(a.d.serial, b.d.serial) < 0; });
  return n;
}

static void putNum(JsonObject o, const char* k, double v) {
  if (std::isnan(v)) o[k] = nullptr;
  else o[k] = v;
}

void sondeApiBuildJson(JsonDocument& doc) {
  if (!mtx) return;
  lock();
  const TaskCfg& c = shared;
  doc["enabled"] = c.enabled;
  doc["interval_s"] = c.intervalS;
  doc["max_age_s"] = c.maxAgeS;
  doc["uptime_s"] = millis() / 1000;
  JsonArray ra = doc.createNestedArray("receivers");
  for (int i = 0; i < MAX_RX; i++) {
    const RxConfig& rc = c.rx[i];
    if (!rc.used()) continue;
    const RxState& r = rxs[i];
    JsonObject o = ra.createNestedObject();
    o["idx"] = i + 1;
    o["name"] = rxName(i);
    o["source"] = rc.source.c_str();
    o["host"] = rc.host.c_str();
    o["port"] = rc.effectivePort();
    o["enabled"] = rc.enabled;
    o["online"] = r.online;
    o["polled"] = r.okMs != 0 || r.fails > 0;
    o["error"] = r.error;
    o["latency_ms"] = r.latencyMs;
    o["updated_s"] = r.okMs ? (long)((millis() - r.okMs) / 1000) : -1L;
    o["sondes"] = r.listed;
    o["compact"] = r.compact;
    o["answer_kb"] = (r.lastBytes + 512) / 1024;
    JsonObject in = o.createNestedObject("info");
    in["name"] = r.info.name;
    in["version"] = r.info.version;
    in["hardware"] = r.info.hardware;
    in["antenna"] = r.info.antenna;
    in["freqs"] = r.info.freqs;
    putNum(in, "lat", r.info.lat);
    putNum(in, "lon", r.info.lon);
    in["uptime_s"] = r.info.uptimeS;
    putNum(in, "cpu", r.info.cpu);
    putNum(in, "mem", r.info.mem);
    in["frames"] = r.info.frames;
    o["health"] = serialized(r.health.c_str(), r.health.size());
  }
  JsonArray sa = doc.createNestedArray("sondes");
  for (int i = 0; i < storeN; i++) {
    const StoredSonde& st = store[i];
    const SondeData& s = st.d;
    JsonObject o = sa.createNestedObject();
    o["serial"] = s.serial;
    o["type"] = s.type;
    o["launchsite"] = s.launchsite;
    putNum(o, "freq", s.freqMHz);
    putNum(o, "lat", s.lat);
    putNum(o, "lon", s.lon);
    putNum(o, "alt", s.alt);
    putNum(o, "vel_v", s.vv);
    putNum(o, "temp", s.temp);
    putNum(o, "humidity", s.hum);
    putNum(o, "pressure", s.pres);
    putNum(o, "batt", s.batt);
    putNum(o, "rssi", s.rssi);
    o["age_s"] = storeAgeS(st);
    o["rx_last"] = storeRx(st);
    JsonArray rx = o.createNestedArray("rx");
    for (int k = 0; k < MAX_RX; k++)
      if (st.rxMask & (1u << k)) rx.add(rxName(k));
    if (!st.rxMask && st.rxSaved[0]) rx.add(st.rxSaved);  // restored from /lastheard.txt
  }
  unlock();
}

String sondeApiTest(const RxConfig& rc, SondeData& newest, int& count, RxInfo& info) {
  SondeData buf[MAX_SONDES_PER_RX];
  int n = 0, listed = 0;
  String err = fetchSondes(rc, buf, n, listed, rc.source == "openwxdeck" ? &info : nullptr);
  count = listed;
  newest = n > 0 ? buf[0] : SondeData();
  if (err == "") {
    std::string h;
    fetchInfo(rc, info, h);
  }
  return err;
}
#endif
