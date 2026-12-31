#include "display.h"
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

// Lolin32 OLED onboard SSD1306: I2C on GPIO5(SDA)/GPIO4(SCL), no separate
// reset pin (rst_pin = -1: it resets over I2C, nothing to wire or free up).
#define OLED_SDA   5
#define OLED_SCL   4
#define OLED_ADDR  0x3C
#define SCREEN_WIDTH  128
#define SCREEN_HEIGHT 64   // the 0.91" variant of this board is 128x32 instead

static Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);
static bool displayReady = false;

void initDisplay() {
  Wire.begin(OLED_SDA, OLED_SCL);
  if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR)) {
    Serial.println(F("WARNING: SSD1306 OLED not found (check wiring/address)."));
    return;
  }
  displayReady = true;
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.println(F("Booting..."));
  display.display();
}

// OLEDs burn in when the same pixels stay lit for too long. The status text
// only fills part of the panel, so every few minutes we nudge where it's
// drawn within the unused margin - slow and small enough that nobody notices
// it moving, but enough that no single pixel stays lit for hours on end.
static void burnInOffset(uint8_t &dx, uint8_t &dy) {
  static const uint8_t positions[][2] = {
    {0, 0}, {12, 0}, {24, 6}, {24, 14}, {12, 20}, {0, 14}, {0, 6},
  };
  const int numPositions = sizeof(positions) / sizeof(positions[0]);
  const unsigned long stepMs = 5UL * 60UL * 1000UL;   // 5 min per position
  int idx = (millis() / stepMs) % numPositions;
  dx = positions[idx][0];
  dy = positions[idx][1];
}

void updateDisplay(const char *hostname, bool apActive, const char *apSsid, const char *apPass,
                    bool wifiConnected, const String &wifiIp, bool mqttConnected) {
  if (!displayReady) return;
  static unsigned long lastUpdate = 0;
  if (millis() - lastUpdate < 1000) return;   // the status barely changes faster than this
  lastUpdate = millis();

  uint8_t dx, dy;
  burnInOffset(dx, dy);

  display.clearDisplay();
  display.setCursor(dx, dy);
  display.println(hostname);
  display.println();
  if (apActive) {
    // No WiFi yet: just the AP to join, not status lines that don't apply.
    display.print(F("AP: ")); display.println(apSsid);
    display.print(F("Pwd: ")); display.println(apPass);
  } else {
    display.print(F("WiFi: "));
    display.println(wifiConnected ? wifiIp : String("not connected"));
    display.print(F("MQTT: "));
    display.println(mqttConnected ? F("connected") : F("offline"));
  }
  display.display();
}
