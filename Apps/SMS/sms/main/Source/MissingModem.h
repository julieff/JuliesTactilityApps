#pragma once

#include <cstddef>
#include <cstdio>

/** Why there is no modem device. moduleError is that of the driver module, 0 when it didn't fail. */
inline void describeMissingModem(char* out, size_t size, bool safeMode, int moduleError) {
    if (safeMode) {
        snprintf(out, size, "Safe mode is on, so the modem driver is not loaded. Restart the device.");
    } else if (moduleError != 0) {
        snprintf(out, size, "The modem driver could not be loaded (error %d).", moduleError);
    } else {
        snprintf(out, size, "No A7682E modem found. Requires a T-Deck Max with modem.");
    }
}
