// RF bridge for Motorline roller blinds (KeeLoq/HCS200) on ESP32 + CC1101.
// See the README for the protocol writeup and how to get your own remote's
// serial/device key.
//
// Modules:
//   keeloq.h     - the KeeLoq block cipher (encrypt only; keys precomputed)
//   radio.*      - CC1101 driving + async-OOK HCS200 frame bit-banging
//   blind.*      - channels (serial/key/group table, counters, high-level action)
//   network.*    - WiFi + MQTT + settings web page (Tasmota-style: AP only as fallback)
//   display.*    - onboard OLED status screen (WiFi/MQTT/AP at a glance)
//   main.cpp     - setup()/loop(), tying it all together
//
// There is no serial command interface: every control path is MQTT or the
// settings web page (see network.h). The serial port is only used for
// boot/debug logging, at 115200 baud.
#include <Arduino.h>
#include "radio.h"
#include "blind.h"
#include "network.h"
#include "display.h"

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println(F("\n== Motorline blinds: CC1101 TX (KeeLoq/HCS200) =="));

  initBlinds();
  initRadio();
  initDisplay();

  if (isRadioReady()) Serial.println(F("CC1101 OK (VERSION=0x14)."));
  else                 Serial.println(F("WARNING: the CC1101 is not responding. Check wiring/power."));

  initNetwork();

  listBlinds();
}

void loop() {
  networkLoop();
}
