#include "blind.h"
#include "radio.h"
#include <Preferences.h>

static Preferences prefs;

void initBlinds() {
  prefs.begin("blinds", false);
}

static String labelKey(int n)  { return "l" + String(n); }
static String serialKey(int n) { return "s" + String(n); }
static String deviceKeyKey(int n) { return "k" + String(n); }
static String groupKey(int n)  { return "g" + String(n); }
static String counterKey(int group) { return "cnt" + String(group); }

bool hasIdentity(int n) { return prefs.isKey(serialKey(n).c_str()); }

void setIdentity(int n, const String &label, uint32_t serialNumber, uint64_t key, int group) {
  prefs.putString(labelKey(n).c_str(), label);
  prefs.putUInt(serialKey(n).c_str(), serialNumber);
  prefs.putULong64(deviceKeyKey(n).c_str(), key);
  prefs.putUChar(groupKey(n).c_str(), (uint8_t)group);
}
String getLabel(int n) { return prefs.getString(labelKey(n).c_str(), "Channel " + String(n)); }
uint32_t getSerial(int n) { return prefs.getUInt(serialKey(n).c_str(), 0); }
uint64_t getKey(int n) { return prefs.getULong64(deviceKeyKey(n).c_str(), 0); }
int getGroup(int n) { return prefs.getUChar(groupKey(n).c_str(), 0); }

uint16_t readCounter(int group) { return prefs.getUShort(counterKey(group).c_str(), 0); }
void saveCounter(int group, uint16_t v) { prefs.putUShort(counterKey(group).c_str(), v); }

int firstChannelInGroup(int group) {
  for (int n = 0; n < MAX_CHANNELS; n++)
    if (hasIdentity(n) && getGroup(n) == group) return n;
  return -1;
}

static uint8_t buttonCode(const String &action) {
  if (action == "open")  return 0x2;
  if (action == "close") return 0x1;
  if (action == "pause") return 0x4;
  return 0xFF;
}

void listBlinds() {
  for (int n = 0; n < MAX_CHANNELS; n++) {
    if (!hasIdentity(n)) continue;
    int group = getGroup(n);
    Serial.printf("  [%d] %s: serial 0x%07lX  group %d  counter 0x%04X\n", n, getLabel(n).c_str(),
                  (unsigned long)getSerial(n), group, readCounter(group));
  }
  Serial.println(F("  mode: normal (+1 per press, like the real remote; one counter per group)"));
}

void triggerAction(int n, const String &action, bool dryRun, int repeats) {
  if (n < 0 || n >= MAX_CHANNELS) { Serial.println(F("invalid channel")); return; }
  if (!hasIdentity(n)) { Serial.println(F("ERROR: no serial/key configured for this channel yet.")); return; }
  uint8_t button = buttonCode(action);
  if (button == 0xFF) { Serial.println(F("unknown action (open|close|pause)")); return; }

  uint32_t serialNumber = getSerial(n);
  uint64_t key = getKey(n);
  int group = getGroup(n);
  uint16_t last = readCounter(group);
  uint16_t next = (uint16_t)(last + 1);   // same as a real remote: one press = one counter step

  Serial.printf("[%d] %s serial 0x%07lX  %s (0x%X)  counter: 0x%04X (group %d, last=0x%04X, repeats=%d)\n",
                n, getLabel(n).c_str(), (unsigned long)serialNumber, action.c_str(), button, next, group, last, repeats);

  if (dryRun) { Serial.println(F("DRY RUN (nothing transmitted).")); return; }

  if (!isRadioReady()) { Serial.println(F("ERROR: the CC1101 is not responding (check wiring/power).")); return; }

  transmitFrames(serialNumber, key, button, &next, 1, repeats);

  saveCounter(group, next);
  Serial.printf("OK. Group %d counter saved: 0x%04X\n", group, next);
}

void forceResync(int n, const String &action, int range) {
  if (n < 0 || n >= MAX_CHANNELS) { Serial.println(F("invalid channel")); return; }
  if (!hasIdentity(n)) { Serial.println(F("ERROR: no serial/key configured for this channel yet.")); return; }
  uint8_t button = buttonCode(action);
  if (button == 0xFF || button == 0x4) { Serial.println(F("resync needs action open|close")); return; }
  if (range < 10) range = 10;
  if (range > 1000) range = 1000;

  uint32_t serialNumber = getSerial(n);
  uint64_t key = getKey(n);
  int group = getGroup(n);
  uint16_t last = readCounter(group);
  uint16_t start = (uint16_t)(last - range);
  int total = range * 2 + 1;

  Serial.printf("[%d] FORCE RESYNC: sweeping %d counters 0x%04X..0x%04X (group %d, last=0x%04X, %s)\n",
                n, total, start, (uint16_t)(start + total - 1), group, last, action.c_str());

  if (!isRadioReady()) { Serial.println(F("ERROR: the CC1101 is not responding (check wiring/power).")); return; }

  uint16_t *counters = new uint16_t[total];
  for (int i = 0; i < total; i++) counters[i] = (uint16_t)(start + i);

  transmitFrames(serialNumber, key, button, counters, total, 1);

  uint16_t newLast = counters[total - 1];
  delete[] counters;

  saveCounter(group, newLast);
  Serial.printf("OK. Resync swept. Group %d counter saved: 0x%04X\n", group, newLast);
}
