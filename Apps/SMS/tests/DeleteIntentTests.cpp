// SPDX-License-Identifier: GPL-3.0-or-later
#include "DeleteIntent.h"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>

int main() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() /
                      ("sms-delete-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    assert(fs::create_directory(root));
    const std::string path = (root / "intent").string();
    char number[A7682E_PHONE_NUMBER_MAX + 1] {};
    assert(a7682e_delete::load(path.c_str(), number, sizeof(number)) == a7682e_power::LoadResult::Missing);
    assert(!a7682e_delete::save(path.c_str(), "../bad"));
    assert(a7682e_delete::save(path.c_str(), "+316123"));
    assert(a7682e_delete::load(path.c_str(), number, sizeof(number)) == a7682e_power::LoadResult::Ready);
    assert(std::string(number) == "+316123");
    FILE* file = std::fopen(path.c_str(), "wb");
    assert(file != nullptr);
    assert(std::fputs("SMSDELETE1 +316123 0\n", file) >= 0);
    assert(std::fclose(file) == 0);
    assert(a7682e_delete::load(path.c_str(), number, sizeof(number)) == a7682e_power::LoadResult::Error);
    assert(a7682e_delete::clear(path.c_str()));
    assert(a7682e_delete::clear(path.c_str()));
    assert(fs::remove(root));
}
