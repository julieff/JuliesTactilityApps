// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for the SDK header.
#pragma once

#include <stdint.h>
#include <stdlib.h>
#include <sys/random.h>

inline void crypt_generate_iv(uint8_t iv[16]) {
    if (getrandom(iv, 16, 0) != 16) abort();
}
