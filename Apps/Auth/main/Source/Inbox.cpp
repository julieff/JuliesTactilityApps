// SPDX-License-Identifier: GPL-3.0-or-later
#include "Inbox.h"

namespace auth {

namespace {

void collect(const Account& account, void* context) {
    auto* inbox = static_cast<Inbox*>(context);
    if (inbox->count < ACCOUNT_MAX) inbox->items[inbox->count++] = account;
    else inbox->skipped++;
}

}

int deliver(Inbox& inbox, const char* name, const char* value) {
    xSemaphoreTake(inbox.mutex, portMAX_DELAY);
    const size_t before = inbox.count;
    int skipped = 0;
    const ImportResult result = importText(name, value, collect, &inbox, skipped);
    inbox.skipped += skipped + (result == ImportResult::Unsupported ? 1 : 0);
    const int added = static_cast<int>(inbox.count - before);
    xSemaphoreGive(inbox.mutex);
    task_event_group_signal(inbox.events, inbox.bit);
    return result == ImportResult::Invalid ? -1 : added;
}

}
