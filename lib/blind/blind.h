#pragma once
#include <Arduino.h>

// Up to MAX_CHANNELS independent KeeLoq transmit channels, each one button
// of a real remote: a label, a serial number, a device key and a "group".
// Channels in the same group share one rolling-code counter - that's what a
// single physical remote does internally (confirmed by sniffing one: its
// "all blinds" button and its per-blind buttons all draw from, and advance,
// the exact same counter). Two different physical remotes get two different
// group numbers, so they never interfere with each other's counter.
//
// Everything here - labels, serials, keys, groups - is configured on the
// settings page and kept only in NVS, never hardcoded in source, since
// serial+key are enough to operate somebody's real blinds.

static const int MAX_CHANNELS = 8;
static const int MAX_GROUPS = 4;

void initBlinds();     // call once from setup(): opens the NVS namespace
void listBlinds();     // logs every configured channel + its group's counter (debug only)

bool hasIdentity(int n);                                              // false until set on the settings page
void setIdentity(int n, const String &label, uint32_t serialNumber, uint64_t key, int group);
String getLabel(int n);
uint32_t getSerial(int n);
uint64_t getKey(int n);
int getGroup(int n);

// n = channel index (0 .. MAX_CHANNELS-1). action = "open" | "close" | "pause".
// dryRun = true: compute and log, but don't actually transmit.
// Counter advances by exactly +1 per call, same as a real remote press.
void triggerAction(int n, const String &action, bool dryRun = false, int repeats = 4);

// For when a group's counter has fallen behind the receivers' actual state -
// typically because someone used that group's real remote while this was
// off or out of range. Sweeps `range` counters on each side of the group's
// last saved one (so 2*range+1 single-shot frames total, transmitted as
// channel n, action = "open" | "close") and saves the top of the range as
// the new baseline for that group. Slow on purpose: it's the firmware
// equivalent of holding the real remote down for a long time to force a
// resync.
void forceResync(int n, const String &action, int range = 300);

uint16_t readCounter(int group);
void saveCounter(int group, uint16_t v);

// First configured channel belonging to `group`, or -1 if none - used to
// pick which identity transmits that group's Resync sweep.
int firstChannelInGroup(int group);
