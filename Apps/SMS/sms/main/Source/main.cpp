// SPDX-License-Identifier: GPL-3.0-or-later
#include "MissingModem.h"
#include "PendingReads.h"

#include <AppLocalisation.h>
#include <app/event.h>
#include <app/install.h>
#include <app/scheduler.h>

#include <a7682e/sms.h>

#include <lvgl.h>
#include <lvgl/fonts.h>
#include <lvgl/grid_navigation.h>
#include <lvgl/icons/shared.h>
#include <lvgl/theme.h>
#include <lvgl/widgets/card.h>
#include <lvgl/widgets/icon_button.h>
#include <lvgl/widgets/list.h>
#include <lvgl/widgets/toolbar.h>
#include <lvgl_window_manager/window_manager.h>

#include <tactility/check.h>
#include <tactility/concurrent/task_event_group.h>
#include <tactility/device.h>
#include <tactility/driver.h>
#include <tactility/error.h>
#include <tactility/safe_mode.h>

#include <sdkconfig.h>

#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {

constexpr unsigned UI_REFRESH_MS = 500;
constexpr char OPEN_ARGUMENT_PREFIX[] = "open:";

enum class Page { Conversations, Thread, Compose, Settings };

struct AppContext {
    struct ReplyDraft {
        char number[A7682E_PHONE_NUMBER_MAX + 1] {};
        char message[A7682E_MESSAGE_MAX + 1] {};
    };
    AppInstanceId appId = 0;
    TaskEventGroup events {};
    uint32_t wakeBit = 0;
    Device* modem = nullptr;
    const A7682eApi* modemApi = nullptr;
    char status[320] {};
    // Drafts live here, as windows are destroyed and rebuilt
    char phoneNumber[A7682E_PHONE_NUMBER_MAX + 1] {};
    char newMessage[A7682E_MESSAGE_MAX + 1] {};
    std::vector<ReplyDraft> replyDrafts;
    char sendResult[256] {};
    std::atomic<Page> page { Page::Conversations };

    // The conversation that is open. The app task loads it, so the UI never reads files.
    std::mutex threadMutex;
    char threadNumber[A7682E_PHONE_NUMBER_MAX + 1] {};
    bool threadDirty = false;
    bool threadLoadFailed = false;
    std::vector<A7682eMessage> messages;
    uint32_t messagesGeneration = 0;
    // Newest unread message that the window shows, 0 when there is none
    uint32_t shownUnreadId = 0;

    // Only used on the LVGL thread
    lv_obj_t* root = nullptr;
    lv_obj_t* signalBars[3] {};
    lv_obj_t* signalSlash = nullptr;
    lv_obj_t* modemStatusLabel = nullptr;
    lv_obj_t* listBox = nullptr;
    lv_obj_t* threadBox = nullptr;
    lv_obj_t* phoneField = nullptr;
    lv_obj_t* messageField = nullptr;
    lv_obj_t* sendStatus = nullptr;
    lv_obj_t* powerSwitch = nullptr;
    lv_obj_t* powerStatus = nullptr;
    lv_obj_t* notificationDropdown = nullptr;
    lv_obj_t* pollDropdown = nullptr;
    lv_obj_t* retrySwitch = nullptr;
    lv_obj_t* retentionDropdown = nullptr;
    lv_obj_t* retentionConfirmation = nullptr;
    lv_obj_t* retentionStatus = nullptr;
    uint16_t pendingRetention = 0;
    lv_obj_t* deleteDropdown = nullptr;
    lv_obj_t* deleteButton = nullptr;
    lv_obj_t* deleteConfirmation = nullptr;
    lv_obj_t* deleteWarning = nullptr;
    lv_obj_t* deleteStatus = nullptr;
    char pendingDelete[A7682E_PHONE_NUMBER_MAX + 1] {};
    A7682eConversation deleteChoices[A7682E_HISTORY_CONVERSATIONS] {};
    size_t deleteChoiceCount = 0;
    bool deleteChoicesFailed = false;
    uint32_t deleteChoicesRevision = UINT32_MAX;
    lv_obj_t* settingsStatus = nullptr;
    lv_obj_t* diagnostics = nullptr;
    lv_timer_t* refreshTimer = nullptr;
    lv_timer_t* pageTimer = nullptr;
    uint32_t shownRevision = 0;
    uint32_t shownGeneration = 0;
    bool threadFirstRender = true;
    A7682eConversation shownConversations[A7682E_HISTORY_CONVERSATIONS] {};
    size_t shownCount = 0;
};

void buildPage(AppContext* context);

char* replyDraft(AppContext* context) {
    for (auto& draft : context->replyDrafts) {
        if (strcmp(draft.number, context->threadNumber) == 0) return draft.message;
    }
    if (context->replyDrafts.size() >= A7682E_HISTORY_CONVERSATIONS) {
        context->replyDrafts.erase(context->replyDrafts.begin());
    }
    context->replyDrafts.emplace_back();
    auto& draft = context->replyDrafts.back();
    snprintf(draft.number, sizeof(draft.number), "%s", context->threadNumber);
    return draft.message;
}

error_t modemModuleError() {
    error_t error = ERROR_NONE;
    app_module_for_each_failure(
        [](const AppModuleFailure* failure, void* result) {
            if (strcmp(failure->package_id, "julieff.sms") == 0) *static_cast<error_t*>(result) = failure->error;
        },
        &error);
    return error;
}

void findModem(AppContext* context) {
    Device* modem = nullptr;
    const error_t error = device_get_by_name("a7682e", &modem);
    if (error == ERROR_NONE) {
        Driver* driver = device_get_driver(modem);
        auto* api = driver == nullptr ? nullptr : static_cast<const A7682eApi*>(driver->api);
        A7682eStatus modemStatus {};
        const error_t statusError = api == nullptr ? ERROR_INVALID_STATE :
                                    api->get_status(modem, &modemStatus);
        if (statusError == ERROR_NONE && modemStatus.initialized) {
            context->modem = modem;
            context->modemApi = api;
        } else {
            device_put(modem);
            snprintf(context->status, sizeof(context->status),
                     tr("A7682E device is present but its SMS API is not ready (error %d)."),
                     static_cast<int>(statusError));
        }
    } else if (error == ERROR_NOT_FOUND) {
        describeMissingModem(context->status, sizeof(context->status), safe_mode_is_active(), modemModuleError());
    } else if (error == ERROR_INVALID_STATE) {
        snprintf(context->status, sizeof(context->status),
                 "%s", tr("The A7682E device is present but is not ready."));
    } else {
        snprintf(context->status, sizeof(context->status),
                 tr("Could not inspect the modem device (error %d)."), static_cast<int>(error));
    }
}

void clearWidgetPointers(AppContext* context) {
    for (auto& bar : context->signalBars) bar = nullptr;
    context->signalSlash = nullptr;
    context->modemStatusLabel = nullptr;
    context->listBox = nullptr;
    context->threadBox = nullptr;
    context->phoneField = nullptr;
    context->messageField = nullptr;
    context->sendStatus = nullptr;
    context->powerSwitch = nullptr;
    context->powerStatus = nullptr;
    context->notificationDropdown = nullptr;
    context->pollDropdown = nullptr;
    context->retrySwitch = nullptr;
    context->retentionDropdown = nullptr;
    context->retentionConfirmation = nullptr;
    context->retentionStatus = nullptr;
    context->deleteDropdown = nullptr;
    context->deleteButton = nullptr;
    context->deleteConfirmation = nullptr;
    context->deleteWarning = nullptr;
    context->deleteStatus = nullptr;
    context->pendingDelete[0] = '\0';
    context->pendingRetention = 0;
    context->settingsStatus = nullptr;
    context->diagnostics = nullptr;
}

