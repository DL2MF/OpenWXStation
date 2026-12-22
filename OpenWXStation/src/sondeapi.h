#pragma once
// ---------------------------------------------------------------
//  sondeapi.h - radiosondes from up to 10 OpenWX receivers
//
//                sondes (fast)         info + health (every 60 s)                     port
//  openwxsdr  : GET /api/sondes      /api/gateway, /api/status, /api/health           5000
//  openwxttgo : GET /api/sondes      /live.json (rx, gps), /api/status, /api/health   80
//  openwxdeck : GET /api/status      /api/config (station), /api/health               80
//
//  Polling runs in its own FreeRTOS task; the display and web server never wait for it.
//  All sondes are merged by serial into one store (active + recently received, 24 h).
// ---------------------------------------------------------------
#include <ArduinoJson.h>
#include <cmath>
#include <stdint.h>
#include <string>
#include <time.h>

static const int MAX_SONDES_PER_RX = 8;
static const int MAX_SONDE_STORE = 40;

struct SondeData {
  bool valid = false;        // a sonde was found in the last answer
  char serial[20] = "";
  char type[20] = "";
  char launchsite[40] = "";
  double freqMHz = NAN;
  double lat = NAN, lon = NAN;
  float alt = NAN, vv = NAN;          // m, m/s (vertical velocity, + = climbing)
  float temp = NAN, hum = NAN, pres = NAN;
  float batt = NAN, rssi = NAN;
  long ageS = -1;                     // age of the frame at fetch time, -1 = unknown
  int sondeCount = 0;                 // how many sondes the receiver listed
};

// Receiver identity / system figures (whatever the receiver reports)
struct RxInfo {
  char name[40] = "";       // callsign / gateway name reported by the receiver
  char version[40] = "";
  char hardware[56] = "";
  char antenna[48] = "";
  char freqs[80] = "";      // frequencies in use, "403.500 405.100"
  double lat = NAN, lon = NAN;
  long uptimeS = -1;
  float cpu = NAN, mem = NAN;   // percent
  long frames = -1;
  int active = -1;
};

// ---- pure parsers (host-testable) ----
// OpenWXSDR / OpenWXTTGO "/api/sondes": up to max sondes, newest first. Returns count written.
int parseFleetSondesAll(JsonDocument& doc, SondeData* out, int max, time_t nowUtc, int* total = nullptr);
bool parseFleetSondes(JsonDocument& doc, SondeData& out, time_t nowUtc);  // newest one only
bool parseDeckStatus(JsonDocument& doc, SondeData& out);                  // OpenWXDeck "/api/status"
void parseSdrGateway(JsonDocument& doc, RxInfo& info);       // OpenWXSDR /api/gateway
void parseFleetStatus(JsonDocument& doc, RxInfo& info);      // OpenWXSDR / OpenWXTTGO /api/status
void parseTtgoLive(JsonDocument& doc, RxInfo& info);         // OpenWXTTGO /live.json
void parseDeckConfig(JsonDocument& doc, RxInfo& info);       // OpenWXDeck /api/config
void parseStationBlock(JsonDocument& doc, RxInfo& info);     // "station" block of OpenWXSDR /api/status + /api/config
void parseDeckStatusInfo(JsonDocument& doc, RxInfo& info);   // OpenWXDeck /api/status
// Any of the three /api/health shapes -> compact JSON [["rtlsdr","decoding"],["mqtt","connected"],...]
std::string normalizeHealth(JsonDocument& doc);
time_t parseIsoUtc(const char* s);  // "2026-09-25T20:11:03.123Z" -> Unix seconds, 0 if unparsable

// /lastheard.txt (SPIFFS) - one sonde per line, ';' separated, like OpenWXTTGO's /lastsondes.txt:
//   serial;type;freq;launchsite;lat;lon;alt;vv;temp;hum;pres;batt;rssi;heard_utc;rx
// Unknown values are empty. heard_utc = Unix time of the newest frame.
std::string lastheardLine(const SondeData& d, time_t heardUtc, const char* rx);
bool parseLastheardLine(const char* line, SondeData& d, time_t& heardUtc, std::string& rx);
double toMHz(double f);             // Hz / kHz / MHz -> MHz

#ifdef ARDUINO
#include <Arduino.h>
#include "config.h"

// What the display's radiosonde page needs
struct SondeSummary {
  bool enabled = false;       // page enabled and at least one receiver configured
  bool valid = false;         // a sonde is known
  SondeData d;                // newest sonde over all receivers
  long ageS = -1;             // age now
  char rx[40] = "";           // receiver that heard it last
  int rxOnline = 0, rxTotal = 0;
  int active = 0, total = 0;  // sondes younger than max_age / all in store
  char error[64] = "";        // first receiver error while none is online
  bool anyUpdate = false;     // at least one successful poll
};

void sondeApiBegin();              // start the polling task (once, after WiFi is up)
void sondeApiSetVisible(bool v);   // display page shown -> poll at the configured interval
void sondeApiWebActive();          // web monitor open -> same (for 30 s)
void sondeApiRequestNow();         // poll all receivers as soon as possible
void sondeApiConfigChanged();      // cfg changed (main loop context)
SondeSummary sondeApiSummary();    // thread-safe
unsigned long sondeApiLastOkMs();  // millis() of the newest successful receiver poll (0 = none)
void sondeApiBuildJson(JsonDocument& doc);  // /api/radiosonde document (thread-safe)
// One sonde as shown on the display
struct SondeView {
  SondeData d;
  long ageS = -1;
  char rx[40] = "";
};
// Active sondes (age <= max_age_s), sorted by serial for a stable rotation order. Returns count.
int sondeApiActive(SondeView* out, int max);
// All stored sondes (24 h), newest reception first. Returns count.
int sondeApiRecent(SondeView* out, int max);
// Write /lastheard.txt now if something changed (call before a reboot).
void sondeApiFlush();
// One synchronous request (web panel "Test"). Returns "" = OK; fills count/newest serial.
String sondeApiTest(const RxConfig& rc, SondeData& newest, int& count, RxInfo& info);
#endif
