#include <app/event.h>
#include <app/scheduler.h>

#include <a7682e/sms.h>

#include <lvgl.h>
#include <lvgl/fonts.h>
#include <lvgl/grid_navigation.h>
#include <lvgl/icons/shared.h>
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

#include <sdkconfig.h>

#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

namespace {

constexpr unsigned UI_REFRESH_MS = 500;
constexpr char OPEN_ARGUMENT_PREFIX[] = "open:";

enum class Page { Conversations, Thread, Compose };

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
    char status[160] {};
    // Drafts live here, as windows are destroyed and rebuilt
    char phoneNumber[A7682E_PHONE_NUMBER_MAX + 1] {};
    char newMessage[A7682E_MESSAGE_MAX + 1] {};
    std::vector<ReplyDraft> replyDrafts;
    char sendResult[96] {};
    std::atomic<Page> page { Page::Conversations };

    // The conversation that is open. The app task loads it, so the UI never reads files.
    std::mutex threadMutex;
    char threadNumber[A7682E_PHONE_NUMBER_MAX + 1] {};
    bool threadDirty = false;
    bool threadLoadFailed = false;
    std::vector<A7682eMessage> messages;
    uint32_t messagesGeneration = 0;

    // Only used on the LVGL thread
    lv_obj_t* root = nullptr;
    lv_obj_t* signalBars[3] {};
    lv_obj_t* signalSlash = nullptr;
    lv_obj_t* signalText = nullptr;
    lv_obj_t* modemStatusLabel = nullptr;
    lv_obj_t* listBox = nullptr;
    lv_obj_t* threadBox = nullptr;
    lv_obj_t* phoneField = nullptr;
    lv_obj_t* messageField = nullptr;
    lv_obj_t* sendStatus = nullptr;
    lv_timer_t* refreshTimer = nullptr;
    lv_timer_t* pageTimer = nullptr;
    uint32_t shownRevision = 0;
    uint32_t shownGeneration = 0;
    bool threadFirstRender = true;
    A7682eConversation shownConversations[A7682E_HISTORY_CONVERSATIONS] {};
    size_t shownCount = 0;
};

void createWidgets(lv_obj_t* parent, void* userData);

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
            snprintf(context->status, sizeof(context->status),
                     "A7682E ready. %u message(s) queued.",
                     static_cast<unsigned>(modemStatus.queued_messages));
        } else {
            device_put(modem);
            snprintf(context->status, sizeof(context->status),
                     "A7682E device is present but its SMS API is not ready (error %d).",
                     static_cast<int>(statusError));
        }
    } else if (error == ERROR_NOT_FOUND) {
        snprintf(context->status, sizeof(context->status),
                 "No A7682E modem found. Requires a T-Deck Max with modem.");
    } else if (error == ERROR_INVALID_STATE) {
        snprintf(context->status, sizeof(context->status),
                 "The A7682E device is present but is not ready.");
    } else {
        snprintf(context->status, sizeof(context->status),
                 "Could not inspect the modem device (error %d).", static_cast<int>(error));
    }
}

void clearWidgetPointers(AppContext* context) {
    context->root = nullptr;
    for (auto& bar : context->signalBars) bar = nullptr;
    context->signalSlash = nullptr;
    context->signalText = nullptr;
    context->modemStatusLabel = nullptr;
    context->listBox = nullptr;
    context->threadBox = nullptr;
    context->phoneField = nullptr;
    context->messageField = nullptr;
    context->sendStatus = nullptr;
}

void onPageTimer(lv_timer_t* timer) {
    auto* context = static_cast<AppContext*>(lv_timer_get_user_data(timer));
    context->pageTimer = nullptr;
    createWidgets(context->root, context);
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
        context->messagesGeneration++;
    }
    context->sendResult[0] = '\0';
    showPage(context, Page::Thread);
    wakeAppTask(context);
}

