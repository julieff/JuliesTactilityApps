#pragma once

#include <tactility/device.h>
#include <tactility/error.h>

#include <stddef.h>
#include <stdint.h>

#include <a7682e/messages.h>
#include <a7682e/signal.h>

#ifdef __cplusplus
extern "C" {
#endif

#define A7682E_SEND_QUEUE_CAPACITY 4

struct A7682eStatus {
    bool initialized;
    uint8_t queued_messages;
    uint32_t sent_messages;
    error_t last_send_error;
    enum A7682eSignal signal;
    /** Whether the conversation storage is available. Messages can't be saved or shown until it is. */
    bool history_ready;
    /** Set when the last attempt to store a message failed */
    bool storage_failed;
    /** Changes whenever a conversation changes */
    uint32_t history_revision;
};

struct A7682eApi {
    error_t (*get_status)(struct Device* device, struct A7682eStatus* out_status);
    error_t (*send_sms)(struct Device* device, const char* phone_number, const char* message);
    error_t (*get_conversations)(struct Device* device, struct A7682eConversation* out_conversations,
                                 size_t capacity, size_t* out_count);
    error_t (*get_messages)(struct Device* device, const char* phone_number,
                            struct A7682eMessage* out_messages, size_t capacity, size_t* out_count);
    error_t (*mark_read)(struct Device* device, const char* phone_number);
};

extern const struct DeviceType A7682E_DEVICE_TYPE;
extern const struct A7682eApi A7682E_API;

/**
 * Read the driver's published status. The device must be a ready A7682E device.
 */
error_t a7682e_get_status(struct Device* device, struct A7682eStatus* out_status);

/**
 * Queue a plain-text SMS. Numbers may contain digits and one leading plus sign;
 * messages are limited to 160 characters from the supported single-septet
 * ASCII set. At most four messages, including the active message, are accepted.
 * Returns ERROR_RESOURCE when full. Rejected or unsubmitted messages are retried;
 * an uncertain submission is recorded as unknown and is not retried.
 */
error_t a7682e_send_sms(struct Device* device, const char* phone_number, const char* message);

/**
 * Read the conversations, most recently active first. Only reads memory, so it is safe on the UI thread.
 */
error_t a7682e_get_conversations(struct Device* device, struct A7682eConversation* out_conversations,
                                 size_t capacity, size_t* out_count);

/**
 * Read the newest messages of a conversation, oldest first. At most
 * A7682E_HISTORY_MESSAGES_PER_CONVERSATION are kept. Reads a file: don't call it on the UI thread.
 * @retval ERROR_INVALID_STATE when the storage isn't available
 * @retval ERROR_RESOURCE when the conversation couldn't be read
 */
error_t a7682e_get_messages(struct Device* device, const char* phone_number,
                            struct A7682eMessage* out_messages, size_t capacity, size_t* out_count);

/**
 * Mark the received messages of a conversation as read. Writes a file: don't call it on the UI thread.
 */
error_t a7682e_mark_read(struct Device* device, const char* phone_number);

#ifdef __cplusplus
}
#endif
