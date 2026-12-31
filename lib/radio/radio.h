#pragma once
#include <Arduino.h>

// CC1101 <-> Lolin32 OLED wiring, and low-level KeeLoq/HCS200 async-OOK frame
// transmission (bit-banged on GDO0 while the CC1101 just modulates). See the
// README for the full protocol writeup this implements.

void initRadio();
bool isRadioReady();

// Transmits one full button press per counter in `counters`, each made of
// `repeats` frames (first with REPEAT=0, the rest with REPEAT=1, same
// counter), then returns to RX idle.
void transmitFrames(uint32_t serialNumber, uint64_t key, uint8_t button,
                     const uint16_t *counters, int counterCount, int repeats);
