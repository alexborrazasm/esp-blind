#pragma once

// WiFi + MQTT + settings web page, Tasmota-style: the device tries to join
// the home WiFi, and only falls back to its own access point ("esp-blind")
// when it can't connect. The AP closes again the moment it reconnects. The
// settings page is served the same way on whichever IP(s) are currently up.
//
// Everything is controlled over MQTT or the web page, there is no serial
// command interface. Each configured channel (n = 0 .. MAX_CHANNELS-1, see
// blind.h) gets 3 Home Assistant "button" entities (Open/Close/Stop) via
// MQTT auto-discovery. MQTT topics (base defaults to casa/persiana,
// configurable on the settings page):
//   cmnd/<base>/ShutterOpen<n>    payload empty, or seconds for a timed move
//   cmnd/<base>/ShutterClose<n>   payload empty, or seconds for a timed move
//   cmnd/<base>/ShutterStop<n>    payload always ignored
//   stat/<base>/RESULT            JSON ack of what was actually done
//   tele/<base>/LWT               Online | Offline
//   tele/<base>/STATE             JSON telemetry (IP address)

void initNetwork();     // call once from setup(), after initBlinds()/initRadio()
void networkLoop();     // call every loop()