void onNewSms(lv_event_t* event) {
    showPage(static_cast<AppContext*>(lv_event_get_user_data(event)), Page::Compose);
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
            const int written = snprintf(context->status, sizeof(context->status),
                                         "A7682E ready. %u message(s) queued.",
                                         static_cast<unsigned>(status.queued_messages));
            if (written > 0 && static_cast<size_t>(written) < sizeof(context->status)) {
                if (!status.history_ready) {
                    snprintf(context->status + written, sizeof(context->status) - written,
                             " Conversation storage is not ready yet.");
                } else if (status.storage_failed) {
                    snprintf(context->status + written, sizeof(context->status) - written,
                             " The last message could not be saved.");
                }
            }
        } else if (error == ERROR_NONE) {
            snprintf(context->status, sizeof(context->status), "A7682E is not ready.");
        } else {
            snprintf(context->status, sizeof(context->status),
                     "A7682E status unavailable (error %d).", static_cast<int>(error));
        }
    }
    lv_label_set_text(context->modemStatusLabel, context->status);
    const unsigned bars = signal == A7682E_SIGNAL_UNAVAILABLE ? 3 : static_cast<unsigned>(signal);
    for (unsigned i = 0; i < 3; ++i) {
        lv_obj_set_style_bg_opa(context->signalBars[i], i < bars ? LV_OPA_COVER : LV_OPA_30,
                                LV_STATE_DEFAULT);
    }
    lv_obj_set_hidden(context->signalSlash, signal != A7682E_SIGNAL_UNAVAILABLE);
    const char* text = signal == A7682E_SIGNAL_LOW ? "Signal: low" :
                       signal == A7682E_SIGNAL_MEDIUM ? "Signal: medium" :
                       signal == A7682E_SIGNAL_HIGH ? "Signal: high" : "Signal unavailable";
    lv_label_set_text(context->signalText, text);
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
                                             "No conversations yet. Use + to send an SMS; received messages appear here.");
        lv_label_set_long_mode(empty, LV_LABEL_LONG_MODE_WRAP);
    }
    for (size_t i = 0; i < context->shownCount; ++i) {
        const A7682eConversation& conversation = context->shownConversations[i];
        char text[A7682E_PHONE_NUMBER_MAX + A7682E_PREVIEW_MAX + 24];
        if (conversation.unread > 0) {
            snprintf(text, sizeof(text), "* %s (%u): %s", conversation.number,
                     static_cast<unsigned>(conversation.unread), conversation.preview);
        } else {
            snprintf(text, sizeof(text), "%s: %s%s", conversation.number,
                     a7682e_message_is_outgoing(conversation.last_state) ? "You: " : "",
                     conversation.preview);
        }
        lv_obj_t* button = lvgl_list_add_button(context->listBox, nullptr, text);
        lv_obj_add_event_cb(button, onConversationClicked, LV_EVENT_CLICKED, context);
    }
    lvgl_list_hide_last_divider(context->listBox);
}

