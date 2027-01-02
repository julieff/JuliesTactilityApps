// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "PowerSettings.h"

namespace a7682e_delete {

inline bool validNumber(const char* number) {
    size_t length = 0;
    for (; number[length] != '\0'; ++length) {
        const char c = number[length];
        if (length >= A7682E_PHONE_NUMBER_MAX ||
            !((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
              (c >= 'a' && c <= 'z') || c == '+')) return false;
    }
    return length != 0;
}

inline a7682e_power::LoadResult load(const char* path, char* number, size_t capacity) {
    FILE* file = std::fopen(path, "rb");
    if (file == nullptr) return errno == ENOENT ? a7682e_power::LoadResult::Missing : a7682e_power::LoadResult::Error;
    char buffer[128] {};
    const size_t count = std::fread(buffer, 1, sizeof(buffer) - 1, file);
    const bool readOk = !std::ferror(file) && std::feof(file);
    const bool closeOk = std::fclose(file) == 0;
    constexpr char prefix[] = "SMSDELETE1 ";
    const char* cursor = buffer + sizeof(prefix) - 1;
    const char* end = std::strchr(cursor, ' ');
    if (!readOk || !closeOk || std::strncmp(buffer, prefix, sizeof(prefix) - 1) != 0 ||
        end == nullptr || static_cast<size_t>(end - cursor) == 0 ||
        static_cast<size_t>(end - cursor) >= capacity) return a7682e_power::LoadResult::Error;
    std::memcpy(number, cursor, static_cast<size_t>(end - cursor));
    number[end - cursor] = '\0';
    cursor = end + 1;
    unsigned long long hash = 0;
    if (!validNumber(number) || !a7682e_power::readNumber(cursor, UINT_MAX, hash) ||
        *cursor++ != '\n' || static_cast<size_t>(cursor - buffer) != count ||
        hash != a7682e_history::fingerprintOf(number)) return a7682e_power::LoadResult::Error;
    return a7682e_power::LoadResult::Ready;
}

inline bool save(const char* path, const char* number) {
    if (!validNumber(number)) return false;
    char temporary[a7682e_history::PATH_MAX_LENGTH + 40];
    const int length = std::snprintf(temporary, sizeof(temporary), "%s.tmp", path);
    if (length <= 0 || static_cast<size_t>(length) >= sizeof(temporary)) return false;
    FILE* file = std::fopen(temporary, "wb");
    if (file == nullptr) return false;
    const bool written = std::fprintf(file, "SMSDELETE1 %s %u\n", number,
                                      static_cast<unsigned>(a7682e_history::fingerprintOf(number))) > 0;
    const bool synced = written && a7682e_history::syncFile(file);
    const bool closed = std::fclose(file) == 0;
    if (!synced || !closed || std::rename(temporary, path) != 0) {
        std::remove(temporary);
        return false;
    }
    return true;
}

inline bool clear(const char* path) {
    return std::remove(path) == 0 || errno == ENOENT;
}

} // namespace a7682e_delete