void onPageTimer(lv_timer_t* timer) {
    auto* context = static_cast<AppContext*>(lv_timer_get_user_data(timer));
    context->pageTimer = nullptr;
    buildPage(context);
}

void showPage(AppContext* context, Page page) {
    context->page.store(page);
    if (context->root != nullptr && context->pageTimer == nullptr) {
        context->pageTimer = lv_timer_create(onPageTimer, 0, context);
        check(context->pageTimer != nullptr);
        lv_timer_set_repeat_count(context->pageTimer, 1);
    }
}

void wakeAppTask(AppContext* context) {
    task_event_group_signal(&context->events, context->wakeBit);
}

void openThread(AppContext* context, const char* number) {
    {
        std::lock_guard lock(context->threadMutex);
        snprintf(context->threadNumber, sizeof(context->threadNumber), "%s", number);
        context->messages.clear();
        context->threadDirty = true;
        context->threadLoadFailed = false;
        context->shownUnreadId = 0;
        context->messagesGeneration++;
    }
    context->sendResult[0] = '\0';
    showPage(context, Page::Thread);
    wakeAppTask(context);
}

void onNewSms(lv_event_t* event) {
    showPage(static_cast<AppContext*>(lv_event_get_user_data(event)), Page::Compose);
}

void onSettings(lv_event_t* event) {
    showPage(static_cast<AppContext*>(lv_event_get_user_data(event)), Page::Settings);
}

void onBack(lv_event_t* event) {
    showPage(static_cast<AppContext*>(lv_event_get_user_data(event)), Page::Conversations);
}

void onClose(lv_event_t* event) {
    auto* context = static_cast<AppContext*>(lv_event_get_user_data(event));
    app_event_emit_close(context->appId);
}

void onConversationClicked(lv_event_t* event) {
    auto* context = static_cast<AppContext*>(lv_event_get_user_data(event));
    const uint32_t index = lv_obj_get_index(lv_event_get_target_obj(event));
    if (index < context->shownCount) {
        openThread(context, context->shownConversations[index].number);
    }
}

void refreshSignal(AppContext* context) {
    if (context->signalSlash == nullptr) return;
    A7682eSignal signal = A7682E_SIGNAL_UNAVAILABLE;
    A7682eStatus status {};
    if (context->modem != nullptr) {
        const error_t error = context->modemApi->get_status(context->modem, &status);
        if (error == ERROR_NONE && status.initialized) {
            signal = status.signal;
            context->status[0] = '\0';
            if (!status.history_ready) {
                snprintf(context->status, sizeof(context->status), "%s", tr("Conversation storage is not ready yet."));
            } else if (status.storage_failed) {
                snprintf(context->status, sizeof(context->status), "%s", tr("The last message could not be saved."));
            } else if (!status.power_setting_ready) {
                snprintf(context->status, sizeof(context->status), "%s", tr("Modem power setting unavailable."));
            } else if (!status.power_requested || !status.power_on) {
                snprintf(context->status, sizeof(context->status), "%s", tr("Modem is off or changing power state."));
            }
            if (status.queued_messages > 0) {
                const size_t length = strlen(context->status);
                char queued[96];
                snprintf(queued, sizeof(queued), tr("%u message(s) queued."),
                         static_cast<unsigned>(status.queued_messages));
                snprintf(context->status + length, sizeof(context->status) - length,
                         "%s%s", length > 0 ? " " : "", queued);
            }
        } else if (error == ERROR_NONE) {
            snprintf(context->status, sizeof(context->status), "%s", tr("A7682E is not ready."));
        } else {
            snprintf(context->status, sizeof(context->status),
                     tr("A7682E status unavailable (error %d)."), static_cast<int>(error));
        }
    }
    lv_label_set_text(context->modemStatusLabel, context->status);
    lv_obj_set_hidden(context->modemStatusLabel, context->status[0] == '\0');
    const unsigned bars = signal == A7682E_SIGNAL_UNAVAILABLE ? 3 : static_cast<unsigned>(signal);
    for (unsigned i = 0; i < 3; ++i) {
        lv_obj_set_style_bg_opa(context->signalBars[i], i < bars ? LV_OPA_COVER : LV_OPA_30,
                                LV_STATE_DEFAULT);
    }
    lv_obj_set_hidden(context->signalSlash, signal != A7682E_SIGNAL_UNAVAILABLE);
}

const char* registrationText(int8_t value) {
    switch (value) {
        case 0: return tr("Not registered");
        case 1: return tr("Home network");
        case 2: return tr("Searching");
        case 3: return tr("Registration denied");
        case 4: return tr("Unknown");
        case 5: return tr("Roaming");
        case -1: return tr("Unavailable or unsupported");
        default: return tr("Other registration state");
    }
}