void addBubble(lv_obj_t* box, const A7682eMessage& message) {
    const bool outgoing = a7682e_message_is_outgoing(message.state);
    lv_obj_t* row = lv_obj_create(box);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, outgoing ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_clickable(row, false);

    lv_obj_t* bubble = lv_obj_create(row);
    lv_obj_set_size(bubble, LV_PCT(80), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(bubble, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(bubble, false);
    lv_obj_set_style_radius(bubble, LV_DPX(8), LV_STATE_DEFAULT);
    lv_obj_set_style_pad_all(bubble, LV_DPX(6), LV_STATE_DEFAULT);
    lv_obj_set_style_border_width(bubble, 0, LV_STATE_DEFAULT);
    if (outgoing) {
        const lv_palette_t palette = message.state == A7682E_MESSAGE_FAILED ? LV_PALETTE_RED : LV_PALETTE_BLUE;
        lv_obj_set_style_bg_color(bubble, lv_palette_main(palette), LV_STATE_DEFAULT);
        lv_obj_set_style_text_color(bubble, lv_color_white(), LV_STATE_DEFAULT);
    }

    lv_obj_t* text = lv_label_create(bubble);
    lv_label_set_long_mode(text, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(text, LV_PCT(100));
    lv_label_set_text(text, message.text);

    const char* note = message.state == A7682E_MESSAGE_SENDING ? "Sending..." :
                       message.state == A7682E_MESSAGE_FAILED ? "Not sent" :
                       message.state == A7682E_MESSAGE_UNKNOWN ? "Send outcome unknown" : nullptr;
    if (note != nullptr) {
        lv_obj_t* noteLabel = lv_label_create(bubble);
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
            lv_label_set_text(info, context->threadLoadFailed ? "This conversation could not be read." :
                                                                 "No messages yet.");
        }
        for (const auto& message : context->messages) {
            addBubble(context->threadBox, message);
        }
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
            return "Enter a phone number (digits, optional leading +) and a message with supported ASCII characters.";
        case ERROR_RESOURCE:
            return "The send queue is full. Try again shortly.";
        case ERROR_OUT_OF_RANGE:
            return "The message is too long.";
        default:
            return "The message was not queued.";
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

    context->signalText = lv_label_create(content);
    lv_obj_set_width(context->signalText, LV_PCT(100));
    lv_obj_t* card = lvgl_card_create(content);
    lv_obj_set_width(card, LV_PCT(100));
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_scrollable(card, false);
    context->listBox = lvgl_list_create(card);
    lv_obj_set_size(context->listBox, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_scrollable(context->listBox, false);
    context->modemStatusLabel = lv_label_create(content);
    lv_label_set_text(context->modemStatusLabel, context->status);
    lv_label_set_long_mode(context->modemStatusLabel, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(context->modemStatusLabel, LV_PCT(100));
    refreshConversations(context, true);
}

void createThreadPage(lv_obj_t* parent, AppContext* context) {
    char number[A7682E_PHONE_NUMBER_MAX + 1];
    {
        std::lock_guard lock(context->threadMutex);
        snprintf(number, sizeof(number), "%s", context->threadNumber);
        context->shownGeneration = context->messagesGeneration - 1;
    }
    lv_obj_t* toolbar = lvgl_toolbar_create(parent, number);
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
    lv_textarea_set_placeholder_text(context->messageField, "Message");
    lv_textarea_set_text(context->messageField, replyDraft(context));
    lv_obj_add_event_cb(context->messageField, onInputChanged, LV_EVENT_VALUE_CHANGED, context);
    lv_obj_add_event_cb(context->messageField, onSend, LV_EVENT_READY, context);

    lv_obj_t* sendButton = lv_button_create(composer);
    lv_label_set_text(lv_label_create(sendButton), "Send");
    lv_obj_add_event_cb(sendButton, onSend, LV_EVENT_CLICKED, context);
}

void createComposePage(lv_obj_t* parent, AppContext* context) {
    lv_obj_t* toolbar = lvgl_toolbar_create(parent, "New SMS");
    lv_obj_set_width(toolbar, LV_PCT(100));
    lvgl_toolbar_set_nav_action(toolbar, LV_SYMBOL_LEFT, onBack, context);
    lv_obj_t* content = createContent(parent);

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

    if (context->modem == nullptr) return;

    context->phoneField = lv_textarea_create(content);
    lv_obj_set_width(context->phoneField, LV_PCT(100));
    lv_textarea_set_one_line(context->phoneField, true);
    lv_textarea_set_max_length(context->phoneField, A7682E_PHONE_NUMBER_MAX);
    lv_textarea_set_placeholder_text(context->phoneField, "Phone number (+country code)");
    lv_textarea_set_text(context->phoneField, context->phoneNumber);
    lv_obj_add_event_cb(context->phoneField, onInputChanged, LV_EVENT_VALUE_CHANGED, context);

    context->messageField = lv_textarea_create(content);
    lv_obj_set_width(context->messageField, LV_PCT(100));
    lv_obj_set_height(context->messageField, LV_DPX(88));
    lv_textarea_set_max_length(context->messageField, A7682E_MESSAGE_MAX);
    lv_textarea_set_placeholder_text(context->messageField,
                                     "Message (160 supported ASCII characters max)");
    lv_textarea_set_text(context->messageField, context->newMessage);
    lv_obj_add_event_cb(context->messageField, onInputChanged, LV_EVENT_VALUE_CHANGED, context);

    lv_obj_t* sendButton = lv_button_create(content);
    lv_obj_set_width(sendButton, LV_PCT(100));
    lv_label_set_text(lv_label_create(sendButton), "Send SMS");
    lv_obj_add_event_cb(sendButton, onSend, LV_EVENT_CLICKED, context);

    context->sendStatus = lv_label_create(content);
    lv_obj_set_width(context->sendStatus, LV_PCT(100));
    lv_label_set_long_mode(context->sendStatus, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text(context->sendStatus, context->sendResult);
}

void createWidgets(lv_obj_t* parent, void* userData) {
    auto* context = static_cast<AppContext*>(userData);
    if (context->refreshTimer != nullptr) {
        lv_timer_delete(context->refreshTimer);
        context->refreshTimer = nullptr;
    }
    clearWidgetPointers(context);
    context->root = parent;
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
    }

    context->refreshTimer = lv_timer_create(refreshUi, UI_REFRESH_MS, context);
    check(context->refreshTimer != nullptr);
    refreshUi(context->refreshTimer);
}

void destroyWidgets(void* userData) {
    auto* context = static_cast<AppContext*>(userData);
    if (context->refreshTimer != nullptr) {
        lv_timer_delete(context->refreshTimer);
        context->refreshTimer = nullptr;
    }
    if (context->pageTimer != nullptr) {
        lv_timer_delete(context->pageTimer);
        context->pageTimer = nullptr;
    }
    clearWidgetPointers(context);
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
    for (size_t i = 0; i < count; ++i) {
        if (buffer[i].state == A7682E_MESSAGE_UNREAD) {
            // This changes the revision, so the conversation is loaded again with its messages as read
            context->modemApi->mark_read(context->modem, number);
            break;
        }
    }
}

} // namespace

extern "C" int main(int argc, char* argv[]) {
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
            openThread(&context, argv[i] + sizeof(OPEN_ARGUMENT_PREFIX) - 1);
            break;
        }
    }

    const WindowId window =
        window_manager_create_ext(context.appId, createWidgets, destroyWidgets, &context);

    std::vector<A7682eMessage> loadBuffer(A7682E_HISTORY_MESSAGES_PER_CONVERSATION);
    uint32_t loadedRevision = 0;
    bool shouldClose = false;
    while (!shouldClose) {
        task_event_group_wait_any(&context.events, nullptr, pdMS_TO_TICKS(UI_REFRESH_MS));
        AppEvent event {};
        while (app_event_poll(&subscription, &event) == ERROR_NONE) {
            if (event.type == APP_EVENT_CLOSE) {
                shouldClose = true;
                break;
            }
        }
        if (!shouldClose) {
            serviceThread(&context, loadBuffer, loadedRevision);
        }
    }

    window_manager_remove(window);
    if (context.modem != nullptr) {
        device_put(context.modem);
    }
    check(app_event_unsubscribe(&subscription) == ERROR_NONE);
    task_event_group_release_bit(&context.events, context.wakeBit);
    task_event_group_destruct(&context.events);
    return 0;
}
