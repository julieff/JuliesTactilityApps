// SPDX-License-Identifier: GPL-3.0-or-later
#include "../sms/main/Source/PendingReads.h"

#include <cassert>

using Calls = std::vector<std::pair<std::string, uint32_t>>;

static Calls flush(PendingReads& reads, const std::string& failing = "") {
    Calls calls;
    reads.flush([&](const char* number, uint32_t lastId) {
        calls.emplace_back(number, lastId);
        return failing != number;
    });
    return calls;
}

int main() {
    PendingReads reads;
    assert(flush(reads).empty());

    // A failure keeps the number and the boundary until it succeeds
    reads.add("1000", 5);
    assert((flush(reads, "1000") == Calls { { "1000", 5 } }));
    assert((flush(reads, "1000") == Calls { { "1000", 5 } }));

    // Another conversation neither replaces it nor waits for it
    reads.add("2000", 7);
    assert((flush(reads, "1000") == Calls { { "1000", 5 }, { "2000", 7 } }));
    assert((flush(reads, "1000") == Calls { { "1000", 5 } }));

    // The boundary of a conversation only moves up
    reads.add("1000", 9);
    reads.add("1000", 8);
    assert((flush(reads) == Calls { { "1000", 9 } }));
    assert(flush(reads).empty());
}
