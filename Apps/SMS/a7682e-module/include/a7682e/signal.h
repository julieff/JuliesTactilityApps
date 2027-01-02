// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdio.h>
#include <string.h>

enum A7682eSignal {
    A7682E_SIGNAL_UNAVAILABLE,
    A7682E_SIGNAL_LOW,
    A7682E_SIGNAL_MEDIUM,
    A7682E_SIGNAL_HIGH,
};

#ifdef __cplusplus
inline bool a7682e_sim_is_ready(const char* response) {
    if (response == nullptr) return false;
    constexpr char ready[] = "+CPIN: READY";
    const char* line = response;
    while (*line != '\0') {
        if (strncmp(line, ready, sizeof(ready) - 1) == 0) {
            const char end = line[sizeof(ready) - 1];
            if (end == '\r' || end == '\n' || end == '\0') return true;
        }
        line += strcspn(line, "\r\n");
        line += strspn(line, "\r\n");
    }
    return false;
}

inline A7682eSignal a7682e_signal_from_response(const char* response) {
    if (response == nullptr) return A7682E_SIGNAL_UNAVAILABLE;
    const char* csq = strstr(response, "+CSQ:");
    int rssi = -1;
    int ber = -1;
    int end = 0;
    if (csq == nullptr || sscanf(csq, "+CSQ: %d,%d%n", &rssi, &ber, &end) != 2 ||
        (csq[end] != '\r' && csq[end] != '\n' && csq[end] != '\0') ||
        (ber != 99 && (ber < 0 || ber > 7)) || rssi < 0 || rssi > 31) {
        return A7682E_SIGNAL_UNAVAILABLE;
    }
    if (rssi <= 10) return A7682E_SIGNAL_LOW;
    if (rssi <= 20) return A7682E_SIGNAL_MEDIUM;
    return A7682E_SIGNAL_HIGH;
}

inline A7682eSignal a7682e_signal_from_responses(const char* simResponse, const char* signalResponse) {
    return a7682e_sim_is_ready(simResponse) ? a7682e_signal_from_response(signalResponse) :
                                             A7682E_SIGNAL_UNAVAILABLE;
}
#endif
