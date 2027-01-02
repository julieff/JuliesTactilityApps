// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstring>

namespace a7682e_diagnostics {

inline bool simNotReady(const char* response) {
    if (response == nullptr) return false;
    constexpr const char* values[] = {
        "SIM PIN", "SIM PUK", "SIM PIN2", "SIM PUK2", "PH-SIM PIN", "PH-FSIM PIN",
        "PH-FSIM PUK", "PH-NET PIN", "PH-NET PUK", "PH-NETSUB PIN", "PH-NETSUB PUK",
        "PH-SP PIN", "PH-SP PUK", "PH-CORP PIN", "PH-CORP PUK"
    };
    for (const char* line = response; *line != '\0';) {
        while (*line == '\r' || *line == '\n') ++line;
        if (std::strncmp(line, "+CPIN: ", 7) == 0) {
            const char* value = line + 7;
            for (const char* expected : values) {
                const size_t length = std::strlen(expected);
                if (std::strncmp(value, expected, length) == 0 &&
                    (value[length] == '\r' || value[length] == '\n' || value[length] == '\0')) return true;
            }
            return false;
        }
        while (*line != '\0' && *line != '\r' && *line != '\n') ++line;
    }
    return false;
}

// Read responses have <n>,<stat>; unsolicited reports have only <stat>.
inline int registration(const char* response, const char* prefix) {
    if (response == nullptr || prefix == nullptr) return -1;
    const size_t length = std::strlen(prefix);
    for (const char* line = response; *line != '\0';) {
        while (*line == '\r' || *line == '\n') ++line;
        if (std::strncmp(line, prefix, length) == 0) {
            const char* p = line + length;
            while (*p == ' ') ++p;
            if (*p < '0' || *p > '9') return -1;
            while (*p >= '0' && *p <= '9') ++p;
            if (*p++ != ',') return -1;
            while (*p == ' ') ++p;
            if (*p < '0' || *p > '9') return -1;
            int value = 0;
            while (*p >= '0' && *p <= '9') {
                value = value * 10 + (*p++ - '0');
                if (value > 10) return -1;
            }
            if (*p != ',' && *p != '\r' && *p != '\n' && *p != '\0') return -1;
            return value;
        }
        while (*line != '\0' && *line != '\r' && *line != '\n') ++line;
    }
    return -1;
}

} // namespace a7682e_diagnostics