void refreshSettings(AppContext* context) {
    if (context->powerSwitch == nullptr || context->powerStatus == nullptr) return;
    A7682eStatus status {};
    if (context->modem == nullptr ||
        context->modemApi->get_status(context->modem, &status) != ERROR_NONE) {
        lv_obj_add_state(context->powerSwitch, LV_STATE_DISABLED);
        if (context->settingsStatus != nullptr) {
            lv_obj_add_state(context->notificationDropdown, LV_STATE_DISABLED);
            lv_obj_add_state(context->pollDropdown, LV_STATE_DISABLED);
            lv_obj_add_state(context->retrySwitch, LV_STATE_DISABLED);
            lv_obj_add_state(context->retentionDropdown, LV_STATE_DISABLED);
            lv_obj_add_state(context->deleteDropdown, LV_STATE_DISABLED);
            lv_obj_add_state(context->deleteButton, LV_STATE_DISABLED);
            lv_label_set_text(context->settingsStatus, tr("SMS settings unavailable."));
            lv_label_set_text(context->deleteStatus, tr("Deletion unavailable."));
            lv_label_set_text(context->diagnostics, tr("Diagnostics unavailable."));
        }
        lv_label_set_text(context->powerStatus, context->modem == nullptr ? context->status :
                                                                   tr("Modem status unavailable."));
        return;
    }
    lv_obj_set_state(context->powerSwitch, LV_STATE_DISABLED, !status.power_setting_ready);
    lv_obj_set_state(context->powerSwitch, LV_STATE_CHECKED, status.power_requested);
    const char* text = status.power_setting_failed ?
                       tr("Cannot read or save the power setting; retrying.") :
                       status.power_error != ERROR_NONE ? tr("Modem power change failed; retrying.") :
                       !status.power_setting_ready ? tr("Loading power setting...") :
                       status.power_setting_pending && (status.power_changing || status.power_requested != status.power_on) ?
                       tr("Saving setting and changing modem power...") :
                       status.power_changing || status.power_requested != status.power_on ?
                       tr("Changing modem power...") :
                       status.power_setting_pending ? tr("Saving power setting...") :
                       status.power_on ? tr("Modem is on.") : tr("Modem is off.");
    lv_label_set_text(context->powerStatus, text);
    if (context->settingsStatus == nullptr) return;
    lv_obj_set_state(context->notificationDropdown, LV_STATE_DISABLED, !status.settings_ready);
    lv_obj_set_state(context->pollDropdown, LV_STATE_DISABLED, !status.settings_ready);
    lv_obj_set_state(context->retrySwitch, LV_STATE_DISABLED, !status.settings_ready);
    lv_obj_set_state(context->retentionDropdown, LV_STATE_DISABLED, !status.settings_ready);
    if (context->deleteChoicesRevision != status.history_revision) {
        context->deleteChoicesRevision = status.history_revision;
        char previouslySelected[A7682E_PHONE_NUMBER_MAX + 1] {};
        const uint32_t previousIndex = lv_dropdown_get_selected(context->deleteDropdown);
        if (previousIndex < context->deleteChoiceCount) {
            snprintf(previouslySelected, sizeof(previouslySelected), "%s",
                     context->deleteChoices[previousIndex].number);
        }
        size_t count = 0;
        const error_t error = context->modemApi->get_conversations(context->modem, context->deleteChoices,
                                                                   A7682E_HISTORY_CONVERSATIONS, &count);
        context->deleteChoiceCount = error == ERROR_NONE ? count : 0;
        context->deleteChoicesFailed = error != ERROR_NONE;
        if (context->deleteChoicesFailed) context->deleteChoicesRevision = UINT32_MAX;
        std::string options;
        for (size_t i = 0; i < context->deleteChoiceCount; ++i) {
            if (!options.empty()) options += '\n';
            options += context->deleteChoices[i].number;
        }
        lv_dropdown_set_options(context->deleteDropdown, options.empty() ? tr("No conversations") : options.c_str());
        for (size_t i = 0; i < context->deleteChoiceCount; ++i) {
            if (strcmp(previouslySelected, context->deleteChoices[i].number) == 0) {
                lv_dropdown_set_selected(context->deleteDropdown, static_cast<uint32_t>(i));
                break;
            }
        }
    }
    const bool deleteDisabled = !status.deletion_ready || status.deletion_pending || context->deleteChoiceCount == 0;
    lv_obj_set_state(context->deleteDropdown, LV_STATE_DISABLED, deleteDisabled);
    lv_obj_set_state(context->deleteButton, LV_STATE_DISABLED, deleteDisabled);
    lv_obj_set_hidden(context->deleteConfirmation, context->pendingDelete[0] == '\0');
    lv_label_set_text(context->deleteStatus,
                      status.deletion == A7682E_DELETE_LOADING ? tr("Checking unfinished deletions...") :
                      status.deletion == A7682E_DELETE_WORKING ? tr("Deleting conversation...") :
                      status.deletion == A7682E_DELETE_PROTECTED ?
                      tr("Cannot delete: a send or modem deletion is pending.") :
                      status.deletion == A7682E_DELETE_FAILED ? tr("Deletion storage error; retrying when possible.") :
                      context->deleteChoicesFailed ? tr("Could not load conversations; retrying.") :
                      tr("Choose one conversation to delete."));
    lv_dropdown_set_selected(context->notificationDropdown, static_cast<uint32_t>(status.settings.notification));
    const uint32_t pollIndex = status.settings.poll_seconds == 30 ? 1 :
                               status.settings.poll_seconds == 60 ? 2 :
                               status.settings.poll_seconds == 120 ? 3 : 0;
    lv_dropdown_set_selected(context->pollDropdown, pollIndex);
    lv_obj_set_state(context->retrySwitch, LV_STATE_CHECKED, status.settings.retry);
    const uint16_t retention = context->pendingRetention != 0 ? context->pendingRetention : status.settings.retention;
    lv_dropdown_set_selected(context->retentionDropdown, retention == 50 ? 0 : retention == 100 ? 1 : 2);
    lv_obj_set_hidden(context->retentionConfirmation, context->pendingRetention == 0);
    lv_label_set_text(context->retentionStatus,
                      status.retention_failed ? tr("History trimming failed; retrying.") :
                      status.retention_working ? tr("Trimming older messages...") :
                      status.retention_deferred ? tr("Some messages are protected; trimming will be retried.") :
                      tr("Older eligible messages are removed when the limit is exceeded."));
    lv_label_set_text(context->settingsStatus,
                      status.settings_failed ? tr("Cannot read or save SMS settings; retrying.") :
                      !status.settings_ready ? tr("Loading SMS settings...") :
                      status.settings_pending ? tr("Saving SMS settings...") : tr("SMS settings saved."));
    const char* sim = status.sim == A7682E_SIM_READY ? tr("Ready") :
                      status.sim == A7682E_SIM_NOT_READY ? tr("Not ready") : tr("Unavailable");
    const char* signal = status.signal == A7682E_SIGNAL_LOW ? tr("Low") :
                         status.signal == A7682E_SIGNAL_MEDIUM ? tr("Medium") :
                         status.signal == A7682E_SIGNAL_HIGH ? tr("High") : tr("Unavailable");
    char details[768];
    snprintf(details, sizeof(details),
             tr("Modem: %s\nSIM: %s\nRadio signal: %s\nNetwork: %s\nLTE registration: %s\n"
                "Last modem error: %s\n%sSignal and registration do not guarantee SMS service."),
             status.power_on ? tr("On") : tr("Off"), sim, signal,
             registrationText(status.circuit_registration), registrationText(status.eps_registration),
             status.last_modem_error == ERROR_NONE ? tr("None recorded") : error_to_string(status.last_modem_error),
             status.diagnostics_stale ? tr("Readings unavailable or stale. ") : "");
    lv_label_set_text(context->diagnostics, details);
}

// Fills the list again when a conversation changed
void refreshConversations(AppContext* context, bool force) {
    if (context->listBox == nullptr) return;
    A7682eStatus status {};
    uint32_t revision = 0;
    if (context->modem != nullptr &&
        context->modemApi->get_status(context->modem, &status) == ERROR_NONE) {
        revision = status.history_revision;
    }
    if (!force && revision == context->shownRevision) return;
    context->shownRevision = revision;

    context->shownCount = 0;
    if (context->modem != nullptr) {
        if (context->modemApi->get_conversations(context->modem, context->shownConversations,
                                                 A7682E_HISTORY_CONVERSATIONS,
                                                 &context->shownCount) != ERROR_NONE) {
            context->shownCount = 0;
        }
    }

    lv_obj_clean(context->listBox);
    if (context->shownCount == 0) {
        lv_obj_t* empty = lvgl_list_add_text(context->listBox,
                                             tr("No conversations yet. Use + to send an SMS; received messages appear here."));
        lv_label_set_long_mode(empty, LV_LABEL_LONG_MODE_WRAP);
    }
    for (size_t i = 0; i < context->shownCount; ++i) {
        const A7682eConversation& conversation = context->shownConversations[i];
        lv_obj_t* button = lvgl_list_add_button(context->listBox, nullptr, conversation.number);
        if (conversation.unread != 0) {
            char count[16];
            if (conversation.unread >= 99) snprintf(count, sizeof(count), "99+");
            else snprintf(count, sizeof(count), "%u", static_cast<unsigned>(conversation.unread));
            lv_label_set_text(lv_label_create(button), count);
            lv_obj_t* icon = lv_label_create(button);
            lv_obj_set_style_text_font(icon, lvgl_get_shared_icon_default_font(), LV_STATE_DEFAULT);
            lv_label_set_text(icon, LVGL_ICON_SHARED_MAIL);
        }
        lv_obj_add_event_cb(button, onConversationClicked, LV_EVENT_CLICKED, context);
    }
    lvgl_list_hide_last_divider(context->listBox);
}

