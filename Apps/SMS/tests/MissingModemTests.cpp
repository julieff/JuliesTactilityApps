// SPDX-License-Identifier: GPL-3.0-or-later
#include "../sms/main/Source/MissingModem.h"

#include <cassert>
#include <cstring>

int main() {
    char text[160];

    describeMissingModem(text, sizeof(text), false, 0);
    assert(strcmp(text, "No A7682E modem found. Requires a T-Deck Max with modem.") == 0);

    describeMissingModem(text, sizeof(text), false, 7);
    assert(strcmp(text, "The modem driver could not be loaded (error 7).") == 0);

    describeMissingModem(text, sizeof(text), true, 0);
    assert(strcmp(text, "Safe mode is on, so the modem driver is not loaded. Restart the device.") == 0);
}
