#pragma once
// ---------------------------------------------------------------
//  buttons.h - debounced push button with short / long / very long press events
//  T-Display S3: BOOT = GPIO0, KEY = GPIO14 (both active LOW)
// ---------------------------------------------------------------
#include <Arduino.h>

class Button {
 public:
  enum Event { NONE, SHORT_PRESS, LONG_PRESS, VERY_LONG_PRESS };

  // veryLongPressMs = 0: LONG_PRESS fires while held (as soon as longPressMs is reached).
  // veryLongPressMs > 0: LONG_PRESS fires on release (held longPressMs .. veryLongPressMs),
  //                      VERY_LONG_PRESS fires while held once veryLongPressMs is reached.
  Button(uint8_t pin, uint32_t longPressMs = 1000, uint32_t veryLongPressMs = 0, uint32_t debounceMs = 30)
      : pin_(pin), longMs_(longPressMs), veryLongMs_(veryLongPressMs), debounceMs_(debounceMs) {}

  void begin() {
    pinMode(pin_, INPUT_PULLUP);
    raw_ = stable_ = isDown();
    lastChange_ = millis();
    ignoreUntilRelease_ = stable_;  // button held during boot: ignore until released
  }

  bool isDown() const { return digitalRead(pin_) == LOW; }

  // How long the current press has lasted (0 = not pressed / already handled).
  uint32_t heldMs() const {
    return (stable_ && !ignoreUntilRelease_ && !fired_) ? millis() - pressStart_ : 0;
  }

  // Call often (every loop).
  Event update() {
    bool now = isDown();
    uint32_t t = millis();
    if (now != raw_) {
      raw_ = now;
      lastChange_ = t;
    }
    if (t - lastChange_ < debounceMs_) return NONE;

    if (raw_ != stable_) {
      stable_ = raw_;
      if (stable_) {  // pressed
        pressStart_ = t;
        fired_ = false;
      } else {  // released
        if (ignoreUntilRelease_) {
          ignoreUntilRelease_ = false;
          return NONE;
        }
        if (fired_) return NONE;
        fired_ = true;
        if (veryLongMs_ && t - pressStart_ >= longMs_) return LONG_PRESS;
        return SHORT_PRESS;
      }
    } else if (stable_ && !fired_ && !ignoreUntilRelease_) {
      uint32_t held = t - pressStart_;
      if (!veryLongMs_ && held >= longMs_) {
        fired_ = true;
        return LONG_PRESS;
      }
      if (veryLongMs_ && held >= veryLongMs_) {
        fired_ = true;
        return VERY_LONG_PRESS;
      }
    }
    return NONE;
  }

 private:
  uint8_t pin_;
  uint32_t longMs_, veryLongMs_, debounceMs_;
  bool raw_ = false, stable_ = false, fired_ = false, ignoreUntilRelease_ = false;
  uint32_t lastChange_ = 0, pressStart_ = 0;
};