void addBubble(lv_obj_t* box, const A7682eMessage& message, const char* number) {
    const bool outgoing = a7682e_message_is_outgoing(message.state);
    lv_obj_t* row = lv_obj_create(box);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_border_width(row, LV_DPX(3), LV_STATE_DEFAULT);
    lv_obj_set_style_border_side(row, outgoing ? LV_BORDER_SIDE_RIGHT : LV_BORDER_SIDE_LEFT, LV_STATE_DEFAULT);
    const lv_color_t accent = lvgl_theme_is_mono() ? lv_obj_get_style_text_color(box, LV_PART_MAIN) :
                              outgoing ? lv_theme_get_color_secondary(box) : lv_theme_get_color_primary(box);
    lv_obj_set_style_border_color(row, accent, LV_STATE_DEFAULT);
    lv_obj_set_style_border_opa(row, LV_OPA_COVER, LV_STATE_DEFAULT);
    lv_obj_set_style_pad_left(row, outgoing ? 0 : LV_DPX(6), LV_STATE_DEFAULT);
    lv_obj_set_style_pad_right(row, outgoing ? LV_DPX(6) : 0, LV_STATE_DEFAULT);
    lv_obj_set_clickable(row, false);
    lv_obj_set_scrollable(row, false);

    const lv_text_align_t alignment = outgoing ? LV_TEXT_ALIGN_RIGHT : LV_TEXT_ALIGN_LEFT;
    lv_obj_t* sender = lv_label_create(row);
    lv_obj_set_width(sender, LV_PCT(100));
    lv_obj_set_style_text_align(sender, alignment, LV_STATE_DEFAULT);
    lv_obj_set_style_text_font(sender, lvgl_get_text_font(FONT_SIZE_SMALL), LV_STATE_DEFAULT);
    lv_label_set_text(sender, outgoing ? tr("You") : number);
    lv_obj_t* text = lv_label_create(row);
    lv_label_set_long_mode(text, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(text, LV_PCT(100));
    lv_obj_set_style_text_align(text, alignment, LV_STATE_DEFAULT);
    lv_label_set_text(text, message.text);

    const char* note = message.state == A7682E_MESSAGE_SENDING ? tr("Sending...") :
                       message.state == A7682E_MESSAGE_FAILED ? tr("Not sent") :
                       message.state == A7682E_MESSAGE_UNKNOWN ? tr("Send outcome unknown") : nullptr;
    if (note != nullptr) {
        lv_obj_t* noteLabel = lv_label_create(row);
        lv_obj_set_width(noteLabel, LV_PCT(100));
        lv_obj_set_style_text_align(noteLabel, alignment, LV_STATE_DEFAULT);
        lv_obj_set_style_text_font(noteLabel, lvgl_get_text_font(FONT_SIZE_SMALL), LV_STATE_DEFAULT);
        lv_label_set_text(noteLabel, note);
    }
}

// Shows the messages that the app task loaded
void refreshThread(AppContext* context) {
    if (context->threadBox == nullptr) return;
    const bool scrollToBottom = context->threadFirstRender || lv_obj_get_scroll_bottom(context->threadBox) <= 0;
    const int32_t scrollY = lv_obj_get_scroll_y(context->threadBox);
    {
        std::lock_guard lock(context->threadMutex);
        if (context->messagesGeneration == context->shownGeneration) return;
        context->shownGeneration = context->messagesGeneration;
        lv_obj_clean(context->threadBox);
        if (context->messages.empty()) {
            lv_obj_t* info = lv_label_create(context->threadBox);
            lv_label_set_long_mode(info, LV_LABEL_LONG_MODE_WRAP);
            lv_obj_set_width(info, LV_PCT(100));
            lv_label_set_text(info, context->threadLoadFailed ? tr("This conversation could not be read.") :
                                                                 tr("No messages yet."));
        }
        for (const auto& message : context->messages) {
            addBubble(context->threadBox, message, context->threadNumber);
            if (message.state == A7682E_MESSAGE_UNREAD) context->shownUnreadId = message.id;
        }
        if (context->shownUnreadId != 0) wakeAppTask(context);
    }
    lv_obj_update_layout(context->threadBox);
    lv_obj_scroll_to_y(context->threadBox, scrollToBottom ? LV_COORD_MAX : scrollY, LV_ANIM_OFF);
    context->threadFirstRender = false;
}

void refreshUi(lv_timer_t* timer) {
    auto* context = static_cast<AppContext*>(lv_timer_get_user_data(timer));
    switch (context->page.load()) {
        case Page::Conversations:
            refreshSignal(context);
            refreshConversations(context, false);
            break;
        case Page::Thread:
            refreshThread(context);
            break;
        case Page::Compose:
            break;
        case Page::Settings:
            refreshSettings(context);
            break;
    }
}

lv_obj_t* createHeaderButton(lv_obj_t* parent, const char* icon,
                             lv_event_cb_t callback, AppContext* context) {
    lv_obj_t* button = lvgl_icon_button_create(parent);
    lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, context);
    lv_obj_t* label = lv_label_create(button);
    lv_label_set_text(label, icon);
    lv_obj_set_style_text_font(label, lvgl_get_shared_icon_default_font(), LV_STATE_DEFAULT);
    return button;
}

