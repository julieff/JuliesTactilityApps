// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "PowerSettings.h"

namespace a7682e_settings {

using a7682e_power::LoadResult;

struct Settings {
    unsigned notification = 0;
    unsigned pollSeconds = 10;
    unsigned retention = 200;
    bool retry = true;
    unsigned long long generation = 0;
};

inline bool valid(const Settings& settings) {
    return settings.notification <= 2 &&
           (settings.pollSeconds == 10 || settings.pollSeconds == 30 ||
            settings.pollSeconds == 60 || settings.pollSeconds == 120) &&
           (settings.retention == 50 || settings.retention == 100 || settings.retention == 200);
}

inline unsigned checksum(const Settings& settings) {
    return static_cast<unsigned>(settings.generation) ^
           static_cast<unsigned>(settings.generation >> 32) ^
           (settings.notification << 1) ^ (settings.pollSeconds << 4) ^
           (settings.retention << 12) ^ (static_cast<unsigned>(settings.retry) << 28) ^ 0x7f3b26d1U;
}

inline bool same(const Settings& a, const Settings& b) {
    return a.notification == b.notification && a.pollSeconds == b.pollSeconds &&
           a.retention == b.retention && a.retry == b.retry;
}

inline LoadResult readSlot(const char* path, Settings& out) {
    FILE* file = std::fopen(path, "rb");
    if (file == nullptr) return errno == ENOENT ? LoadResult::Missing : LoadResult::Error;
    char buffer[128] {};
    const size_t count = std::fread(buffer, 1, sizeof(buffer) - 1, file);
    const bool readOk = !std::ferror(file) && std::feof(file);
    const bool closeOk = std::fclose(file) == 0;
    constexpr char prefix[] = "SMSSET1 ";
    const char* cursor = buffer + sizeof(prefix) - 1;
    unsigned long long generation, notification, poll, retention, retry, hash;
    if (!readOk || !closeOk || count == 0 ||
        std::strncmp(buffer, prefix, sizeof(prefix) - 1) != 0 ||
        !a7682e_power::readNumber(cursor, ULLONG_MAX, generation) || *cursor++ != ' ' ||
        !a7682e_power::readNumber(cursor, 2, notification) || *cursor++ != ' ' ||
        !a7682e_power::readNumber(cursor, 120, poll) || *cursor++ != ' ' ||
        !a7682e_power::readNumber(cursor, 200, retention) || *cursor++ != ' ' ||
        !a7682e_power::readNumber(cursor, 1, retry) || *cursor++ != ' ' ||
        !a7682e_power::readNumber(cursor, UINT_MAX, hash) || *cursor++ != '\n' ||
        static_cast<size_t>(cursor - buffer) != count) return LoadResult::Error;
    Settings result { static_cast<unsigned>(notification), static_cast<unsigned>(poll),
                      static_cast<unsigned>(retention), retry != 0, generation };
    if (!valid(result) || hash != checksum(result)) return LoadResult::Error;
    out = result;
    return LoadResult::Ready;
}

inline LoadResult load(const char* first, const char* second, Settings& out) {
    Settings a, b;
    const LoadResult ar = readSlot(first, a);
    const LoadResult br = readSlot(second, b);
    if (ar == LoadResult::Error || br == LoadResult::Error) return LoadResult::Error;
    if (ar == LoadResult::Ready && br == LoadResult::Ready &&
        a.generation == b.generation && !same(a, b)) return LoadResult::Error;
    if (ar == LoadResult::Missing && br == LoadResult::Missing) return LoadResult::Missing;
    out = ar == LoadResult::Ready && (br != LoadResult::Ready || a.generation >= b.generation) ? a : b;
    return LoadResult::Ready;
}

inline bool save(const char* first, const char* second, const Settings& settings) {
    if (!valid(settings)) return false;
    const char* path = settings.generation % 2 == 0 ? first : second;
    char temporary[a7682e_history::PATH_MAX_LENGTH + 40];
    const int length = std::snprintf(temporary, sizeof(temporary), "%s.tmp", path);
    if (length <= 0 || static_cast<size_t>(length) >= sizeof(temporary)) return false;
    FILE* file = std::fopen(temporary, "wb");
    if (file == nullptr) return false;
    const bool written = std::fprintf(file, "SMSSET1 %llu %u %u %u %u %u\n", settings.generation,
                                      settings.notification, settings.pollSeconds, settings.retention,
                                      static_cast<unsigned>(settings.retry), checksum(settings)) > 0;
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

} // namespace a7682e_settings
