#pragma once
// ---------------------------------------------------------------
//  webconfig.h - configuration web page (http://<ip>/ , http://<hostname>.local/)
// ---------------------------------------------------------------
#include <Arduino.h>

void startWebServer();   // call after WiFi is connected
void stopWebServer();    // call before WiFiManager opens its own portal on port 80
void handleWebServer();  // call every loop()

// ---- implemented in the main sketch ----
String webStatusJson();      // live status for the page
void onConfigApplied();      // cfg changed -> apply what can be applied live
void requestWeatherRefresh();
void requestReboot();
void requestNextPage();                // same as a short press on BOOT
uint8_t* screenImage(size_t& len);     // RLE screen image (ps_malloc, caller frees) or nullptr
