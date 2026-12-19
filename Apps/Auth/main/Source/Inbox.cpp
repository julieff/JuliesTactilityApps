// SPDX-License-Identifier: GPL-3.0-or-later
#include "Inbox.h"

namespace auth {

namespace {

void collect(const Account& account, void* context) {
    auto* inbox = static_cast<Inbox*>(context);
    if (inbox->count < ACCOUNT_MAX) inbox->items[inbox->count++] = account;
    else inbox->dropped++;
}

}

int deliver(Inbox& inbox, const char* name, const char* value, size_t* dropped) {
    xSemaphoreTake(inbox.mutex, portMAX_DELAY);
    const size_t before = inbox.count;
    const size_t droppedBefore = inbox.dropped;
    int skipped = 0;
    const ImportResult result = importText(name, value, collect, &inbox, skipped);
    inbox.skipped += skipped + (result == ImportResult::Unsupported ? 1 : 0);
    const int added = static_cast<int>(inbox.count - before);
    if (dropped != nullptr) *dropped = inbox.dropped - droppedBefore;
    xSemaphoreGive(inbox.mutex);
    task_event_group_signal(inbox.events, inbox.bit);
    return result == ImportResult::Invalid ? -1 : added;
}

}
