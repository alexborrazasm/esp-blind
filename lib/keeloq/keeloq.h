// C port of the KeeLoq block cipher.
// Original: Marcos Del Sol Vives <marcos@orca.pet>, SPDX-License-Identifier: WTFPL.
// Only encrypt() is needed here: each channel's serial and device key are
// derived offline once (see the README, "Getting your own remote's
// secrets") and typed into the settings page, never hardcoded here.
#pragma once
#include <stdint.h>

static const uint32_t KEELOQ_LUT = 0x3A5C742EUL;

inline uint32_t keeloq_encrypt(uint32_t block, uint64_t key) {
  for (int i = 0; i < 528; i++) {
    uint32_t lutkey = ((block >> 1) & 1) | ((block >> 8) & 2) | ((block >> 18) & 4) |
                       ((block >> 23) & 8) | ((block >> 27) & 16);
    uint32_t msb = ((block >> 16) & 1) ^ (block & 1) ^ ((KEELOQ_LUT >> lutkey) & 1) ^
                   (uint32_t)(key & 1);
    block = (msb << 31) | (block >> 1);
    key = ((key & 1ULL) << 63) | (key >> 1);
  }
  return block;
}
