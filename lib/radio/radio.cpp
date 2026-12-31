#include "radio.h"
#include "keeloq.h"
#include <ELECHOUSE_CC1101_SRC_DRV.h>

// --- CC1101 <-> Lolin32 OLED wiring ---
#define PIN_SCK   14
#define PIN_MISO  39
#define PIN_MOSI  13
#define PIN_CS    16
#define PIN_GDO0  25

// --- Motorline / HCS200 protocol ---
#define DISC   0xD69
#define TE_US  400     // base time unit (~2500 baud)

void initRadio() {
  ELECHOUSE_cc1101.setSpiPin(PIN_SCK, PIN_MISO, PIN_MOSI, PIN_CS);
  ELECHOUSE_cc1101.setGDO0(PIN_GDO0);
  ELECHOUSE_cc1101.Init();
  ELECHOUSE_cc1101.setCCMode(0);        // 0 = async/raw mode, no packets
  ELECHOUSE_cc1101.setModulation(2);    // 2 = ASK/OOK
  ELECHOUSE_cc1101.setMHZ(433.92);
  ELECHOUSE_cc1101.setPA(12);           // max available power (PA_TABLE 0xC0 at 433 MHz)
  ELECHOUSE_cc1101.SetRx();             // idle in RX until a transmit is requested
  pinMode(PIN_GDO0, INPUT);
}

bool isRadioReady() {
  byte ver = ELECHOUSE_cc1101.SpiReadStatus(CC1101_VERSION);
  return ELECHOUSE_cc1101.getCC1101() && ver == 0x14;
}

static inline void pulse(bool level, int units) {
  digitalWrite(PIN_GDO0, level ? HIGH : LOW);
  delayMicroseconds((unsigned int)units * TE_US);
}

static inline void sendBit(bool v) {
  if (v) { pulse(true, 1); pulse(false, 2); }   // bit "1": short-long
  else   { pulse(true, 2); pulse(false, 1); }   // bit "0": long-short
}

// One 66-bit HCS200 frame, LSB first: 0-31 hop, 32-59 serial, 60-63 button,
// 64 VLOW=0, 65 REPEAT.
static void sendFrame(uint32_t serialNumber, uint64_t key, uint8_t button, uint16_t counter, bool repeatBit) {
  uint32_t hop = keeloq_encrypt(
      ((uint32_t)(button & 0xF) << 28) | ((uint32_t)(DISC & 0xFFF) << 16) | (uint32_t)(counter & 0xFFFF),
      key);

  for (int i = 0; i < 12; i++) { pulse(true, 1); pulse(false, 1); }  // preamble: 12 short pulses
  pulse(false, 10);                                                   // header gap (~4000us)

  for (int k = 0; k < 32; k++) sendBit((hop          >> k) & 1);
  for (int k = 0; k < 28; k++) sendBit((serialNumber >> k) & 1);
  for (int k = 0; k < 4;  k++) sendBit((button        >> k) & 1);
  sendBit(0);           // bit 64: VLOW = 0 (battery ok)
  sendBit(repeatBit);   // bit 65: REPEAT

  pulse(false, 40);     // final/reset gap (~16ms)
}

// One full button press: 1 REPEAT=0 frame + (repeats-1) REPEAT=1 frames, same counter.
static void sendSequence(uint32_t serialNumber, uint64_t key, uint8_t button, uint16_t counter, int repeats) {
  sendFrame(serialNumber, key, button, counter, false);
  for (int i = 1; i < repeats; i++) sendFrame(serialNumber, key, button, counter, true);
}

void transmitFrames(uint32_t serialNumber, uint64_t key, uint8_t button,
                     const uint16_t *counters, int counterCount, int repeats) {
  ELECHOUSE_cc1101.SetTx();
  pinMode(PIN_GDO0, OUTPUT);
  digitalWrite(PIN_GDO0, LOW);
  delay(2);   // let the synthesizer (PLL) settle before modulating

  // yield() between counters: harmless for the usual short bursts, but
  // required for a long forceResync() sweep so the watchdog doesn't reboot
  // the board mid-transmission.
  for (int i = 0; i < counterCount; i++) {
    sendSequence(serialNumber, key, button, counters[i], repeats);
    yield();
  }

  digitalWrite(PIN_GDO0, LOW);
  pinMode(PIN_GDO0, INPUT);
  ELECHOUSE_cc1101.SetRx();
}
