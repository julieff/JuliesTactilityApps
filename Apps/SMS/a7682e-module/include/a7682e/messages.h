// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define A7682E_PHONE_NUMBER_MAX 24
#define A7682E_MESSAGE_MAX 160
#define A7682E_PREVIEW_MAX 40

/** Messages kept per conversation. The oldest message is overwritten by a new one. */
#define A7682E_HISTORY_MESSAGES_PER_CONVERSATION 200
/** Conversations kept. The least recently active conversation is removed for a new one. */
#define A7682E_HISTORY_CONVERSATIONS 32

enum A7682eMessageState {
    A7682E_MESSAGE_UNREAD = 0,
    A7682E_MESSAGE_READ = 1,
    A7682E_MESSAGE_SENDING = 2,
    A7682E_MESSAGE_SENT = 3,
    A7682E_MESSAGE_FAILED = 4,
    A7682E_MESSAGE_UNKNOWN = 5,
};

static inline bool a7682e_message_is_outgoing(uint8_t state) {
    return state >= A7682E_MESSAGE_SENDING;
}

struct A7682eMessage {
    uint32_t id;
    uint8_t state;
    char text[A7682E_MESSAGE_MAX + 1];
};

struct A7682eConversation {
    char number[A7682E_PHONE_NUMBER_MAX + 1];
    /**
     * Never 0 and not kept across restarts. A conversation that replaces a removed one with the same number gets
     * another identity.
     */
    uint32_t identity;
    uint32_t last_id;
    uint32_t count;
    uint32_t unread;
    uint8_t last_state;
    char preview[A7682E_PREVIEW_MAX + 1];
};

#ifdef __cplusplus
}
#endif