void createHomeHeader(lv_obj_t* parent, AppContext* context) {
    lv_obj_t* header = lv_obj_create(parent);
    lv_obj_remove_style_all(header);
    lv_obj_set_size(header, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(header, LV_DPX(4), LV_STATE_DEFAULT);
    lv_obj_set_style_pad_column(header, LV_DPX(4), LV_STATE_DEFAULT);

    lv_obj_t* navigation = lv_obj_create(header);
    lv_obj_remove_style_all(navigation);
    lv_obj_set_size(navigation, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(navigation, LV_FLEX_FLOW_ROW);
    lv_obj_t* close = createHeaderButton(navigation, LVGL_ICON_SHARED_CLOSE, onClose, context);
    lvgl_grid_navigation_add(navigation);
    lvgl_grid_navigation_focus_without_touch(navigation, close);

    lv_obj_t* title = lv_label_create(header);
    lv_label_set_text(title, "SMS");
    lv_obj_t* spacer = lv_obj_create(header);
    lv_obj_remove_style_all(spacer);
    lv_obj_set_size(spacer, 0, 1);
    lv_obj_set_flex_grow(spacer, 1);
    lv_obj_set_clickable(spacer, false);

    lv_obj_t* signal = lv_obj_create(header);
    lv_obj_remove_style_all(signal);
    lv_obj_set_size(signal, LV_DPX(20), LV_DPX(20));
    lv_obj_set_clickable(signal, false);
    const lv_color_t color = lv_obj_get_style_text_color(header, LV_PART_MAIN);
    for (unsigned i = 0; i < 3; ++i) {
        lv_obj_t* bar = lv_obj_create(signal);
        lv_obj_remove_style_all(bar);
        lv_obj_set_size(bar, LV_DPX(4), LV_DPX(6 + 5 * i));
        lv_obj_align(bar, LV_ALIGN_BOTTOM_LEFT, LV_DPX(1 + 6 * i), 0);
        lv_obj_set_style_bg_color(bar, color, LV_STATE_DEFAULT);
        lv_obj_set_clickable(bar, false);
        context->signalBars[i] = bar;
    }
    static lv_point_precise_t slashPoints[2];
    slashPoints[0] = { LV_DPX(1), LV_DPX(1) };
    slashPoints[1] = { LV_DPX(19), LV_DPX(19) };
    context->signalSlash = lv_line_create(signal);
    lv_line_set_points(context->signalSlash, slashPoints, 2);
    lv_obj_set_style_line_color(context->signalSlash, lv_color_hex(0xe53935), LV_STATE_DEFAULT);
    lv_obj_set_style_line_width(context->signalSlash, LV_DPX(2), LV_STATE_DEFAULT);

    lv_obj_t* actions = lv_obj_create(header);
    lv_obj_remove_style_all(actions);
    lv_obj_set_size(actions, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(actions, LV_FLEX_FLOW_ROW);
    createHeaderButton(actions, LVGL_ICON_SHARED_SETTINGS, onSettings, context);
    createHeaderButton(actions, LVGL_ICON_SHARED_ADD, onNewSms, context);
    lvgl_grid_navigation_add(actions);
}

void onInputChanged(lv_event_t* event) {
    auto* context = static_cast<AppContext*>(lv_event_get_user_data(event));
    lv_obj_t* field = lv_event_get_target_obj(event);
    if (field == context->phoneField) {
        snprintf(context->phoneNumber, sizeof(context->phoneNumber), "%s",
                 lv_textarea_get_text(field));
    } else if (field == context->messageField) {
        char* message = context->page.load() == Page::Compose ? context->newMessage : replyDraft(context);
        snprintf(message, A7682E_MESSAGE_MAX + 1, "%s", lv_textarea_get_text(field));
    }
    context->sendResult[0] = '\0';
    if (context->sendStatus != nullptr) lv_label_set_text(context->sendStatus, "");
}

const char* describeSendError(error_t error) {
    switch (error) {
        case ERROR_INVALID_ARGUMENT:
            return tr("Enter a phone number (digits, optional leading +) and a message with supported ASCII characters.");
        case ERROR_RESOURCE:
            return tr("The send queue is full. Try again shortly.");
        case ERROR_OUT_OF_RANGE:
            return tr("The message is too long.");
        case ERROR_INVALID_STATE:
            return tr("The modem is off or not ready. Turn it on in settings.");
        default:
            return tr("The message was not queued.");
    }
}

void onSend(lv_event_t* event) {
    auto* context = static_cast<AppContext*>(lv_event_get_user_data(event));
    if (context->messageField == nullptr || context->modem == nullptr) return;
    const bool newConversation = context->page.load() == Page::Compose;
    char number[A7682E_PHONE_NUMBER_MAX + 1] {};
    if (newConversation) {
        if (context->phoneField == nullptr) return;
        snprintf(number, sizeof(number), "%s", lv_textarea_get_text(context->phoneField));
    } else {
        std::lock_guard lock(context->threadMutex);
        snprintf(number, sizeof(number), "%s", context->threadNumber);
    }
    char* message = newConversation ? context->newMessage : replyDraft(context);
    snprintf(message, A7682E_MESSAGE_MAX + 1, "%s",
             lv_textarea_get_text(context->messageField));

    const error_t error = context->modemApi->send_sms(context->modem, number, message);
    if (error != ERROR_NONE) {
        snprintf(context->sendResult, sizeof(context->sendResult), "%s", describeSendError(error));
        lv_label_set_text(context->sendStatus, context->sendResult);
        return;
    }

    if (newConversation) context->phoneNumber[0] = '\0';
    message[0] = '\0';
    context->sendResult[0] = '\0';
    if (newConversation) {
        openThread(context, number);
    } else {
        lv_textarea_set_text(context->messageField, "");
        lv_label_set_text(context->sendStatus, "");
        wakeAppTask(context);
    }
}

lv_obj_t* createContent(lv_obj_t* parent) {
    lv_obj_t* content = lv_obj_create(parent);
    lv_obj_set_width(content, LV_PCT(100));
    lv_obj_set_height(content, 0);
    lv_obj_set_flex_grow(content, 1);
    lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_radius(content, 0, LV_STATE_DEFAULT);
    lv_obj_set_style_border_width(content, 0, LV_STATE_DEFAULT);
    lv_obj_set_style_pad_all(content, LV_DPX(8), LV_STATE_DEFAULT);
    lv_obj_set_scroll_dir(content, LV_DIR_VER);
    return content;
}

void createConversationsPage(lv_obj_t* parent, AppContext* context) {
    createHomeHeader(parent, context);
    lv_obj_t* content = createContent(parent);

    context->listBox = lvgl_list_create(content);
    lv_obj_set_size(context->listBox, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_border_width(context->listBox, 0, LV_STATE_DEFAULT);
    lv_obj_set_scrollable(context->listBox, false);
    context->modemStatusLabel = lv_label_create(content);
    lv_label_set_text(context->modemStatusLabel, context->status);
    lv_label_set_long_mode(context->modemStatusLabel, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(context->modemStatusLabel, LV_PCT(100));
    refreshConversations(context, true);
}

void onPowerChanged(lv_event_t* event) {
    auto* context = static_cast<AppContext*>(lv_event_get_user_data(event));
    const bool enabled = lv_obj_has_state(lv_event_get_target_obj(event), LV_STATE_CHECKED);
    if (context->modem == nullptr || context->modemApi->set_power(context->modem, enabled) != ERROR_NONE) {
        refreshSettings(context);
        lv_label_set_text(context->powerStatus, tr("Could not request modem power change."));
    } else {
        refreshSettings(context);
    }
}

void onSmsSettingsChanged(lv_event_t* event) {
    auto* context = static_cast<AppContext*>(lv_event_get_user_data(event));
    A7682eStatus status {};
    if (context->modem == nullptr ||
        context->modemApi->get_status(context->modem, &status) != ERROR_NONE || !status.settings_ready) {
        refreshSettings(context);
        if (context->settingsStatus != nullptr) lv_label_set_text(context->settingsStatus, tr("SMS settings unavailable."));
        return;
    }
    lv_obj_t* target = lv_event_get_target_obj(event);
    if (target == context->notificationDropdown) {
        status.settings.notification = static_cast<A7682eNotificationMode>(lv_dropdown_get_selected(target));
    } else if (target == context->pollDropdown) {
        constexpr uint16_t intervals[] = { 10, 30, 60, 120 };
        const uint32_t selected = lv_dropdown_get_selected(target);
        if (selected >= sizeof(intervals) / sizeof(intervals[0])) return;
        status.settings.poll_seconds = intervals[selected];
    } else if (target == context->retrySwitch) {
        status.settings.retry = lv_obj_has_state(target, LV_STATE_CHECKED);
    } else if (target == context->retentionDropdown) {
        constexpr uint16_t limits[] = { 50, 100, 200 };
        const uint32_t selected = lv_dropdown_get_selected(target);
        if (selected >= sizeof(limits) / sizeof(limits[0])) return;
        if (limits[selected] < status.settings.retention) {
            context->pendingRetention = limits[selected];
            refreshSettings(context);
            return;
        }
        context->pendingRetention = 0;
        status.settings.retention = limits[selected];
    }
    if (context->modemApi->set_settings(context->modem, &status.settings) != ERROR_NONE) {
        refreshSettings(context);
        lv_label_set_text(context->settingsStatus, tr("Could not request SMS settings change."));
    } else {
        refreshSettings(context);
    }
}

void onRetentionConfirm(lv_event_t* event) {
    auto* context = static_cast<AppContext*>(lv_event_get_user_data(event));
    const bool confirm = lv_obj_get_user_data(lv_event_get_target_obj(event)) != nullptr;
    A7682eStatus status {};
    if (confirm && context->pendingRetention != 0 &&
        context->modem != nullptr && context->modemApi->get_status(context->modem, &status) == ERROR_NONE) {
        status.settings.retention = context->pendingRetention;
        if (context->modemApi->set_settings(context->modem, &status.settings) != ERROR_NONE) {
            context->pendingRetention = 0;
            refreshSettings(context);
            lv_label_set_text(context->settingsStatus, tr("Could not request retention change."));
            return;
        }
    }
    context->pendingRetention = 0;
    refreshSettings(context);
}

void onDeleteRequested(lv_event_t* event) {
    auto* context = static_cast<AppContext*>(lv_event_get_user_data(event));
    const uint32_t selected = lv_dropdown_get_selected(context->deleteDropdown);
    if (selected >= context->deleteChoiceCount) return;
    snprintf(context->pendingDelete, sizeof(context->pendingDelete), "%s", context->deleteChoices[selected].number);
    char warning[192];
    snprintf(warning, sizeof(warning), tr("Delete all messages with %s?"), context->pendingDelete);
    lv_label_set_text(context->deleteWarning, warning);
    lv_obj_set_hidden(context->deleteConfirmation, false);
}

void onDeleteConfirm(lv_event_t* event) {
    auto* context = static_cast<AppContext*>(lv_event_get_user_data(event));
    const bool confirm = lv_obj_get_user_data(lv_event_get_target_obj(event)) != nullptr;
    if (confirm && context->pendingDelete[0] != '\0' &&
        (context->modem == nullptr ||
         context->modemApi->delete_conversation(context->modem, context->pendingDelete) != ERROR_NONE)) {
        context->pendingDelete[0] = '\0';
        refreshSettings(context);
        lv_label_set_text(context->deleteStatus, tr("Could not request conversation deletion."));
        return;
    }
    context->pendingDelete[0] = '\0';
    refreshSettings(context);
}

lv_obj_t* createSettingsCard(lv_obj_t* parent, const char* title = nullptr) {
    lv_obj_t* card = lvgl_card_create(parent);
    lv_obj_set_size(card, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, LV_DPX(8), LV_STATE_DEFAULT);
    lv_obj_set_style_border_width(card, LV_MAX(LV_DPX(3), 3), LV_STATE_DEFAULT);
    lv_obj_set_style_border_color(card, lv_obj_get_style_text_color(card, LV_PART_MAIN), LV_STATE_DEFAULT);
    lv_obj_set_style_border_opa(card, LV_OPA_COVER, LV_STATE_DEFAULT);
    lv_obj_set_style_border_side(card, LV_BORDER_SIDE_FULL, LV_STATE_DEFAULT);
    lv_obj_set_scrollable(card, false);
    if (title != nullptr) {
        lv_obj_t* label = lv_label_create(card);
        lv_obj_set_width(label, LV_PCT(100));
        lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_WRAP);
        lv_label_set_text(label, title);
    }
    return card;
}

void createSettingsPage(lv_obj_t* parent, AppContext* context) {
    lv_obj_t* toolbar = window_manager_toolbar_create(parent, context->appId, tr("SMS settings"));
    lv_obj_set_width(toolbar, LV_PCT(100));
    lvgl_toolbar_set_nav_action(toolbar, LV_SYMBOL_LEFT, onBack, context);
    lv_obj_t* content = createContent(parent);
    lv_obj_set_style_pad_row(content, LV_DPX(8), LV_STATE_DEFAULT);
    lv_obj_t* card = createSettingsCard(content);
    lv_obj_t* row = lv_obj_create(card);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(row, false);
    lv_obj_t* label = lv_label_create(row);
    lv_label_set_text(label, tr("Modem"));
    lv_obj_set_flex_grow(label, 1);
    lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_WRAP);
    context->powerSwitch = lv_switch_create(row);
    lvgl_grid_navigation_add(row);
    lvgl_grid_navigation_focus_without_touch(row, context->powerSwitch);
    lv_obj_add_event_cb(context->powerSwitch, onPowerChanged, LV_EVENT_VALUE_CHANGED, context);
    context->powerStatus = lv_label_create(card);
    lv_obj_set_width(context->powerStatus, LV_PCT(100));
    lv_label_set_long_mode(context->powerStatus, LV_LABEL_LONG_MODE_WRAP);

    card = createSettingsCard(content, tr("Notifications"));
    context->notificationDropdown = lv_dropdown_create(card);
    lv_obj_set_width(context->notificationDropdown, LV_PCT(100));
    lv_dropdown_set_options(context->notificationDropdown, tr("Full preview\nGeneric\nOff"));
    lv_obj_add_event_cb(context->notificationDropdown, onSmsSettingsChanged, LV_EVENT_VALUE_CHANGED, context);

    card = createSettingsCard(content, tr("Receive and signal polling"));
    context->pollDropdown = lv_dropdown_create(card);
    lv_obj_set_width(context->pollDropdown, LV_PCT(100));
    lv_dropdown_set_options(context->pollDropdown, tr("10 seconds\n30 seconds\n60 seconds\n120 seconds"));
    lv_obj_add_event_cb(context->pollDropdown, onSmsSettingsChanged, LV_EVENT_VALUE_CHANGED, context);

    card = createSettingsCard(content);
    row = lv_obj_create(card);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(row, false);
    label = lv_label_create(row);
    lv_label_set_text(label, tr("Retry rejected sends"));
    lv_obj_set_flex_grow(label, 1);
    lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_WRAP);
    context->retrySwitch = lv_switch_create(row);
    lvgl_grid_navigation_add(row);
    lvgl_grid_navigation_focus_without_touch(row, context->retrySwitch);
    lv_obj_add_event_cb(context->retrySwitch, onSmsSettingsChanged, LV_EVENT_VALUE_CHANGED, context);

    card = createSettingsCard(content, tr("Messages per conversation"));
    context->retentionDropdown = lv_dropdown_create(card);
    lv_obj_set_width(context->retentionDropdown, LV_PCT(100));
    lv_dropdown_set_options(context->retentionDropdown, tr("50 messages\n100 messages\n200 messages"));
    lv_obj_add_event_cb(context->retentionDropdown, onSmsSettingsChanged, LV_EVENT_VALUE_CHANGED, context);
    context->retentionConfirmation = lv_obj_create(card);
    lv_obj_remove_style_all(context->retentionConfirmation);
    lv_obj_set_size(context->retentionConfirmation, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(context->retentionConfirmation, LV_FLEX_FLOW_COLUMN);
    lv_obj_t* warning = lv_label_create(context->retentionConfirmation);
    lv_obj_set_width(warning, LV_PCT(100));
    lv_label_set_long_mode(warning, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text(warning, tr("Remove older eligible messages to lower the limit?"));
    row = lv_obj_create(context->retentionConfirmation);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_t* confirm = lv_button_create(row);
    lv_label_set_text(lv_label_create(confirm), tr("Remove"));
    lv_obj_set_user_data(confirm, context);
    lv_obj_add_event_cb(confirm, onRetentionConfirm, LV_EVENT_CLICKED, context);
    lv_obj_t* cancel = lv_button_create(row);
    lv_label_set_text(lv_label_create(cancel), tr("Cancel"));
    lv_obj_add_event_cb(cancel, onRetentionConfirm, LV_EVENT_CLICKED, context);
    lvgl_grid_navigation_add(row);
    context->retentionStatus = lv_label_create(card);
    lv_obj_set_width(context->retentionStatus, LV_PCT(100));
    lv_label_set_long_mode(context->retentionStatus, LV_LABEL_LONG_MODE_WRAP);

    card = createSettingsCard(content, tr("Delete conversation"));
    context->deleteDropdown = lv_dropdown_create(card);
    lv_obj_set_width(context->deleteDropdown, LV_PCT(100));
    context->deleteButton = lv_button_create(card);
    lv_label_set_text(lv_label_create(context->deleteButton), tr("Delete..."));
    lv_obj_add_event_cb(context->deleteButton, onDeleteRequested, LV_EVENT_CLICKED, context);
    context->deleteConfirmation = lv_obj_create(card);
    lv_obj_remove_style_all(context->deleteConfirmation);
    lv_obj_set_size(context->deleteConfirmation, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(context->deleteConfirmation, LV_FLEX_FLOW_COLUMN);
    context->deleteWarning = lv_label_create(context->deleteConfirmation);
    lv_obj_set_width(context->deleteWarning, LV_PCT(100));
    lv_label_set_long_mode(context->deleteWarning, LV_LABEL_LONG_MODE_WRAP);
    row = lv_obj_create(context->deleteConfirmation);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    confirm = lv_button_create(row);
    lv_label_set_text(lv_label_create(confirm), tr("Delete"));
    lv_obj_set_user_data(confirm, context);
    lv_obj_add_event_cb(confirm, onDeleteConfirm, LV_EVENT_CLICKED, context);
    cancel = lv_button_create(row);
    lv_label_set_text(lv_label_create(cancel), tr("Cancel"));
    lv_obj_add_event_cb(cancel, onDeleteConfirm, LV_EVENT_CLICKED, context);
    lvgl_grid_navigation_add(row);
    context->deleteStatus = lv_label_create(card);
    lv_obj_set_width(context->deleteStatus, LV_PCT(100));
    lv_label_set_long_mode(context->deleteStatus, LV_LABEL_LONG_MODE_WRAP);
    context->deleteChoicesRevision = UINT32_MAX;
    context->settingsStatus = lv_label_create(content);
    lv_obj_set_width(context->settingsStatus, LV_PCT(100));
    lv_label_set_long_mode(context->settingsStatus, LV_LABEL_LONG_MODE_WRAP);
    card = createSettingsCard(content, tr("Diagnostics"));
    context->diagnostics = lv_label_create(card);
    lv_obj_set_width(context->diagnostics, LV_PCT(100));
    lv_label_set_long_mode(context->diagnostics, LV_LABEL_LONG_MODE_WRAP);
    refreshSettings(context);
}

void createThreadPage(lv_obj_t* parent, AppContext* context) {
    char number[A7682E_PHONE_NUMBER_MAX + 1];
    {
        std::lock_guard lock(context->threadMutex);
        snprintf(number, sizeof(number), "%s", context->threadNumber);
        context->shownGeneration = context->messagesGeneration - 1;
    }
    lv_obj_t* toolbar = window_manager_toolbar_create(parent, context->appId, number);
    lv_obj_set_width(toolbar, LV_PCT(100));
    lvgl_toolbar_set_nav_action(toolbar, LV_SYMBOL_LEFT, onBack, context);

    context->threadBox = createContent(parent);
    context->threadFirstRender = true;
    lv_obj_set_style_pad_row(context->threadBox, LV_DPX(6), LV_STATE_DEFAULT);

    if (context->modem == nullptr) {
        lv_obj_t* info = lv_label_create(parent);
        lv_label_set_long_mode(info, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_width(info, LV_PCT(100));
        lv_label_set_text(info, context->status);
        return;
    }

    context->sendStatus = lv_label_create(parent);
    lv_obj_set_width(context->sendStatus, LV_PCT(100));
    lv_label_set_long_mode(context->sendStatus, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text(context->sendStatus, context->sendResult);

    lv_obj_t* composer = lv_obj_create(parent);
    lv_obj_remove_style_all(composer);
    lv_obj_set_size(composer, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(composer, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(composer, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(composer, LV_DPX(4), LV_STATE_DEFAULT);
    lv_obj_set_style_pad_column(composer, LV_DPX(4), LV_STATE_DEFAULT);

    context->messageField = lv_textarea_create(composer);
    lv_obj_set_flex_grow(context->messageField, 1);
    lv_textarea_set_one_line(context->messageField, true);
    lv_textarea_set_max_length(context->messageField, A7682E_MESSAGE_MAX);
    lv_textarea_set_placeholder_text(context->messageField, tr("Message"));
    lv_textarea_set_text(context->messageField, replyDraft(context));
    lv_obj_add_event_cb(context->messageField, onInputChanged, LV_EVENT_VALUE_CHANGED, context);
    lv_obj_add_event_cb(context->messageField, onSend, LV_EVENT_READY, context);

    lv_obj_t* sendButton = lv_button_create(composer);
    lv_label_set_text(lv_label_create(sendButton), tr("Send"));
    lv_obj_add_event_cb(sendButton, onSend, LV_EVENT_CLICKED, context);
}

void createComposePage(lv_obj_t* parent, AppContext* context) {
    lv_obj_t* toolbar = window_manager_toolbar_create(parent, context->appId, tr("New SMS"));
    lv_obj_set_width(toolbar, LV_PCT(100));
    lvgl_toolbar_set_nav_action(toolbar, LV_SYMBOL_LEFT, onBack, context);
    lv_obj_t* content = createContent(parent);

    if (context->status[0] != '\0') {
        lv_obj_t* card = lvgl_card_create(content);
        lv_obj_set_width(card, LV_PCT(100));
        lv_obj_set_height(card, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_gap(card, LV_DPX(8), LV_STATE_DEFAULT);
        lv_obj_set_scrollable(card, false);

        lv_obj_t* status = lv_label_create(card);
        lv_label_set_text(status, context->status);
        lv_label_set_long_mode(status, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_width(status, LV_PCT(100));
    }

    if (context->modem == nullptr) return;

    context->phoneField = lv_textarea_create(content);
    lv_obj_set_width(context->phoneField, LV_PCT(100));
    lv_textarea_set_one_line(context->phoneField, true);
    lv_textarea_set_max_length(context->phoneField, A7682E_PHONE_NUMBER_MAX);
    lv_textarea_set_placeholder_text(context->phoneField, tr("Phone number (+country code)"));
    lv_textarea_set_text(context->phoneField, context->phoneNumber);
    lv_obj_add_event_cb(context->phoneField, onInputChanged, LV_EVENT_VALUE_CHANGED, context);

    context->messageField = lv_textarea_create(content);
    lv_obj_set_width(context->messageField, LV_PCT(100));
    lv_obj_set_height(context->messageField, LV_DPX(88));
    lv_textarea_set_max_length(context->messageField, A7682E_MESSAGE_MAX);
    lv_textarea_set_placeholder_text(context->messageField,
                                     tr("Message (160 supported ASCII characters max)"));
    lv_textarea_set_text(context->messageField, context->newMessage);
    lv_obj_add_event_cb(context->messageField, onInputChanged, LV_EVENT_VALUE_CHANGED, context);

    lv_obj_t* sendButton = lv_button_create(content);
    lv_obj_set_width(sendButton, LV_PCT(100));
    lv_label_set_text(lv_label_create(sendButton), tr("Send SMS"));
    lv_obj_add_event_cb(sendButton, onSend, LV_EVENT_CLICKED, context);

    context->sendStatus = lv_label_create(content);
    lv_obj_set_width(context->sendStatus, LV_PCT(100));
    lv_label_set_long_mode(context->sendStatus, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text(context->sendStatus, context->sendResult);
}

void buildPage(AppContext* context) {
    lv_obj_t* parent = context->root;
    if (context->refreshTimer != nullptr) {
        lv_timer_delete(context->refreshTimer);
        context->refreshTimer = nullptr;
    }
    clearWidgetPointers(context);
    lv_obj_clean(parent);
    lv_obj_set_flex_flow(parent, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(parent, false);
    lv_obj_set_style_pad_row(parent, 0, LV_STATE_DEFAULT);

    switch (context->page.load()) {
        case Page::Conversations:
            createConversationsPage(parent, context);
            break;
        case Page::Thread:
            createThreadPage(parent, context);
            break;
        case Page::Compose:
            createComposePage(parent, context);
            break;
        case Page::Settings:
            createSettingsPage(parent, context);
            break;
    }

    context->refreshTimer = lv_timer_create(refreshUi, UI_REFRESH_MS, context);
    check(context->refreshTimer != nullptr);
    refreshUi(context->refreshTimer);
}

void onRootDeleted(lv_event_t* event) {
    auto* context = static_cast<AppContext*>(lv_event_get_user_data(event));
    if (context->refreshTimer != nullptr) {
        lv_timer_delete(context->refreshTimer);
        context->refreshTimer = nullptr;
    }
    if (context->pageTimer != nullptr) {
        lv_timer_delete(context->pageTimer);
        context->pageTimer = nullptr;
    }
    context->root = nullptr;
    clearWidgetPointers(context);
}

void createWidgets(lv_obj_t* root, AppContext* context) {
    context->root = root;
    lv_obj_add_event_cb(root, onRootDeleted, LV_EVENT_DELETE, context);
    buildPage(context);
}

// Reads the open conversation from the modem module's storage. This is file I/O, so it runs on the app task.
void serviceThread(AppContext* context, std::vector<A7682eMessage>& buffer, uint32_t& loadedRevision) {
    if (context->modem == nullptr || context->page.load() != Page::Thread) return;

    char number[A7682E_PHONE_NUMBER_MAX + 1];
    bool dirty = false;
    {
        std::lock_guard lock(context->threadMutex);
        snprintf(number, sizeof(number), "%s", context->threadNumber);
        dirty = context->threadDirty;
    }
    A7682eStatus status {};
    if (context->modemApi->get_status(context->modem, &status) != ERROR_NONE || !status.history_ready) {
        return;
    }
    if (!dirty && status.history_revision == loadedRevision) return;

    size_t count = 0;
    const error_t error = context->modemApi->get_messages(context->modem, number, buffer.data(),
                                                          buffer.size(), &count);
    {
        std::lock_guard lock(context->threadMutex);
        // Another conversation was opened meanwhile and stays marked as to be loaded
        if (strcmp(number, context->threadNumber) != 0) return;
        bool changed = context->threadLoadFailed != (error != ERROR_NONE);
        if (error == ERROR_NONE) {
            changed = changed || context->messages.size() != count;
            if (!changed) {
                for (size_t i = 0; i < count; ++i) {
                    if (context->messages[i].id != buffer[i].id ||
                        context->messages[i].state != buffer[i].state ||
                        strcmp(context->messages[i].text, buffer[i].text) != 0) {
                        changed = true;
                        break;
                    }
                }
            }
            if (changed) context->messages.assign(buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(count));
            context->threadDirty = false;
        } else {
            changed = changed || !context->messages.empty();
            context->messages.clear();
            context->threadDirty = true;
        }
        context->threadLoadFailed = error != ERROR_NONE;
        if (changed) context->messagesGeneration++;
    }

    if (error != ERROR_NONE) return;
    loadedRevision = status.history_revision;
}

// Marks the messages that the window showed as read. This is file I/O, so it runs on the app task.
void markShownRead(AppContext* context, PendingReads& pendingReads) {
    {
        std::lock_guard lock(context->threadMutex);
        if (context->shownUnreadId != 0) pendingReads.add(context->threadNumber, context->shownUnreadId);
        context->shownUnreadId = 0;
    }
    // This changes the revision, so the conversation is loaded again with its messages as read
    pendingReads.flush([context](const char* number, uint32_t lastId) {
        return context->modemApi->mark_read(context->modem, number, lastId) == ERROR_NONE;
    });
}

// Opens the conversation of a tapped notification, from an "<identity>:<number>" argument.
// The list stays open when another conversation with the same number replaced it.
void openFromNotification(AppContext* context, const char* argument) {
    char* end = nullptr;
    const unsigned long identity = strtoul(argument, &end, 10);
    if (end == argument || *end != ':') return;
    const char* number = end + 1;
    std::vector<A7682eConversation> conversations(A7682E_HISTORY_CONVERSATIONS);
    size_t count = 0;
    if (context->modemApi->get_conversations(context->modem, conversations.data(), conversations.size(),
                                             &count) != ERROR_NONE) {
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(conversations[i].number, number) == 0 && conversations[i].identity != identity) return;
    }
    openThread(context, number);
}

} // namespace

extern "C" int main(int argc, char* argv[]) {
    AppL10nScope l10n("julieff.sms");
    // On the heap: it holds the conversation list, which is too much for the app task's stack
    auto contextOwner = std::make_unique<AppContext>();
    AppContext& context = *contextOwner;
    context.appId = app_scheduler_current_app_id();

    findModem(&context);

    task_event_group_construct(&context.events);
    check(task_event_group_claim_bit(&context.events, &context.wakeBit) == ERROR_NONE);
    AppEventSubscription subscription {};
    check(app_event_subscribe(&subscription, &context.events) == ERROR_NONE);

    // A tapped notification starts the app with the conversation to open
    for (int i = 0; i < argc; ++i) {
        if (argv[i] != nullptr && strncmp(argv[i], OPEN_ARGUMENT_PREFIX, sizeof(OPEN_ARGUMENT_PREFIX) - 1) == 0 &&
            context.modem != nullptr) {
            openFromNotification(&context, argv[i] + sizeof(OPEN_ARGUMENT_PREFIX) - 1);
            break;
        }
    }

    WindowId window = 0;
    // Without a window the app has no way to close, so it ends
    bool shouldClose = window_manager_open(context.appId, &context.events, &window, nullptr) != ERROR_NONE;

    std::vector<A7682eMessage> loadBuffer(A7682E_HISTORY_MESSAGES_PER_CONVERSATION);
    uint32_t loadedRevision = 0;
    PendingReads pendingReads;
    while (!shouldClose) {
        task_event_group_wait_any(&context.events, nullptr, pdMS_TO_TICKS(UI_REFRESH_MS));
        WindowContent content {};
        if (window_manager_begin(window, &content)) {
            if (content.is_new) createWidgets(content.root, &context);
            window_manager_end(window);
        }
        AppEvent event {};
        while (app_event_poll(&subscription, &event) == ERROR_NONE) {
            if (event.type == APP_EVENT_CLOSE) {
                shouldClose = true;
                break;
            }
        }
        markShownRead(&context, pendingReads);
        // A buried window shows nothing, so its conversation is loaded when it's back on top
        if (!shouldClose && window_manager_get_state(window) == WINDOW_STATE_GRANTED) {
            serviceThread(&context, loadBuffer, loadedRevision);
        }
    }

    window_manager_close(window);
    if (context.modem != nullptr) {
        device_put(context.modem);
    }
    check(app_event_unsubscribe(&subscription) == ERROR_NONE);
    task_event_group_release_bit(&context.events, context.wakeBit);
    task_event_group_destruct(&context.events);
    return 0;
}
