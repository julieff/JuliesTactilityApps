// SPDX-License-Identifier: GPL-3.0-or-later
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

enum A7682eNotificationMode {
    A7682E_NOTIFICATION_FULL,
    A7682E_NOTIFICATION_GENERIC,
    A7682E_NOTIFICATION_OFF,
};

enum A7682eSimStatus {
    A7682E_SIM_UNAVAILABLE,
    A7682E_SIM_NOT_READY,
    A7682E_SIM_READY,
};

enum A7682eDeleteStatus {
    A7682E_DELETE_LOADING,
    A7682E_DELETE_IDLE,
    A7682E_DELETE_WORKING,
    A7682E_DELETE_PROTECTED,
    A7682E_DELETE_FAILED,
};

struct A7682eSettings {
    enum A7682eNotificationMode notification;
    uint16_t poll_seconds;
    uint16_t retention;
    bool retry;
};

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
    bool power_setting_ready;
    bool power_requested;
    bool power_on;
    bool power_changing;
    bool power_setting_pending;
    bool power_setting_failed;
    error_t power_error;
    struct A7682eSettings settings;
    bool settings_ready;
    bool settings_pending;
    bool settings_failed;
    bool retention_working;
    bool retention_deferred;
    bool retention_failed;
    enum A7682eSimStatus sim;
    /** Registration status from the modem, or -1 when unavailable. */
    int8_t circuit_registration;
    int8_t eps_registration;
    bool diagnostics_stale;
    error_t last_modem_error;
    enum A7682eDeleteStatus deletion;
    bool deletion_ready;
    bool deletion_pending;
};

struct A7682eApi {
    error_t (*get_status)(struct Device* device, struct A7682eStatus* out_status);
    error_t (*send_sms)(struct Device* device, const char* phone_number, const char* message);
    error_t (*get_conversations)(struct Device* device, struct A7682eConversation* out_conversations,
                                 size_t capacity, size_t* out_count);
    error_t (*get_messages)(struct Device* device, const char* phone_number,
                            struct A7682eMessage* out_messages, size_t capacity, size_t* out_count);
    error_t (*mark_read)(struct Device* device, const char* phone_number, uint32_t last_id);
    error_t (*set_power)(struct Device* device, bool enabled);
    error_t (*set_settings)(struct Device* device, const struct A7682eSettings* settings);
    error_t (*delete_conversation)(struct Device* device, const char* number);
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
 * Returns ERROR_INVALID_STATE when the modem is off or not ready.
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
 * @param[in] last_id the newest message that the user has seen. Messages with a higher id stay unread.
 */
error_t a7682e_mark_read(struct Device* device, const char* phone_number, uint32_t last_id);

/** Request a persistent power change without blocking on storage or modem I/O. */
error_t a7682e_set_power(struct Device* device, bool enabled);

/** Request validated settings without blocking on storage or modem I/O. */
error_t a7682e_set_settings(struct Device* device, const struct A7682eSettings* settings);

/** Request deletion after confirmation. The worker refuses protected conversations. */
error_t a7682e_delete_conversation(struct Device* device, const char* number);

#ifdef __cplusplus
}
#endif
