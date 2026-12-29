// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

/** Conversations whose shown messages still have to be marked as read, up to and including lastId. */
class PendingReads {
public:
    void add(const char* number, uint32_t lastId) {
        for (auto& entry : entries) {
            if (entry.number == number) {
                entry.lastId = std::max(entry.lastId, lastId);
                return;
            }
        }
        entries.push_back({ number, lastId });
    }

    /** Calls markRead(number, lastId) for every entry and keeps those for which it returns false. */
    template <typename MarkRead>
    void flush(MarkRead markRead) {
        entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const Entry& entry) {
            return markRead(entry.number.c_str(), entry.lastId);
        }), entries.end());
    }

private:
    struct Entry {
        std::string number;
        uint32_t lastId;
    };
    std::vector<Entry> entries;
};
