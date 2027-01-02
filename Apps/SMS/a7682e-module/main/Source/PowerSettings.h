// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "History.h"

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>

namespace a7682e_power {

enum class LoadResult { Ready, Missing, Error };

struct Settings {
    bool enabled = true;
    unsigned long long generation = 0;
};

inline bool readNumber(const char*& cursor, unsigned long long limit, unsigned long long& value) {
    if (*cursor < '0' || *cursor > '9') return false;
    value = 0;
    while (*cursor >= '0' && *cursor <= '9') {
        const unsigned digit = static_cast<unsigned>(*cursor++ - '0');
        if (digit > limit || value > (limit - digit) / 10) return false;
        value = value * 10 + digit;
    }
    return true;
}

inline LoadResult readSlot(const char* path, Settings& out) {
    FILE* file = std::fopen(path, "rb");
    if (file == nullptr) return errno == ENOENT ? LoadResult::Missing : LoadResult::Error;
    char buffer[96] {};
    const size_t count = std::fread(buffer, 1, sizeof(buffer) - 1, file);
    const bool readOk = !std::ferror(file) && std::feof(file);
    const bool closeOk = std::fclose(file) == 0;
    constexpr char prefix[] = "SMSPOWER1 ";
    const char* cursor = buffer + sizeof(prefix) - 1;
    unsigned long long generation = 0, enabled = 0, checksum = 0;
    if (!readOk || !closeOk || count == 0 ||
        std::strncmp(buffer, prefix, sizeof(prefix) - 1) != 0 ||
        !readNumber(cursor, ULLONG_MAX, generation) || *cursor++ != ' ' ||
        !readNumber(cursor, 1, enabled) || *cursor++ != ' ' ||
        !readNumber(cursor, UINT_MAX, checksum) || *cursor++ != '\n' ||
        static_cast<size_t>(cursor - buffer) != count ||
        checksum != (static_cast<unsigned>(generation) ^ static_cast<unsigned>(generation >> 32) ^
                     static_cast<unsigned>(enabled) ^ 0x53a217c9U)) {
        return LoadResult::Error;
    }
    out = { enabled != 0, generation };
    return LoadResult::Ready;
}

inline LoadResult load(const char* first, const char* second, Settings& out) {
    Settings a, b;
    const LoadResult ar = readSlot(first, a);
    const LoadResult br = readSlot(second, b);
    if (ar == LoadResult::Error || br == LoadResult::Error) return LoadResult::Error;
    if (ar == LoadResult::Ready && br == LoadResult::Ready &&
        a.generation == b.generation && a.enabled != b.enabled) return LoadResult::Error;
    if (ar == LoadResult::Missing && br == LoadResult::Missing) return LoadResult::Missing;
    out = ar == LoadResult::Ready && (br != LoadResult::Ready || a.generation >= b.generation) ? a : b;
    return LoadResult::Ready;
}

inline bool save(const char* first, const char* second, bool enabled, unsigned long long generation) {
    const char* path = generation % 2 == 0 ? first : second;
    char temporary[a7682e_history::PATH_MAX_LENGTH + 40];
    const int length = std::snprintf(temporary, sizeof(temporary), "%s.tmp", path);
    if (length <= 0 || static_cast<size_t>(length) >= sizeof(temporary)) return false;
    FILE* file = std::fopen(temporary, "wb");
    if (file == nullptr) return false;
    const unsigned checksum = static_cast<unsigned>(generation) ^ static_cast<unsigned>(generation >> 32) ^
                              static_cast<unsigned>(enabled) ^ 0x53a217c9U;
    const bool written = std::fprintf(file, "SMSPOWER1 %llu %u %u\n", generation,
                                      static_cast<unsigned>(enabled), checksum) > 0;
    const bool synced = written && a7682e_history::syncFile(file);
    const bool closed = std::fclose(file) == 0;
    if (!synced || !closed) {
        std::remove(temporary);
        return false;
    }
    if (std::remove(path) != 0 && errno != ENOENT) {
        std::remove(temporary);
        return false;
    }
    if (std::rename(temporary, path) != 0) {
        std::remove(temporary);
        return false;
    }
    return true;
}

} // namespace a7682e_power
