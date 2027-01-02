// SPDX-License-Identifier: GPL-3.0-or-later
#include "PowerSettings.h"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>

int main() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() /
                      ("sms-power-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    assert(fs::create_directory(root));
    const std::string first = (root / "power-0").string();
    const std::string second = (root / "power-1").string();
    a7682e_power::Settings settings;
    assert(a7682e_power::load(first.c_str(), second.c_str(), settings) == a7682e_power::LoadResult::Missing);
    assert(a7682e_power::save(first.c_str(), second.c_str(), false, 1));
    assert(a7682e_power::load(first.c_str(), second.c_str(), settings) == a7682e_power::LoadResult::Ready);
    assert(!settings.enabled && settings.generation == 1);
    assert(a7682e_power::save(first.c_str(), second.c_str(), true, 2));
    assert(a7682e_power::save(first.c_str(), second.c_str(), false, 3));
    assert(a7682e_power::load(first.c_str(), second.c_str(), settings) == a7682e_power::LoadResult::Ready);
    assert(!settings.enabled && settings.generation == 3);

    assert(fs::remove(second));
    assert(a7682e_power::load(first.c_str(), second.c_str(), settings) == a7682e_power::LoadResult::Ready);
    assert(settings.enabled && settings.generation == 2);
    assert(a7682e_power::save(first.c_str(), second.c_str(), false, 3));
    FILE* interrupted = std::fopen((first + ".tmp").c_str(), "wb");
    assert(interrupted != nullptr);
    assert(std::fputs("partial", interrupted) >= 0);
    assert(std::fclose(interrupted) == 0);
    assert(a7682e_power::load(first.c_str(), second.c_str(), settings) == a7682e_power::LoadResult::Ready);
    assert(!settings.enabled && settings.generation == 3);
    assert(!a7682e_power::save((root / "missing" / "power-0").string().c_str(),
                                (root / "missing" / "power-1").string().c_str(), true, 4));
    FILE* corrupt = std::fopen(first.c_str(), "wb");
    assert(corrupt != nullptr);
    assert(std::fputs("invalid\n", corrupt) >= 0);
    assert(std::fclose(corrupt) == 0);
    assert(a7682e_power::load(first.c_str(), second.c_str(), settings) == a7682e_power::LoadResult::Error);
    corrupt = std::fopen(first.c_str(), "wb");
    assert(corrupt != nullptr);
    assert(std::fputs("SMSPOWER1 184467440737095516160 9 0\n", corrupt) >= 0);
    assert(std::fclose(corrupt) == 0);
    assert(a7682e_power::load(first.c_str(), second.c_str(), settings) == a7682e_power::LoadResult::Error);
    assert(a7682e_power::load((root / "missing" / "power-0").string().c_str(),
                              second.c_str(), settings) == a7682e_power::LoadResult::Ready);
    assert(!settings.enabled);
    assert(fs::remove(first));
    assert(fs::remove(second));
    assert(fs::remove(first + ".tmp"));
    assert(fs::remove(root));
}
