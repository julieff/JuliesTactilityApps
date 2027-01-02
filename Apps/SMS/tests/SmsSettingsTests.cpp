// SPDX-License-Identifier: GPL-3.0-or-later
#include "SmsSettings.h"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>

int main() {
    namespace fs = std::filesystem;
    namespace settings = a7682e_settings;
    const auto root = fs::temp_directory_path() /
                      ("sms-settings-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    assert(fs::create_directory(root));
    const std::string first = (root / "settings-0").string();
    const std::string second = (root / "settings-1").string();
    settings::Settings value;
    assert(settings::load(first.c_str(), second.c_str(), value) == settings::LoadResult::Missing);
    assert(value.notification == 0 && value.pollSeconds == 10 && value.retention == 200 && value.retry);
    value = { 1, 120, 100, false, 1 };
    assert(settings::save(first.c_str(), second.c_str(), value));
    settings::Settings loaded;
    assert(settings::load(first.c_str(), second.c_str(), loaded) == settings::LoadResult::Ready);
    assert(settings::same(value, loaded) && loaded.generation == 1);
    value = { 2, 30, 50, true, 2 };
    assert(settings::save(first.c_str(), second.c_str(), value));
    assert(settings::load(first.c_str(), second.c_str(), loaded) == settings::LoadResult::Ready);
    assert(settings::same(value, loaded) && loaded.generation == 2);
    value.pollSeconds = 11;
    assert(!settings::save(first.c_str(), second.c_str(), value));
    value.pollSeconds = 30;
    FILE* interrupted = std::fopen((second + ".tmp").c_str(), "wb");
    assert(interrupted != nullptr);
    assert(std::fputs("partial", interrupted) >= 0);
    assert(std::fclose(interrupted) == 0);
    assert(settings::load(first.c_str(), second.c_str(), loaded) == settings::LoadResult::Ready);
    assert(settings::same(value, loaded));
    FILE* corrupt = std::fopen(first.c_str(), "wb");
    assert(corrupt != nullptr);
    assert(std::fputs("SMSSET1 2 0 999 200 1 0\n", corrupt) >= 0);
    assert(std::fclose(corrupt) == 0);
    assert(settings::load(first.c_str(), second.c_str(), loaded) == settings::LoadResult::Error);
    assert(!settings::save((root / "missing" / "settings-0").string().c_str(),
                           (root / "missing" / "settings-1").string().c_str(), value));
    assert(fs::remove(first));
    assert(fs::remove(second));
    assert(fs::remove(second + ".tmp"));
    assert(fs::remove(root));
}
