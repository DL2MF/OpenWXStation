#pragma once
// ---------------------------------------------------------------
//  config.h - runtime configuration loaded from SPIFFS /config.yaml
// ---------------------------------------------------------------
#include <string>
#include <vector>
#include <utility>

// Minimal YAML subset reader:
//   section:                 -> starts a section (no value)
//     key: value             -> stored as "section.key"
//   key: value               -> top level, stored as "key"
//   # comments, "quoted" / 'quoted' strings, [1, 2, 3] flow lists
class SimpleYaml {
 public:
  bool parse(const std::string& text);   // returns false if nothing was parsed
  bool has(const std::string& key) const;
  std::string getString(const std::string& key, const std::string& def) const;
  long getInt(const std::string& key, long def) const;
  float getFloat(const std::string& key, float def) const;
  bool getBool(const std::string& key, bool def) const;
  std::vector<int> getIntList(const std::string& key) const;
  void set(const std::string& key, const std::string& value);  // add / replace a key
  const std::vector<std::pair<std::string, std::string>>& entries() const { return kv_; }

 private:
  const std::string* find(const std::string& key) const;
  std::vector<std::pair<std::string, std::string>> kv_;
};

static const int MAX_BRIGHTNESS_LEVELS = 8;
static const int MAX_RX = 10;

// One radiosonde receiver in config.yaml section rx1: .. rx10:
struct RxConfig {
  bool enabled = true;
  std::string source = "openwxsdr";  // openwxsdr | openwxttgo | openwxdeck
  std::string host;                  // IP or hostname; empty = slot unused
  int port = 0;                      // 0 = default (SDR 5000, TTGO/Deck 80)
  std::string name;                  // empty = read the station name from the receiver
  std::string user, password;        // optional HTTP basic auth
  bool used() const { return !host.empty(); }
  int effectivePort() const { return port > 0 ? port : (source == "openwxsdr" ? 5000 : 80); }
};

struct AppConfig {
  // location
  std::string locationName = "Berlin";
  float latitude = 52.5200f;
  float longitude = 13.4050f;
  // weather
  std::string apiUrl = "http://api.open-meteo.com/v1/forecast";
  bool imperial = false;
  bool pressureMsl = true;
  unsigned long updateIntervalS = 300;
  unsigned long retryIntervalS = 30;
  int historyHours = 24;
  // time
  std::string timezone = "CET-1CEST,M3.5.0,M10.5.0/3";
  std::string ntpServer = "pool.ntp.org";
  // display
  int rotation = 1;
  int brightness = 130;
  int brightnessLevels[MAX_BRIGHTNESS_LEVELS] = {20, 60, 130, 200, 255};
  int brightnessLevelCount = 5;
  int nightBrightness = 15;
  int nightFrom = 22;
  int nightTo = 6;
  int fps = 30;
  bool wxScreen[5] = {true, true, true, true, true};  // [2..4]: extra weather screens (1 is always on)
  bool infoScreen = true;  // system info page
  bool bootScreen = true;  // boot / logo screen as last page of the manual page cycle
  int toggleS = 5;         // radiosonde page: seconds per sonde before the next one slides in
  // wifi
  std::string hostname = "openwx-station";
  std::string apName = "OpenWXS3";
  std::string apPassword = "password";
  unsigned long portalTimeoutS = 180;
  // radiosonde receivers (OpenWXSDR / OpenWXTTGO / OpenWXDeck API)
  bool sondeEnabled = false;
  unsigned long sondeIntervalS = 10;
  unsigned long sondeMaxAgeS = 600;       // older sondes move to "recently received"
  RxConfig rx[MAX_RX];
  int rxConfigured() const {
    int n = 0;
    for (auto& r : rx) n += r.used() ? 1 : 0;
    return n;
  }
  // web configuration page
  bool webEnabled = true;
  std::string webUser = "admin";
  std::string webPassword = "";  // empty = no login required

  // Apply values from a parsed YAML document (range-checked).
  void applyYaml(const SimpleYaml& y);
  // Serialize the complete configuration as commented YAML.
  // allSlots = also write empty receiver slots (used as the key list for the web form).
  std::string toYaml(bool allSlots = false) const;
};

extern AppConfig cfg;

// Load /config.yaml from SPIFFS into cfg. Returns a short status text for the display/log.
// Keeps built-in defaults if SPIFFS or the file is missing.
bool loadConfig(std::string& status);

// Write cfg to SPIFFS /config.yaml (formats SPIFFS on first use if needed).
bool saveConfig();
// Write raw YAML text after validating it; applies it to cfg on success.
bool saveRawConfig(const std::string& text, std::string& error);
// Read the stored /config.yaml text (empty if missing).
std::string readRawConfig();
