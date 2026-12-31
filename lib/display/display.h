#pragma once
#include <Arduino.h>

// Onboard SSD1306 OLED (I2C) status screen: AP/WiFi/MQTT state at a glance,
// no need to open the settings page just to check the device is alive.
// Safe to call even if no display is wired: initDisplay() just logs a
// warning and every later call becomes a no-op.

void initDisplay();

// Call every loop(); it throttles itself (no need to rate-limit externally).
void updateDisplay(const char *hostname, bool apActive, const char *apSsid, const char *apPass,
                    bool wifiConnected, const String &wifiIp, bool mqttConnected);
