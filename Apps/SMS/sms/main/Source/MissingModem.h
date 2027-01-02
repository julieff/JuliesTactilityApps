// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <AppLocalisation.h>

#include <cstddef>
#include <cstdio>

/** Why there is no modem device. moduleError is that of the driver module, 0 when it didn't fail. */
inline void describeMissingModem(char* out, size_t size, bool safeMode, int moduleError) {
    if (safeMode) {
        snprintf(out, size, "%s", tr("Safe mode is on, so the modem driver is not loaded. Restart the device."));
    } else if (moduleError != 0) {
        snprintf(out, size, tr("The modem driver could not be loaded (error %d)."), moduleError);
    } else {
        snprintf(out, size, "%s", tr("No A7682E modem found. Requires a T-Deck Max with modem."));
    }
}
