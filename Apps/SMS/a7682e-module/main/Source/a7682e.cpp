#include <a7682e/sms.h>

#include "History.h"
#include "Inbox.h"
#include "Diagnostics.h"
#include "DeleteIntent.h"
#include "PowerService.h"
#include "SendPolicy.h"
#include "SmsSettings.h"

#include <app/manager.h>
#include <app/paths.h>
#include <app/start.h>
#include <notification/notification.h>

#include <tactility/device.h>
#include <tactility/driver.h>
#include <tactility/drivers/esp32_uart.h>
#include <tactility/drivers/gpio_controller.h>
#include <tactility/drivers/uart_controller.h>
#include <tactility/error.h>
#include <tactility/filesystem/directory.h>
#include <tactility/log.h>
#include <tactility/module.h>

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <sdkconfig.h>

#include <atomic>
#include <cstdio>
#include <cstring>

namespace {

constexpr const char* TAG = "A7682E";
constexpr const char* APP_ID = "julieff.sms";
constexpr uint32_t UART_BAUD_RATE = 115200;
constexpr gpio_pin_t MODEM_POWER_PIN = 0; // XL9555 P00
constexpr gpio_pin_t MODEM_PWRKEY_PIN = 8; // XL9555 P10
constexpr gpio_pin_t MODEM_TX_PIN = 10; // ESP32 TX -> modem RXD (7682_RXD)
constexpr gpio_pin_t MODEM_RX_PIN = 11; // ESP32 RX <- modem TXD (7682_TXD)
constexpr TickType_t UART_READ_SLICE = pdMS_TO_TICKS(100);
constexpr TickType_t SEND_RETRY_DELAY = pdMS_TO_TICKS(30000);
// How often the modem is asked for its signal and for new messages while it has nothing else to do
constexpr TickType_t POLL_INTERVAL = pdMS_TO_TICKS(10000);
// A listing is complete when the modem has been silent this long after its last "OK"
constexpr TickType_t LISTING_SETTLE = pdMS_TO_TICKS(300);
constexpr size_t INBOX_BUFFER_SIZE = 640;
constexpr unsigned MAX_INBOX_SLOTS_PER_POLL = 8;
constexpr TickType_t INBOX_BATCH_TIME = pdMS_TO_TICKS(1500);
constexpr size_t MAX_DIRECTORY_ENTRIES = 64;
constexpr size_t NOTIFICATION_ID_MEMORY = NOTIFICATION_HISTORY_CAPACITY;

struct QueuedSms {
    char number[A7682E_PHONE_NUMBER_MAX + 1];
    char body[A7682E_MESSAGE_MAX + 1];
};

struct ModemState {
    Device* uart = nullptr;
    Device* expander = nullptr;
    GpioDescriptor* powerPin = nullptr;
    GpioDescriptor* pwrkeyPin = nullptr;
    QueueHandle_t sendQueue = nullptr;
    SemaphoreHandle_t workerStopped = nullptr;
    SemaphoreHandle_t tableMutex = nullptr;
    SemaphoreHandle_t fileMutex = nullptr;
    SemaphoreHandle_t controlMutex = nullptr;
    TaskHandle_t worker = nullptr;
    std::atomic<bool> stopRequested { false };
    std::atomic<bool> initialized { false };
    std::atomic<bool> historyReady { false };
    std::atomic<bool> storageFailed { false };
    std::atomic<uint32_t> openRequest { 0 };
    std::atomic<error_t> lastSendError { ERROR_NONE };
    std::atomic<uint32_t> sentMessages { 0 };
    std::atomic<uint8_t> inFlight { 0 };
    std::atomic<uint8_t> outstanding { 0 };
    std::atomic<A7682eSignal> signal { A7682E_SIGNAL_UNAVAILABLE };
    std::atomic<A7682eSimStatus> sim { A7682E_SIM_UNAVAILABLE };
    std::atomic<int8_t> circuitRegistration { -1 };
    std::atomic<int8_t> epsRegistration { -1 };
    std::atomic<bool> diagnosticsValid { false };
    std::atomic<TickType_t> diagnosticsTick { 0 };
    std::atomic<error_t> lastModemError { ERROR_NONE };
    std::atomic<bool> retentionWorking { false };
    std::atomic<bool> retentionDeferred { false };
    std::atomic<bool> retentionFailed { false };
    std::atomic<bool> powerSettingReady { false };
    std::atomic<bool> powerRequested { false };
    std::atomic<bool> powerOn { false };
    std::atomic<bool> powerChanging { false };
    std::atomic<bool> powerSettingPending { false };
    std::atomic<bool> powerSettingFailed { false };
    std::atomic<error_t> powerError { ERROR_NONE };
    uint32_t powerRequestGeneration = 0;
    unsigned long long savedPowerGeneration = 0;
    bool powerBaselineReady = false;
    a7682e_settings::Settings settings {};
    bool settingsReady = false;
    bool settingsPending = false;
    bool settingsFailed = false;
    uint32_t settingsRequestGeneration = 0;
    unsigned long long savedSettingsGeneration = 0;
    A7682eDeleteStatus deleteStatus = A7682E_DELETE_LOADING;
    bool deleteLoaded = false;
    bool deletePending = false;
    bool deleteDurable = false;
    char deleteNumber[A7682E_PHONE_NUMBER_MAX + 1] {};
};

ModemState state;
a7682e_history::History history;
char inboxBuffer[INBOX_BUFFER_SIZE];
unsigned nextInboxSlot = 1;
struct PendingFinish {
    bool active = false;
    char number[A7682E_PHONE_NUMBER_MAX + 1] {};
    uint32_t id = 0;
};
PendingFinish pendingFinish;
uint32_t notificationIds[NOTIFICATION_ID_MEMORY] {};
struct NotificationTarget {
    uint32_t token;
    uint32_t identity;
    char number[A7682E_PHONE_NUMBER_MAX + 1];
};
NotificationTarget notificationTargets[NOTIFICATION_ID_MEMORY] {};
uint32_t nextNotificationToken = 0;
size_t nextNotificationSlot = 0;
Device uartDevice {};
Device modemDevice {};
Device* gpioController = nullptr;
Device* rootDevice = nullptr;
Esp32UartConfig uartConfig {};
const char* modemCompatible[] = { "tactility,a7682e", nullptr };

// CONFIG_TT_DEVICE_NAME_SIMPLE reflects the app's build config, not the running
// firmware, so detect the board by its devicetree instead.
bool isTDeckMaxFirmware() {
    Device* expander = nullptr;
    if (device_get_first_by_compatible("xlsemi,xl9555", &expander) != ERROR_NONE) {
        return false;
    }
    device_put(expander);
    return true;
}

// With @a settle the answer is a listing: it ends when the modem has been silent for a moment after
// an "OK" line (a message in it may say "OK" itself), and too long lines or too much output are cut
// off instead of being an error. ERROR_OUT_OF_RANGE then means that the output was cut off.
error_t readResponse(Device* uart, char* response, size_t responseCapacity,
                     bool waitForPrompt, TickType_t timeout, bool settle = false,
                     bool* rejected = nullptr, bool allowLongLines = false) {
    if (rejected != nullptr) *rejected = false;
    if (response == nullptr || responseCapacity < 8) {
        return ERROR_INVALID_ARGUMENT;
    }

    response[0] = '\0';
    char line[96] {};
    size_t responseLength = 0;
    size_t lineLength = 0;
    bool lineTooLong = false;
    bool okSeen = false;
    bool errorSeen = false;
    bool overflowed = false;
    TickType_t lastByteTick = xTaskGetTickCount();
    const TickType_t deadline = xTaskGetTickCount() + timeout;

    while (!state.stopRequested.load()) {
        const TickType_t remaining = deadline - xTaskGetTickCount();
        if (static_cast<int32_t>(remaining) <= 0) {
            return ERROR_TIMEOUT;
        }

        uint8_t byte = 0;
        const TickType_t slice = remaining < UART_READ_SLICE ? remaining : UART_READ_SLICE;
        const error_t readError = uart_controller_read_byte(uart, &byte, slice);
        if (readError == ERROR_TIMEOUT) {
            if (settle && xTaskGetTickCount() - lastByteTick >= LISTING_SETTLE) {
                if (overflowed) return ERROR_OUT_OF_RANGE;
                if (okSeen) return ERROR_NONE;
                if (errorSeen) return ERROR_RESOURCE;
            }
            continue;
        }
        if (readError != ERROR_NONE) {
            return readError;
        }
        lastByteTick = xTaskGetTickCount();

        if (waitForPrompt && byte == '>') {
            return ERROR_NONE;
        }

        if (responseLength + 1 >= responseCapacity) {
            if (!settle) return ERROR_OUT_OF_RANGE;
            overflowed = true;
        } else {
            response[responseLength++] = static_cast<char>(byte);
            response[responseLength] = '\0';
        }

        if (byte == '\r' || byte == '\n') {
            line[lineLength] = '\0';
            if (!lineTooLong) {
                if (strcmp(line, "OK") == 0) {
                    if (!settle) return ERROR_NONE;
                    okSeen = true;
                } else if (strcmp(line, "ERROR") == 0 || strncmp(line, "+CME ERROR:", 11) == 0 ||
                           strncmp(line, "+CMS ERROR:", 11) == 0) {
                    if (rejected != nullptr) *rejected = true;
                    if (!settle) return ERROR_RESOURCE;
                    errorSeen = true;
                }
            }
            lineLength = 0;
            lineTooLong = false;
        } else {
            // More output after an "OK" line means that it was part of a message
            okSeen = false;
            errorSeen = false;
            if (lineLength + 1 < sizeof(line)) {
                line[lineLength++] = static_cast<char>(byte);
            } else if (settle || allowLongLines) {
                lineTooLong = true;
            } else {
                return ERROR_OUT_OF_RANGE;
            }
        }
    }
    return ERROR_INVALID_STATE;
}

error_t sendCommand(Device* uart, const char* command, char* response,
                    size_t responseCapacity, TickType_t timeout, bool settle = false,
                    bool allowLongLines = false) {
    if (response == nullptr || responseCapacity < 8) return ERROR_INVALID_ARGUMENT;
    response[0] = '\0';
    error_t error = uart_controller_flush_input(uart);
    if (error != ERROR_NONE) { state.lastModemError.store(error); return error; }
    const size_t commandLength = strlen(command);
    error = uart_controller_write_bytes(uart, reinterpret_cast<const uint8_t*>(command),
                                        commandLength, pdMS_TO_TICKS(1000));
    if (error != ERROR_NONE) { state.lastModemError.store(error); return error; }
    error = uart_controller_write_bytes(uart, reinterpret_cast<const uint8_t*>("\r\n"), 2,
                                        pdMS_TO_TICKS(1000));
    if (error != ERROR_NONE) { state.lastModemError.store(error); return error; }
    error = readResponse(uart, response, responseCapacity, false, timeout, settle, nullptr, allowLongLines);
    if (error != ERROR_NONE) state.lastModemError.store(error);
    return error;
}

error_t initializeModem(Device* uart) {
    char response[256] {};
    const char* const commands[] = {
        "AT",
        "ATE0",
        "AT+CMEE=1",
        "AT+CPIN?",
        "AT+CSQ",
        "AT+CREG?",
        "AT+CMGF=1",
        "AT+CNMI=2,1,0,0,0",
    };

    bool responsive = false;
    for (unsigned attempt = 0; attempt < 10 && !state.stopRequested.load(); ++attempt) {
        if (sendCommand(uart, "AT", response, sizeof(response), pdMS_TO_TICKS(2000)) == ERROR_NONE) {
            responsive = true;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    if (!responsive) {
        LOG_E(TAG, "Modem did not answer AT");
        return ERROR_TIMEOUT;
    }

    for (size_t i = 1; i < sizeof(commands) / sizeof(commands[0]); ++i) {
        const bool simQuery = strcmp(commands[i], "AT+CPIN?") == 0;
        const bool statusQuery = simQuery || strcmp(commands[i], "AT+CSQ") == 0 ||
                                 strcmp(commands[i], "AT+CREG?") == 0;
        // The SIM can take a few seconds to become ready after power-up
        const unsigned attempts = simQuery ? 5 : 1;
        error_t error = ERROR_NONE;
        for (unsigned attempt = 0; attempt < attempts && !state.stopRequested.load(); ++attempt) {
            error = sendCommand(uart, commands[i], response, sizeof(response), pdMS_TO_TICKS(5000));
            if (error == ERROR_NONE && (!simQuery || a7682e_sim_is_ready(response))) {
                break;
            }
            if (attempt + 1 < attempts) vTaskDelay(pdMS_TO_TICKS(2000));
        }
        if (error != ERROR_NONE || (simQuery && !a7682e_sim_is_ready(response))) {
            LOG_W(TAG, "%s did not succeed (%s), modem replied: %s", commands[i],
                  error_to_string(error), response);
            // Status queries only report SIM/network state; sending is retried later
            if (statusQuery) continue;
            return error != ERROR_NONE ? error : ERROR_INVALID_STATE;
        }
    }
    return ERROR_NONE;
}

bool validNumber(const char* number) {
    if (number == nullptr || number[0] == '\0') {
        return false;
    }
    size_t length = 0;
    bool hasDigit = false;
    for (; number[length] != '\0'; ++length) {
        if (length >= A7682E_PHONE_NUMBER_MAX) {
            return false;
        }
        if (number[length] == '+' && length == 0) {
            continue;
        }
        if (number[length] < '0' || number[length] > '9') {
            return false;
        }
        hasDigit = true;
    }
    return hasDigit;
}

bool isSingleSeptetAscii(unsigned char character) {
    if ((character >= 'A' && character <= 'Z') ||
        (character >= 'a' && character <= 'z') ||
        (character >= '0' && character <= '9')) {
        return true;
    }
    switch (character) {
        case '@':
        case '$':
        case '!':
        case '"':
        case '#':
        case '%':
        case '&':
        case '\'':
        case '(':
        case ')':
        case '*':
        case '+':
        case ',':
        case '-':
        case '.':
        case '/':
        case ':':
        case ';':
        case '<':
        case '=':
        case '>':
        case '?':
        case '_':
        case ' ':
            return true;
        default:
            return false;
    }
}

error_t sendSmsNow(Device* uart, const QueuedSms& sms, bool& unknown) {
    unknown = false;
    char command[A7682E_PHONE_NUMBER_MAX + 16] {};
    char response[256] {};
    const int written = snprintf(command, sizeof(command), "AT+CMGS=\"%s\"", sms.number);
    if (written < 0 || static_cast<size_t>(written) >= sizeof(command)) {
        return ERROR_OUT_OF_RANGE;
    }

    error_t error = sendCommand(uart, "AT+CMGF=1", response, sizeof(response), pdMS_TO_TICKS(5000));
    if (error != ERROR_NONE) return error;
    error = uart_controller_flush_input(uart);
    if (error == ERROR_NONE) {
        error = uart_controller_write_bytes(uart, reinterpret_cast<const uint8_t*>(command),
                                            static_cast<size_t>(written), pdMS_TO_TICKS(1000));
    }
    if (error == ERROR_NONE) {
        error = uart_controller_write_bytes(uart, reinterpret_cast<const uint8_t*>("\r\n"), 2,
                                            pdMS_TO_TICKS(1000));
    }
    if (error == ERROR_NONE) {
        error = readResponse(uart, response, sizeof(response), true, pdMS_TO_TICKS(10000));
    }
    if (error != ERROR_NONE) {
        return error;
    }

    error = uart_controller_write_bytes(uart, reinterpret_cast<const uint8_t*>(sms.body),
                                        strlen(sms.body), pdMS_TO_TICKS(1000));
    if (error != ERROR_NONE) return error;
    const uint8_t endOfMessage = 0x1a;
    error = uart_controller_write_byte(uart, endOfMessage, pdMS_TO_TICKS(1000));
    if (error != ERROR_NONE) {
        unknown = true;
        return error;
    }
    bool rejected = false;
    error = readResponse(uart, response, sizeof(response), false, pdMS_TO_TICKS(120000), false, &rejected);
    unknown = error != ERROR_NONE && !rejected;
    return error;
}

void lockMutex(void* mutex) {
    xSemaphoreTake(static_cast<SemaphoreHandle_t>(mutex), portMAX_DELAY);
}

void unlockMutex(void* mutex) {
    xSemaphoreGive(static_cast<SemaphoreHandle_t>(mutex));
}

struct DirectoryNames {
    char names[MAX_DIRECTORY_ENTRIES][a7682e_history::FILE_NAME_MAX];
    size_t count;
};

DirectoryNames directoryNames;

void collectName(const DirectoryEntry* entry, void* context) {
    auto* names = static_cast<DirectoryNames*>(context);
    if (entry->is_directory || names->count >= MAX_DIRECTORY_ENTRIES ||
        !a7682e_history::isConversationFileName(entry->name)) {
        return;
    }
    snprintf(names->names[names->count++], sizeof(names->names[0]), "%s", entry->name);
}

// Reads the saved conversations. The storage can be unavailable at first, so the worker tries again later.
bool initHistory(ModemState* modem) {
    char directory[a7682e_history::PATH_MAX_LENGTH];
    if (app_paths_get_user_data_directory(APP_ID, directory, sizeof(directory)) != ERROR_NONE) {
        return false;
    }
    const size_t length = strlen(directory);
    if (snprintf(directory + length, sizeof(directory) - length, "/conversations") >=
        static_cast<int>(sizeof(directory) - length)) {
        return false;
    }
    const error_t makeError = directory_make(directory, true);
    if (makeError != ERROR_NONE && makeError != ERROR_ALREADY_EXISTS) {
        return false;
    }

    lockMutex(modem->fileMutex);
    history.configure(directory);
    if (!history.recoverJournal()) {
        unlockMutex(modem->fileMutex);
        LOG_E(TAG, "Could not recover interrupted history write");
        return false;
    }
    directoryNames.count = 0;
    const error_t listError = directory_list(directory, &directoryNames, collectName);
    bool indexed = true;
    if (listError == ERROR_NONE) {
        for (size_t i = 0; i < directoryNames.count; ++i) {
            // Messages that were still being sent when the module stopped are not going to be sent
            if (!history.indexFile(directoryNames.names[i], true)) {
                LOG_W(TAG, "Could not read conversation %s", directoryNames.names[i]);
                indexed = false;
                break;
            }
        }
    }
    unlockMutex(modem->fileMutex);
    if (listError != ERROR_NONE || !indexed) {
        return false;
    }
    modem->historyReady.store(true);
    LOG_I(TAG, "Conversation storage ready (%u files)", static_cast<unsigned>(directoryNames.count));
    return true;
}

// The notification system calls this on the UI task, so it only wakes the worker
void onNotificationAction(uint32_t, void* data) {
    state.openRequest.store(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(data)));
    TaskHandle_t worker = state.worker;
    if (worker != nullptr) {
        xTaskNotifyGive(worker);
    }
}

void postNotification(const char* number, const char* text) {
    lockMutex(state.controlMutex);
    const unsigned mode = state.settingsReady ? state.settings.notification : A7682E_NOTIFICATION_OFF;
    unlockMutex(state.controlMutex);
    if (mode == A7682E_NOTIFICATION_OFF) return;
    const bool generic = mode == A7682E_NOTIFICATION_GENERIC;
    NotificationContext context = notification_context_for_app(APP_ID, generic ? "New message" : text);
    notification_context_set_title(&context, generic ? "SMS" : number);
    const NotificationTarget previousTarget = notificationTargets[nextNotificationSlot];
    const uint32_t identity = history.identityOf(number);
    if (identity != 0) {
        do { ++nextNotificationToken; } while (nextNotificationToken == 0);
        auto& target = notificationTargets[nextNotificationSlot];
        target.token = nextNotificationToken;
        target.identity = identity;
        snprintf(target.number, sizeof(target.number), "%s", number);
        notification_context_set_action(&context, onNotificationAction,
                                        reinterpret_cast<void*>(static_cast<uintptr_t>(target.token)));
    }
    uint32_t id = 0;
    const error_t error = notification_send(&context, &id);
    if (error == ERROR_NONE) {
        notificationIds[nextNotificationSlot] = id;
        nextNotificationSlot = (nextNotificationSlot + 1) % NOTIFICATION_ID_MEMORY;
    } else {
        notificationTargets[nextNotificationSlot] = previousTarget;
        notification_context_destroy(&context);
        if (error != ERROR_NOT_ALLOWED) {
            LOG_W(TAG, "Could not send a notification: %s", error_to_string(error));
        }
    }
}

void dismissNotifications() {
    for (auto& id : notificationIds) {
        if (id != 0) {
            notification_dismiss(id);
            id = 0;
        }
        for (auto& target : notificationTargets) target.token = 0;
    }
}

// Starts the app on the conversation of a tapped notification. A running app is already showing its conversations.
void handleOpenRequest() {
    const uint32_t request = state.openRequest.exchange(0);
    if (request == 0) return;
    char number[A7682E_PHONE_NUMBER_MAX + 1] {};
    uint32_t identity = 0;
    for (const auto& target : notificationTargets) {
        if (target.token == request) {
            snprintf(number, sizeof(number), "%s", target.number);
            identity = target.identity;
            break;
        }
    }
    if (number[0] == '\0' || history.identityOf(number) != identity || app_manager_is_running(APP_ID)) {
        return;
    }
    char argument[A7682E_PHONE_NUMBER_MAX + 8];
    snprintf(argument, sizeof(argument), "open:%s", number);
    AppStartContext context;
    error_t error = app_start_context_from_id(APP_ID, &context);
    if (error == ERROR_NONE) {
        const char* arguments[] = { argument };
        app_start_context_set_arguments_ext(&context, 1, arguments);
        AppInstanceId instance = 0;
        error = app_start_with_context(&context, &instance);
    }
    if (error != ERROR_NONE) {
        LOG_W(TAG, "Could not start the SMS app: %s", error_to_string(error));
    }
}

void pollSignal(ModemState* modem) {
    modem->diagnosticsValid.store(false);
    char simResponse[256] {};
    char signalResponse[256] {};
    const error_t simError = sendCommand(modem->uart, "AT+CPIN?", simResponse,
                                         sizeof(simResponse), pdMS_TO_TICKS(5000));
    modem->sim.store(simError != ERROR_NONE ? A7682E_SIM_UNAVAILABLE :
                     a7682e_sim_is_ready(simResponse) ? A7682E_SIM_READY :
                     a7682e_diagnostics::simNotReady(simResponse) ? A7682E_SIM_NOT_READY : A7682E_SIM_UNAVAILABLE);
    modem->circuitRegistration.store(-1);
    modem->epsRegistration.store(-1);
    if (simError != ERROR_NONE || !a7682e_sim_is_ready(simResponse)) {
        modem->signal.store(A7682E_SIGNAL_UNAVAILABLE);
        modem->diagnosticsTick.store(xTaskGetTickCount());
        modem->diagnosticsValid.store(true);
        if (!modem->stopRequested.load()) {
            LOG_W(TAG, "SIM not ready or query unavailable (%s): %s", error_to_string(simError), simResponse);
        }
        return;
    }

    const error_t error = sendCommand(modem->uart, "AT+CSQ", signalResponse,
                                      sizeof(signalResponse), pdMS_TO_TICKS(5000));
    const A7682eSignal signal = a7682e_signal_from_responses(
        simResponse, error == ERROR_NONE ? signalResponse : nullptr);
    modem->signal.store(signal);
    char registrationResponse[256] {};
    error_t registrationError = sendCommand(modem->uart, "AT+CREG?", registrationResponse,
                                             sizeof(registrationResponse), pdMS_TO_TICKS(5000));
    if (registrationError == ERROR_NONE) {
        modem->circuitRegistration.store(static_cast<int8_t>(
            a7682e_diagnostics::registration(registrationResponse, "+CREG:")));
    }
    registrationError = sendCommand(modem->uart, "AT+CEREG?", registrationResponse,
                                    sizeof(registrationResponse), pdMS_TO_TICKS(5000));
    if (registrationError == ERROR_NONE) {
        modem->epsRegistration.store(static_cast<int8_t>(
            a7682e_diagnostics::registration(registrationResponse, "+CEREG:")));
    }
    modem->diagnosticsTick.store(xTaskGetTickCount());
    modem->diagnosticsValid.store(true);
    if (signal == A7682E_SIGNAL_UNAVAILABLE && !modem->stopRequested.load()) {
        LOG_W(TAG, "Signal query unavailable (%s): %s", error_to_string(error), signalResponse);
    }
}

// Saves a received message before deleting it from the modem's preferred storage.
bool storeIncoming(ModemState* modem, const a7682e_inbox::IncomingSms& sms, bool& removed) {
    removed = false;
    for (const char* p = sms.number; *p != '\0'; ++p) {
        if (!((*p >= '0' && *p <= '9') || (*p >= 'A' && *p <= 'Z') ||
              (*p >= 'a' && *p <= 'z') || *p == '+')) {
            LOG_E(TAG, "Unsupported sender ID; message %d remains in modem storage", sms.index);
            return false;
        }
    }
    uint32_t id = 0;
    bool duplicate = false;
    lockMutex(modem->fileMutex);
    const bool stored = history.append(sms.number, sms.text, A7682E_MESSAGE_UNREAD, sms.fingerprint,
                                       true, &id, &duplicate, true, sms.identity, sms.identityLength);
    unlockMutex(modem->fileMutex);
    modem->storageFailed.store(!stored);
    if (!stored) {
        LOG_E(TAG, "Could not save a received message; it stays on the SIM");
        return false;
    }

    if (modem->stopRequested.load()) return true;
    char command[24];
    char response[64];
    snprintf(command, sizeof(command), "AT+CMGD=%d", sms.index);
    const error_t error = sendCommand(modem->uart, command, response, sizeof(response),
                                      pdMS_TO_TICKS(5000));
    if (error != ERROR_NONE) {
        LOG_W(TAG, "Could not delete message %d from the SIM: %s", sms.index, error_to_string(error));
    } else {
        removed = true;
        lockMutex(modem->fileMutex);
        const bool finished = history.finishIncoming(sms.number, id);
        unlockMutex(modem->fileMutex);
        if (!finished) {
            pendingFinish.active = true;
            pendingFinish.id = id;
            snprintf(pendingFinish.number, sizeof(pendingFinish.number), "%s", sms.number);
            modem->storageFailed.store(true);
            LOG_E(TAG, "Could not retire deleted message %d; retrying storage", sms.index);
        }
    }
    if (!duplicate) {
        postNotification(sms.number, sms.text);
    }
    return true;
}

void pollInbox(ModemState* modem) {
    if (pendingFinish.active) {
        lockMutex(modem->fileMutex);
        const bool finished = history.finishIncoming(pendingFinish.number, pendingFinish.id);
        unlockMutex(modem->fileMutex);
        if (!finished) {
            modem->storageFailed.store(true);
            return;
        }
        pendingFinish.active = false;
        modem->storageFailed.store(false);
    }
    error_t error = sendCommand(modem->uart, "AT+CPMS?", inboxBuffer, sizeof(inboxBuffer), pdMS_TO_TICKS(5000));
    char storage[3] {};
    unsigned capacity = 0;
    if (error != ERROR_NONE || !a7682e_inbox::parseStorageCapacity(inboxBuffer, storage, capacity)) {
        LOG_W(TAG, "Could not query modem message storage: %s", error_to_string(error));
        return;
    }
    if (capacity == 0) return;
    if (nextInboxSlot > capacity) nextInboxSlot = 1;
    error = sendCommand(modem->uart, "AT+CMGF=0", inboxBuffer, sizeof(inboxBuffer), pdMS_TO_TICKS(5000));
    if (error != ERROR_NONE) {
        LOG_W(TAG, "Could not select PDU mode: %s", error_to_string(error));
        return;
    }
    const TickType_t started = xTaskGetTickCount();
    for (unsigned count = 0; count < MAX_INBOX_SLOTS_PER_POLL && !modem->stopRequested.load() &&
                             modem->powerRequested.load(); ++count) {
        const unsigned slot = nextInboxSlot;
        nextInboxSlot = slot == capacity ? 1 : slot + 1;
        char command[32];
        snprintf(command, sizeof(command), "AT+CMGR=%u", slot);
        error = sendCommand(modem->uart, command, inboxBuffer, sizeof(inboxBuffer), pdMS_TO_TICKS(10000),
                            false, true);
        if (error == ERROR_NONE) {
            a7682e_inbox::IncomingSms sms {};
            const auto result = a7682e_inbox::parseRead(inboxBuffer, static_cast<int>(slot), storage, sms);
            if (result != a7682e_inbox::ReadResult::Invalid && !modem->stopRequested.load()) {
                lockMutex(modem->fileMutex);
                bool ambiguousLegacy = false;
                const bool reconciled = history.reconcileSlot(storage, slot, sms.identity, sms.identityLength,
                                                               &modem->stopRequested, &ambiguousLegacy);
                unlockMutex(modem->fileMutex);
                if (!reconciled) {
                    if (!modem->stopRequested.load()) {
                        modem->storageFailed.store(true);
                        LOG_E(TAG, "Could not reconcile modem slot %u", slot);
                    }
                    break;
                }
                if (ambiguousLegacy) {
                    LOG_W(TAG, "Cannot identify storage of an older pending message in slot %u", slot);
                } else if (result == a7682e_inbox::ReadResult::Received) {
                    bool removed = false;
                    storeIncoming(modem, sms, removed);
                } else if (result == a7682e_inbox::ReadResult::Unsupported) {
                    LOG_W(TAG, "Unsupported PDU in modem slot %u; leaving it in storage", slot);
                }
            } else if (result == a7682e_inbox::ReadResult::Invalid) {
                LOG_W(TAG, "Invalid PDU in modem slot %u; leaving it in storage", slot);
            }
        } else if (!modem->stopRequested.load()) {
            if (error == ERROR_RESOURCE && a7682e_inbox::isEmptySlotResponse(inboxBuffer)) {
                lockMutex(modem->fileMutex);
                const bool reconciled = history.reconcileSlot(storage, slot, nullptr, 0, &modem->stopRequested);
                unlockMutex(modem->fileMutex);
                if (!reconciled) {
                    if (!modem->stopRequested.load()) {
                        modem->storageFailed.store(true);
                        LOG_E(TAG, "Could not reconcile empty modem slot %u", slot);
                    }
                    break;
                }
            } else {
                LOG_W(TAG, "Could not read modem slot %u: %s", slot, error_to_string(error));
                break;
            }
        }
        if (pendingFinish.active || nextInboxSlot == 1 || xTaskGetTickCount() - started >= INBOX_BATCH_TIME) break;
    }
    if (!modem->stopRequested.load()) {
        error = sendCommand(modem->uart, "AT+CMGF=1", inboxBuffer, sizeof(inboxBuffer), pdMS_TO_TICKS(5000));
        if (error != ERROR_NONE) LOG_W(TAG, "Could not restore text mode: %s", error_to_string(error));
    }
}

error_t powerOnModem();
error_t powerOffModem();
error_t establishPowerOff();

void recoverFailedPowerOn() {
    const error_t error = powerOffModem();
    if (error != ERROR_NONE) LOG_E(TAG, "Could not power down after startup failure: %s", error_to_string(error));
}

bool powerSettingsPaths(char* first, char* second, size_t capacity) {
    char directory[a7682e_history::PATH_MAX_LENGTH];
    if (app_paths_get_user_data_directory(APP_ID, directory, sizeof(directory)) != ERROR_NONE) return false;
    const error_t error = directory_make(directory, true);
    if (error != ERROR_NONE && error != ERROR_ALREADY_EXISTS) return false;
    const int a = snprintf(first, capacity, "%s/modem-power-0", directory);
    const int b = snprintf(second, capacity, "%s/modem-power-1", directory);
    return a > 0 && b > 0 && static_cast<size_t>(a) < capacity && static_cast<size_t>(b) < capacity;
}

bool smsSettingsPaths(char* first, char* second, size_t capacity) {
    char directory[a7682e_history::PATH_MAX_LENGTH];
    if (app_paths_get_user_data_directory(APP_ID, directory, sizeof(directory)) != ERROR_NONE) return false;
    const error_t error = directory_make(directory, true);
    if (error != ERROR_NONE && error != ERROR_ALREADY_EXISTS) return false;
    const int a = snprintf(first, capacity, "%s/sms-settings-0", directory);
    const int b = snprintf(second, capacity, "%s/sms-settings-1", directory);
    return a > 0 && b > 0 && static_cast<size_t>(a) < capacity && static_cast<size_t>(b) < capacity;
}

bool deleteIntentPath(char* path, size_t capacity) {
    char directory[a7682e_history::PATH_MAX_LENGTH];
    if (app_paths_get_user_data_directory(APP_ID, directory, sizeof(directory)) != ERROR_NONE) return false;
    const error_t error = directory_make(directory, true);
    if (error != ERROR_NONE && error != ERROR_ALREADY_EXISTS) return false;
    const int length = snprintf(path, capacity, "%s/sms-delete", directory);
    return length > 0 && static_cast<size_t>(length) < capacity;
}

bool serviceDeletion(ModemState* modem) {
    char path[a7682e_history::PATH_MAX_LENGTH + 32];
    char number[A7682E_PHONE_NUMBER_MAX + 1] {};
    lockMutex(modem->controlMutex);
    const bool loading = !modem->deleteLoaded;
    unlockMutex(modem->controlMutex);
    if (loading) {
        const auto result = deleteIntentPath(path, sizeof(path)) ?
                            a7682e_delete::load(path, number, sizeof(number)) :
                            a7682e_power::LoadResult::Error;
        lockMutex(modem->controlMutex);
        if (result == a7682e_power::LoadResult::Error) {
            modem->deleteStatus = A7682E_DELETE_FAILED;
            unlockMutex(modem->controlMutex);
            LOG_E(TAG, "Cannot read pending conversation deletion; will retry");
            return false;
        }
        modem->deletePending = result == a7682e_power::LoadResult::Ready;
        modem->deleteLoaded = true;
        modem->deleteDurable = modem->deletePending;
        if (modem->deletePending) snprintf(modem->deleteNumber, sizeof(modem->deleteNumber), "%s", number);
        modem->deleteStatus = modem->deletePending ? A7682E_DELETE_WORKING : A7682E_DELETE_IDLE;
        unlockMutex(modem->controlMutex);
    }

    lockMutex(modem->controlMutex);
    const bool pending = modem->deletePending;
    const bool durable = modem->deleteDurable;
    snprintf(number, sizeof(number), "%s", modem->deleteNumber);
    unlockMutex(modem->controlMutex);
    if (!pending) return false;
    bool protectedConversation = false;
    lockMutex(modem->fileMutex);
    const bool checked = history.deletionProtected(number, protectedConversation);
    unlockMutex(modem->fileMutex);
    if (!checked || protectedConversation) {
        lockMutex(modem->controlMutex);
        modem->deleteStatus = checked ? A7682E_DELETE_PROTECTED : A7682E_DELETE_FAILED;
        if (checked && !durable) modem->deletePending = false;
        unlockMutex(modem->controlMutex);
        if (!checked) LOG_E(TAG, "Cannot check conversation for pending work; retrying deletion");
        return false;
    }
    if (!durable) {
        const bool saved = deleteIntentPath(path, sizeof(path)) && a7682e_delete::save(path, number);
        lockMutex(modem->controlMutex);
        if (saved) modem->deleteDurable = true;
        modem->deleteStatus = saved ? A7682E_DELETE_WORKING : A7682E_DELETE_FAILED;
        unlockMutex(modem->controlMutex);
        if (!saved) LOG_E(TAG, "Could not save conversation deletion; will retry");
        return saved;
    }

    lockMutex(modem->fileMutex);
    const auto result = history.deleteOne(number);
    unlockMutex(modem->fileMutex);
    if (result == a7682e_history::History::DeleteResult::Removed) {
        lockMutex(modem->controlMutex);
        modem->deleteStatus = A7682E_DELETE_WORKING;
        unlockMutex(modem->controlMutex);
        return true;
    }
    const bool done = result == a7682e_history::History::DeleteResult::Done &&
                      deleteIntentPath(path, sizeof(path)) && a7682e_delete::clear(path);
    lockMutex(modem->controlMutex);
    modem->deleteStatus = done ? A7682E_DELETE_IDLE :
                          result == a7682e_history::History::DeleteResult::Protected ?
                          A7682E_DELETE_PROTECTED : A7682E_DELETE_FAILED;
    if (done) {
        modem->deletePending = false;
        modem->deleteDurable = false;
        modem->deleteNumber[0] = '\0';
    }
    unlockMutex(modem->controlMutex);
    if (!done && result != a7682e_history::History::DeleteResult::Protected)
        LOG_E(TAG, "Could not complete conversation deletion; will retry");
    return done;
}

void serviceSettings(ModemState* modem) {
    char first[a7682e_history::PATH_MAX_LENGTH + 32];
    char second[a7682e_history::PATH_MAX_LENGTH + 32];
    lockMutex(modem->controlMutex);
    const bool ready = modem->settingsReady;
    unlockMutex(modem->controlMutex);
    if (!ready) {
        a7682e_settings::Settings loaded;
        const auto result = smsSettingsPaths(first, second, sizeof(first)) ?
                            a7682e_settings::load(first, second, loaded) : a7682e_settings::LoadResult::Error;
        lockMutex(modem->controlMutex);
        if (result == a7682e_settings::LoadResult::Error) {
            modem->settingsFailed = true;
            unlockMutex(modem->controlMutex);
            LOG_E(TAG, "Cannot read SMS settings; notifications and automatic retries are paused");
            return;
        }
        modem->settings = loaded;
        modem->savedSettingsGeneration = loaded.generation;
        modem->settingsReady = true;
        modem->settingsFailed = false;
        unlockMutex(modem->controlMutex);
    }

    lockMutex(modem->controlMutex);
    const bool pending = modem->settingsPending;
    const uint32_t requestGeneration = modem->settingsRequestGeneration;
    auto settings = modem->settings;
    const auto savedGeneration = modem->savedSettingsGeneration;
    unlockMutex(modem->controlMutex);
    if (!pending) return;
    settings.generation = savedGeneration + (savedGeneration != ULLONG_MAX ? 1 : 0);
    const bool saved = savedGeneration != ULLONG_MAX && smsSettingsPaths(first, second, sizeof(first)) &&
                       a7682e_settings::save(first, second, settings);
    lockMutex(modem->controlMutex);
    if (saved) {
        modem->savedSettingsGeneration = settings.generation;
        if (requestGeneration == modem->settingsRequestGeneration) modem->settingsPending = false;
        modem->settingsFailed = false;
    } else {
        modem->settingsFailed = true;
        LOG_E(TAG, "Could not save SMS settings; will retry");
    }
    unlockMutex(modem->controlMutex);
}

struct PowerOperations {
    ModemState* modem;

    void lock() { lockMutex(modem->controlMutex); }
    void unlock() { unlockMutex(modem->controlMutex); }
    error_t establishOff() {
        error_t error = powerOffModem();
        if (error == ERROR_NONE) error = establishPowerOff();
        return error;
    }
    a7682e_power::LoadResult load(a7682e_power::Settings& saved) {
        char first[a7682e_history::PATH_MAX_LENGTH + 32];
        char second[a7682e_history::PATH_MAX_LENGTH + 32];
        return powerSettingsPaths(first, second, sizeof(first)) ?
               a7682e_power::load(first, second, saved) : a7682e_power::LoadResult::Error;
    }
    bool save(bool enabled, unsigned long long generation) {
        char first[a7682e_history::PATH_MAX_LENGTH + 32];
        char second[a7682e_history::PATH_MAX_LENGTH + 32];
        return powerSettingsPaths(first, second, sizeof(first)) &&
               a7682e_power::save(first, second, enabled, generation);
    }
    error_t powerOn() { return powerOnModem(); }
    error_t powerOff() { return powerOffModem(); }
    void reportBaselineFailure(error_t error) {
        LOG_E(TAG, "Cannot establish modem power-off state: %s", error_to_string(error));
    }
    void reportLoadFailure() { LOG_E(TAG, "Cannot read modem power setting; keeping modem off"); }
    void reportSaveFailure() { LOG_E(TAG, "Could not save modem power setting; will retry"); }
    void reportPowerFailure(bool desired, error_t error) {
        LOG_E(TAG, "Could not turn modem %s: %s", desired ? "on" : "off", error_to_string(error));
    }
};

void sendWorker(void* argument) {
    auto* modem = static_cast<ModemState*>(argument);
    QueuedSms sms {};
    bool hasPending = false; // xQueuePeek is not exported to external apps, so hold the in-flight message locally
    bool pendingSaved = false;
    uint32_t pendingId = 0;
    bool waitingToRetry = false;
    bool retrySubmission = false;
    bool resultPending = false;
    uint32_t replacementId = 0;
    uint8_t resultState = A7682E_MESSAGE_SENT;
    TickType_t retryAt = 0;
    TickType_t lastPoll = 0;
    bool hasPolled = false;
    TickType_t pollInterval = POLL_INTERVAL;
    size_t trimIndex = 0;
    bool trimRoundDeferred = false;
    bool trimRoundFailed = false;
    unsigned long long trimGeneration = ULLONG_MAX;
    PowerOperations powerOperations { modem };
    auto untilNextPoll = [&]() -> TickType_t {
        if (!hasPolled) return 0;
        const TickType_t elapsed = xTaskGetTickCount() - lastPoll;
        return elapsed >= pollInterval ? 0 : pollInterval - elapsed;
    };

    while (!modem->stopRequested.load()) {
        serviceSettings(modem);
        a7682e_power::service(*modem, powerOperations);
        lockMutex(modem->controlMutex);
        const bool settingsReady = modem->settingsReady;
        const bool retryEnabled = settingsReady && modem->settings.retry;
        const unsigned retention = modem->settings.retention;
        const bool settingsPending = modem->settingsPending;
        const auto settingsGeneration = modem->savedSettingsGeneration;
        pollInterval = pdMS_TO_TICKS(settingsReady ? modem->settings.pollSeconds * 1000 : 10000);
        unlockMutex(modem->controlMutex);
        if (!modem->historyReady.load()) {
            initHistory(modem);
        }
        if (modem->historyReady.load()) {
            lockMutex(modem->fileMutex);
            const bool recovered = history.recoverRefreshes();
            unlockMutex(modem->fileMutex);
            if (!recovered) modem->storageFailed.store(true);
        }
        const bool deleteProgress = modem->historyReady.load() && serviceDeletion(modem);
        lockMutex(modem->controlMutex);
        const bool deletePending = modem->deletePending || !modem->deleteLoaded;
        unlockMutex(modem->controlMutex);
        bool trimmed = false;
        if (!deletePending && settingsReady && !settingsPending && modem->historyReady.load() && retention < 200) {
            if (trimGeneration != settingsGeneration) {
                trimGeneration = settingsGeneration;
                trimIndex = 0;
                trimRoundDeferred = false;
                trimRoundFailed = false;
            }
            char number[A7682E_PHONE_NUMBER_MAX + 1];
            modem->retentionWorking.store(true);
            if (history.numberAt(trimIndex, number, sizeof(number))) {
                bool deferred = false;
                lockMutex(modem->fileMutex);
                const bool ok = history.trimOne(number, retention, trimmed, deferred);
                unlockMutex(modem->fileMutex);
                trimRoundFailed = trimRoundFailed || !ok;
                if (!ok) modem->retentionFailed.store(true);
                trimRoundDeferred = trimRoundDeferred || deferred;
                if (!ok) LOG_E(TAG, "Could not trim SMS history; will retry");
                if (!trimmed) ++trimIndex;
            } else {
                ++trimIndex;
            }
            if (trimIndex >= A7682E_HISTORY_CONVERSATIONS) {
                modem->retentionDeferred.store(trimRoundDeferred);
                modem->retentionFailed.store(trimRoundFailed);
                trimRoundDeferred = false;
                trimRoundFailed = false;
                trimIndex = 0;
                modem->retentionWorking.store(false);
            }
        } else {
            modem->retentionWorking.store(false);
            if (retention >= 200) {
                modem->retentionDeferred.store(false);
                modem->retentionFailed.store(false);
            }
        }
        handleOpenRequest();
        if (a7682e_power::radioAvailable(*modem) && untilNextPoll() == 0) {
            pollSignal(modem);
            if (!deletePending && modem->historyReady.load() && modem->powerRequested.load()) {
                pollInbox(modem);
            }
            lastPoll = xTaskGetTickCount();
            hasPolled = true;
        }
        if (modem->stopRequested.load()) {
            break;
        }

        if (hasPending && waitingToRetry && pendingSaved && !resultPending &&
            a7682e_send_policy::failWaitingSubmission(retrySubmission, settingsReady, retryEnabled)) {
            resultState = A7682E_MESSAGE_FAILED;
            resultPending = true;
            waitingToRetry = false;
            retrySubmission = false;
        }

        if (a7682e_power::pauseQueuedWork(*modem, resultPending)) {
            if (deleteProgress || trimmed || modem->retentionWorking.load()) continue;
            ulTaskNotifyTake(pdTRUE, POLL_INTERVAL);
            continue;
        }

        if (!hasPending) {
            if (xQueueReceive(modem->sendQueue, &sms, 0) != pdPASS) {
                if (deleteProgress || trimmed || modem->retentionWorking.load()) continue;
                const TickType_t wait = untilNextPoll();
                ulTaskNotifyTake(pdTRUE, wait < POLL_INTERVAL ? wait : POLL_INTERVAL);
                continue;
            }
            hasPending = true;
            pendingSaved = false;
            pendingId = 0;
            waitingToRetry = false;
            retrySubmission = false;
            resultPending = false;
            replacementId = 0;
            modem->inFlight.store(1);
        }

        // The conversation shows a message that is being sent, and keeps it when it can't be sent
        if (!pendingSaved && modem->historyReady.load()) {
            lockMutex(modem->fileMutex);
            bool found = false;
            const bool checked = pendingId == 0 || history.hasMessage(sms.number, pendingId, found);
            if (checked && found) pendingSaved = true;
            else if (checked) {
                pendingId = 0;
                pendingSaved = history.append(sms.number, sms.body, A7682E_MESSAGE_SENDING, 0, false,
                                              &pendingId, nullptr);
            }
            if (pendingId != 0) history.protectOutgoing(sms.number, pendingId);
            unlockMutex(modem->fileMutex);
            modem->storageFailed.store(!pendingSaved);
        }

        if (waitingToRetry) {
            if (retrySubmission && !settingsReady) {
                if (deleteProgress || trimmed || modem->retentionWorking.load()) continue;
                ulTaskNotifyTake(pdTRUE, POLL_INTERVAL);
                continue;
            }
            const TickType_t untilRetry = retryAt - xTaskGetTickCount();
            if (static_cast<int32_t>(untilRetry) > 0) {
                if (deleteProgress || trimmed || modem->retentionWorking.load()) continue;
                const TickType_t poll = a7682e_power::radioAvailable(*modem) ?
                                        untilNextPoll() : POLL_INTERVAL;
                const TickType_t wait = untilRetry < poll ? untilRetry : poll;
                ulTaskNotifyTake(pdTRUE, wait < POLL_INTERVAL ? wait : POLL_INTERVAL);
                continue;
            }
        }

        if (!pendingSaved) {
            modem->storageFailed.store(true);
            waitingToRetry = true;
            retrySubmission = false;
            retryAt = xTaskGetTickCount() + SEND_RETRY_DELAY;
            continue;
        }

        if (resultPending) {
            lockMutex(modem->fileMutex);
            bool missing = false;
            bool saved = false;
            if (replacementId != 0) {
                bool found = false;
                const bool checked = history.hasMessage(sms.number, replacementId, found);
                if (checked && found) saved = true;
                else if (checked) {
                    replacementId = 0;
                    missing = true;
                }
            } else {
                saved = history.setState(sms.number, pendingId, resultState, &missing);
            }
            if (!saved && missing) {
                saved = history.append(sms.number, sms.body, resultState, 0, false,
                                       &replacementId, nullptr);
                if (replacementId != 0) history.protectOutgoing(sms.number, replacementId);
            }
            if (saved) history.protectOutgoing(sms.number, 0);
            unlockMutex(modem->fileMutex);
            modem->storageFailed.store(!saved);
            if (!saved) {
                LOG_E(TAG, "Could not save SMS result; retrying storage only");
                waitingToRetry = true;
                retrySubmission = false;
                retryAt = xTaskGetTickCount() + SEND_RETRY_DELAY;
                continue;
            }
            hasPending = false;
            waitingToRetry = false;
            retrySubmission = false;
            resultPending = false;
            modem->inFlight.store(0);
            history.unprotectQueued(sms.number);
            modem->outstanding.fetch_sub(1);
            continue;
        }

        lockMutex(modem->controlMutex);
        const bool maySend = a7682e_power::radioAvailable(*modem);
        const bool mayRetry = !retrySubmission || (modem->settingsReady && modem->settings.retry);
        unlockMutex(modem->controlMutex);
        if (!maySend) continue;
        if (!mayRetry) {
            waitingToRetry = true;
            continue;
        }
        bool unknown = false;
        const error_t error = sendSmsNow(modem->uart, sms, unknown);
        modem->lastSendError.store(error);
        if (error != ERROR_NONE) modem->lastModemError.store(error);
        if (modem->stopRequested.load()) {
            break;
        }
        const auto outcome = a7682e_send_policy::outcome(error == ERROR_NONE, unknown, settingsReady, retryEnabled);
        if (outcome == a7682e_send_policy::Outcome::Sent || outcome == a7682e_send_policy::Outcome::Unknown) {
            resultState = outcome == a7682e_send_policy::Outcome::Unknown ? A7682E_MESSAGE_UNKNOWN : A7682E_MESSAGE_SENT;
            resultPending = true;
            waitingToRetry = false;
            retrySubmission = false;
            if (outcome == a7682e_send_policy::Outcome::Unknown)
                LOG_E(TAG, "SMS submission outcome unknown; not retrying: %s", error_to_string(error));
            else modem->sentMessages.fetch_add(1);
        } else if (outcome == a7682e_send_policy::Outcome::Failed) {
            LOG_E(TAG, "SMS send failed; automatic retry disabled: %s", error_to_string(error));
            resultState = A7682E_MESSAGE_FAILED;
            resultPending = true;
            waitingToRetry = false;
            retrySubmission = false;
        } else {
            LOG_E(TAG, "SMS send failed; keeping it queued for retry: %s", error_to_string(error));
            waitingToRetry = true;
            retrySubmission = true;
            retryAt = xTaskGetTickCount() + SEND_RETRY_DELAY;
        }
    }
    xSemaphoreGive(modem->workerStopped);
    // The stopper deletes this task; it must not run module code while the module unloads.
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }
}

error_t releasePins() {
    error_t result = ERROR_NONE;
    if (state.pwrkeyPin != nullptr) {
        result = gpio_descriptor_set_level(state.pwrkeyPin, false);
        if (result == ERROR_NONE) {
            result = gpio_descriptor_release(state.pwrkeyPin);
            if (result == ERROR_NONE) state.pwrkeyPin = nullptr;
        }
    }
    if (state.powerPin != nullptr) {
        const error_t powerError = gpio_descriptor_set_level(state.powerPin, false);
        if (result == ERROR_NONE) result = powerError;
        if (powerError == ERROR_NONE) {
            const error_t releaseError = gpio_descriptor_release(state.powerPin);
            if (result == ERROR_NONE) result = releaseError;
            if (releaseError == ERROR_NONE) state.powerPin = nullptr;
        }
    }
    if (result != ERROR_NONE) {
        LOG_E(TAG, "Failed to fully release modem power pins: %s", error_to_string(result));
    }
    return result;
}

void releaseSyncObjects() {
    if (state.sendQueue != nullptr) vQueueDelete(state.sendQueue);
    if (state.workerStopped != nullptr) vSemaphoreDelete(state.workerStopped);
    if (state.tableMutex != nullptr) vSemaphoreDelete(state.tableMutex);
    if (state.fileMutex != nullptr) vSemaphoreDelete(state.fileMutex);
    if (state.controlMutex != nullptr) vSemaphoreDelete(state.controlMutex);
    state.sendQueue = nullptr;
    state.workerStopped = nullptr;
    state.tableMutex = nullptr;
    state.fileMutex = nullptr;
    state.controlMutex = nullptr;
}

error_t powerOnModem() {
    if (state.powerPin == nullptr || state.pwrkeyPin == nullptr) {
        return ERROR_INVALID_STATE;
    }

    error_t error = gpio_descriptor_set_level(state.pwrkeyPin, false);
    if (error == ERROR_NONE) error = gpio_descriptor_set_level(state.powerPin, true);
    if (error != ERROR_NONE) {
        recoverFailedPowerOn();
        return error;
    }
    vTaskDelay(pdMS_TO_TICKS(100));
    error = gpio_descriptor_set_level(state.pwrkeyPin, true);
    if (error != ERROR_NONE) {
        recoverFailedPowerOn();
        return error;
    }
    // PWRKEY is a ~1 s pulse; holding it asserted keeps the modem from booting
    vTaskDelay(pdMS_TO_TICKS(1000));
    error = gpio_descriptor_set_level(state.pwrkeyPin, false);
    if (error != ERROR_NONE) {
        recoverFailedPowerOn();
        return error;
    }
    vTaskDelay(pdMS_TO_TICKS(4000));

    const UartConfig uartSettings {
        .baud_rate = UART_BAUD_RATE,
        .data_bits = UART_CONTROLLER_DATA_8_BITS,
        .parity = UART_CONTROLLER_PARITY_DISABLE,
        .stop_bits = UART_CONTROLLER_STOP_BITS_1,
    };
    error = uart_controller_set_config(state.uart, &uartSettings);
    if (error == ERROR_NONE) error = uart_controller_open(state.uart);
    if (error == ERROR_NONE) error = initializeModem(state.uart);
    if (error != ERROR_NONE) {
        if (uart_controller_is_open(state.uart)) {
            const error_t closeError = uart_controller_close(state.uart);
            if (closeError != ERROR_NONE) {
                LOG_E(TAG, "Failed to close modem UART after initialization failure: %s",
                      error_to_string(closeError));
            }
        }
        recoverFailedPowerOn();
        return error;
    }

    return ERROR_NONE;
}

error_t establishPowerOff() {
    if (state.powerPin == nullptr) {
        state.powerPin = gpio_descriptor_acquire(state.expander, MODEM_POWER_PIN,
                                                 GPIO_FLAG_DIRECTION_OUTPUT, GPIO_OWNER_GPIO);
    }
    if (state.pwrkeyPin == nullptr) {
        state.pwrkeyPin = gpio_descriptor_acquire(state.expander, MODEM_PWRKEY_PIN,
                                                  GPIO_FLAG_DIRECTION_OUTPUT, GPIO_OWNER_GPIO);
    }
    if (state.powerPin == nullptr || state.pwrkeyPin == nullptr) {
        return ERROR_RESOURCE;
    }
    return powerOffModem();
}

error_t powerOffModem() {
    error_t result = ERROR_NONE;
    if (state.pwrkeyPin != nullptr) {
        result = gpio_descriptor_set_level(state.pwrkeyPin, false);
    }
    if (state.powerPin != nullptr) {
        const error_t error = gpio_descriptor_set_level(state.powerPin, false);
        if (result == ERROR_NONE) result = error;
    }
    state.signal.store(A7682E_SIGNAL_UNAVAILABLE);
    state.sim.store(A7682E_SIM_UNAVAILABLE);
    state.circuitRegistration.store(-1);
    state.epsRegistration.store(-1);
    state.diagnosticsValid.store(false);
    if (state.uart != nullptr && uart_controller_is_open(state.uart)) {
        const error_t error = uart_controller_close(state.uart);
        if (result == ERROR_NONE) result = error;
    }
    return result;
}

error_t startModem(Device* device) {
    state.stopRequested.store(false);
    state.initialized.store(false);
    state.signal.store(A7682E_SIGNAL_UNAVAILABLE);
    state.sim.store(A7682E_SIM_UNAVAILABLE);
    state.circuitRegistration.store(-1);
    state.epsRegistration.store(-1);
    state.diagnosticsValid.store(false);
    state.lastModemError.store(ERROR_NONE);
    state.retentionWorking.store(false);
    state.retentionDeferred.store(false);
    state.retentionFailed.store(false);
    state.powerSettingReady.store(false);
    state.powerRequested.store(false);
    state.powerOn.store(false);
    state.powerChanging.store(false);
    state.powerSettingPending.store(false);
    state.powerSettingFailed.store(false);
    state.powerError.store(ERROR_NONE);
    state.powerRequestGeneration = 0;
    state.savedPowerGeneration = 0;
    state.powerBaselineReady = false;
    state.settings = {};
    state.settingsReady = false;
    state.settingsPending = false;
    state.settingsFailed = false;
    state.settingsRequestGeneration = 0;
    state.savedSettingsGeneration = 0;
    state.deleteStatus = A7682E_DELETE_LOADING;
    state.deleteLoaded = false;
    state.deletePending = false;
    state.deleteDurable = false;
    state.deleteNumber[0] = '\0';
    device_set_driver_data(device, &state);
    state.uart = device_get_parent(device);
    if (state.uart == nullptr || device_get_type(state.uart) != &UART_CONTROLLER_TYPE) {
        return ERROR_INVALID_STATE;
    }
    state.sendQueue = xQueueCreate(A7682E_SEND_QUEUE_CAPACITY, sizeof(QueuedSms));
    state.workerStopped = xSemaphoreCreateBinary();
    state.tableMutex = xSemaphoreCreateMutex();
    state.fileMutex = xSemaphoreCreateMutex();
    state.controlMutex = xSemaphoreCreateMutex();
    if (state.sendQueue == nullptr || state.workerStopped == nullptr ||
        state.tableMutex == nullptr || state.fileMutex == nullptr || state.controlMutex == nullptr) {
        releaseSyncObjects();
        return ERROR_OUT_OF_MEMORY;
    }
    history.setLocks({ state.tableMutex, lockMutex, unlockMutex });
    history.clearQueuedProtection();
    history.protectOutgoing("", 0);
    state.historyReady.store(false);
    state.storageFailed.store(false);
    state.outstanding.store(0);
    state.inFlight.store(0);
    nextInboxSlot = 1;
    pendingFinish = PendingFinish {};
    state.openRequest.store(0);

    if (xTaskCreate(sendWorker, "a7682e-send", 8192, &state, 5, &state.worker) != pdPASS) {
        releaseSyncObjects();
        state.worker = nullptr;
        return ERROR_OUT_OF_MEMORY;
    }

    state.initialized.store(true);
    return ERROR_NONE;
}

error_t stopModem(Device*) {
    state.initialized.store(false);
    state.signal.store(A7682E_SIGNAL_UNAVAILABLE);
    if (state.worker != nullptr) {
        state.stopRequested.store(true);
        xTaskNotifyGive(state.worker);
        if (xSemaphoreTake(state.workerStopped, pdMS_TO_TICKS(130000)) != pdPASS) {
            return ERROR_TIMEOUT;
        }
        vTaskDelete(state.worker);
        state.worker = nullptr;
        // The notifications call into this module, so they must be gone before it can be unloaded
        dismissNotifications();
    }
    state.historyReady.store(false);

    const error_t pinError = powerOffModem();
    if (pinError != ERROR_NONE) return pinError;
    const error_t releaseError = releasePins();
    if (releaseError != ERROR_NONE) return releaseError;
    state.powerOn.store(false);
    releaseSyncObjects();
    state.uart = nullptr;
    return pinError;
}

Driver modemDriver {
    .name = "A7682E",
    .compatible = modemCompatible,
    .start_device = startModem,
    .stop_device = stopModem,
    .probe = nullptr,
    .api = &A7682E_API,
    .device_type = &A7682E_DEVICE_TYPE,
    .internal = nullptr,
};

Driver* moduleDrivers[] = { nullptr };
bool driverRegistered = false;

// device_is_added() dereferences device->internal, which is null until constructed
// (and again after destruct), e.g. when the module started without creating devices.
bool isAdded(const Device* device) {
    return device_is_constructed(device) && device_is_added(device);
}

error_t createDynamicDevice(Device* device, const char* name, void* config,
                            Device* parent, Driver* driver) {
    device->address = 0;
    device->name = name;
    device->config = config;
    device->parent = nullptr;
    device->flags = DEVICE_FLAG_DYNAMIC;
    device->internal = nullptr;

    error_t error = device_construct(device);
    if (error != ERROR_NONE) return error;
    device_set_parent(device, parent);
    device_set_driver(device, driver);
    error = device_add(device);
    if (error == ERROR_NONE) error = device_start(device);
    if (error != ERROR_NONE) {
        if (device_is_added(device)) device_remove(device);
        device_destruct(device);
    }
    return error;
}

error_t startModule() {
    if (!isTDeckMaxFirmware()) {
        LOG_I(TAG, "Not loading modem hardware on this firmware");
        return ERROR_NONE;
    }

    error_t error = device_get_by_name("/", &rootDevice);
    if (error != ERROR_NONE) {
        LOG_E(TAG, "Root device is unavailable: %s", error_to_string(error));
        return error;
    }
    error = device_get_by_name("gpio0", &gpioController);
    if (error != ERROR_NONE) {
        device_put(rootDevice);
        rootDevice = nullptr;
        LOG_E(TAG, "GPIO controller is unavailable: %s", error_to_string(error));
        return error;
    }
    error = device_get_first_by_compatible("xlsemi,xl9555", &state.expander);
    if (error != ERROR_NONE) {
        device_put(gpioController);
        device_put(rootDevice);
        gpioController = nullptr;
        rootDevice = nullptr;
        LOG_E(TAG, "T-Deck Max IO expander is unavailable: %s", error_to_string(error));
        return error;
    }

    uartConfig = Esp32UartConfig {
        .port = UART_NUM_1,
        .pin_tx = { gpioController, MODEM_TX_PIN, GPIO_FLAG_NONE },
        .pin_rx = { gpioController, MODEM_RX_PIN, GPIO_FLAG_NONE },
        .pin_cts = { nullptr, 0, GPIO_FLAG_NONE },
        .pin_rts = { nullptr, 0, GPIO_FLAG_NONE },
    };
    Driver* uartDriver = driver_find_compatible("espressif,esp32-uart");
    if (uartDriver == nullptr) {
        error = ERROR_NOT_FOUND;
    } else {
        error = createDynamicDevice(&uartDevice, "a7682e-uart", &uartConfig,
                                    rootDevice, uartDriver);
    }

    if (error == ERROR_NONE) {
        // The kernel only registers module->drivers after start() returns, which is too late
        // for the modem device created here, so the driver is registered manually.
        if (driver_construct_add(&modemDriver) != ERROR_NONE) {
            error = ERROR_RESOURCE;
        } else {
            driverRegistered = true;
            error = createDynamicDevice(&modemDevice, "a7682e", nullptr,
                                        &uartDevice, &modemDriver);
        }
    }

    if (error != ERROR_NONE) {
        LOG_E(TAG, "Failed to start modem device: %s", error_to_string(error));
        if (isAdded(&modemDevice)) {
            if (device_is_ready(&modemDevice)) device_stop(&modemDevice);
            device_remove(&modemDevice);
            device_destruct(&modemDevice);
        }
        if (isAdded(&uartDevice)) {
            if (device_is_ready(&uartDevice)) device_stop(&uartDevice);
            device_remove(&uartDevice);
            device_destruct(&uartDevice);
        }
        if (driverRegistered) {
            driver_remove_destruct(&modemDriver);
            driverRegistered = false;
        }
        device_put(state.expander);
        device_put(gpioController);
        device_put(rootDevice);
        state.expander = nullptr;
        gpioController = nullptr;
        rootDevice = nullptr;
    }
    return error;
}

error_t stopModule() {
    error_t error = ERROR_NONE;
    if (isAdded(&modemDevice)) {
        if (device_is_ready(&modemDevice)) error = device_stop(&modemDevice);
        if (error == ERROR_NONE) error = device_remove(&modemDevice);
        if (error == ERROR_NONE) error = device_destruct(&modemDevice);
    }
    if (error == ERROR_NONE && isAdded(&uartDevice)) {
        if (device_is_ready(&uartDevice)) error = device_stop(&uartDevice);
        if (error == ERROR_NONE) error = device_remove(&uartDevice);
        if (error == ERROR_NONE) error = device_destruct(&uartDevice);
    }
    if (error != ERROR_NONE) {
        LOG_E(TAG, "Failed to stop modem cleanly: %s", error_to_string(error));
        return error;
    }
    if (driverRegistered) {
        error = driver_remove_destruct(&modemDriver);
        if (error != ERROR_NONE) {
            LOG_E(TAG, "Failed to unregister modem driver: %s", error_to_string(error));
            return error;
        }
        driverRegistered = false;
    }
    if (state.expander != nullptr) device_put(state.expander);
    if (gpioController != nullptr) device_put(gpioController);
    if (rootDevice != nullptr) device_put(rootDevice);
    state.expander = nullptr;
    gpioController = nullptr;
    rootDevice = nullptr;
    return ERROR_NONE;
}

const ModuleSymbol moduleSymbols[] = {
    DEFINE_MODULE_SYMBOL(A7682E_DEVICE_TYPE),
    DEFINE_MODULE_SYMBOL(A7682E_API),
    DEFINE_MODULE_SYMBOL(a7682e_get_status),
    DEFINE_MODULE_SYMBOL(a7682e_send_sms),
    DEFINE_MODULE_SYMBOL(a7682e_get_conversations),
    DEFINE_MODULE_SYMBOL(a7682e_get_messages),
    DEFINE_MODULE_SYMBOL(a7682e_mark_read),
    DEFINE_MODULE_SYMBOL(a7682e_set_power),
    DEFINE_MODULE_SYMBOL(a7682e_set_settings),
    DEFINE_MODULE_SYMBOL(a7682e_delete_conversation),
    MODULE_SYMBOL_TERMINATOR,
};

} // namespace

extern "C" {

const DeviceType A7682E_DEVICE_TYPE { .name = "a7682e" };
const A7682eApi A7682E_API {
    .get_status = a7682e_get_status,
    .send_sms = a7682e_send_sms,
    .get_conversations = a7682e_get_conversations,
    .get_messages = a7682e_get_messages,
    .mark_read = a7682e_mark_read,
    .set_power = a7682e_set_power,
    .set_settings = a7682e_set_settings,
    .delete_conversation = a7682e_delete_conversation,
};

error_t a7682e_get_status(Device* device, A7682eStatus* outStatus) {
    if (device == nullptr || outStatus == nullptr ||
        device_get_type(device) != &A7682E_DEVICE_TYPE) {
        return ERROR_INVALID_ARGUMENT;
    }
    auto* modem = static_cast<ModemState*>(device_get_driver_data(device));
    if (modem == nullptr || !modem->initialized.load()) {
        return ERROR_INVALID_STATE;
    }
    outStatus->initialized = true;
    outStatus->queued_messages = modem->outstanding.load();
    outStatus->sent_messages = modem->sentMessages.load();
    outStatus->last_send_error = modem->lastSendError.load();
    outStatus->signal = modem->signal.load();
    outStatus->history_ready = modem->historyReady.load();
    outStatus->storage_failed = modem->storageFailed.load();
    outStatus->history_revision = history.revision();
    outStatus->power_setting_ready = modem->powerSettingReady.load();
    outStatus->power_requested = modem->powerRequested.load();
    outStatus->power_on = modem->powerOn.load();
    outStatus->power_changing = modem->powerChanging.load();
    outStatus->power_setting_pending = modem->powerSettingPending.load();
    outStatus->power_setting_failed = modem->powerSettingFailed.load();
    outStatus->power_error = modem->powerError.load();
    lockMutex(modem->controlMutex);
    outStatus->settings.notification = static_cast<A7682eNotificationMode>(modem->settings.notification);
    outStatus->settings.poll_seconds = static_cast<uint16_t>(modem->settings.pollSeconds);
    outStatus->settings.retention = static_cast<uint16_t>(modem->settings.retention);
    outStatus->settings.retry = modem->settings.retry;
    outStatus->settings_ready = modem->settingsReady;
    outStatus->settings_pending = modem->settingsPending;
    outStatus->settings_failed = modem->settingsFailed;
    outStatus->deletion = modem->deleteStatus;
    outStatus->deletion_ready = modem->deleteLoaded;
    outStatus->deletion_pending = modem->deletePending;
    const unsigned pollSeconds = modem->settingsReady ? modem->settings.pollSeconds : 10;
    unlockMutex(modem->controlMutex);
    outStatus->retention_working = modem->retentionWorking.load();
    outStatus->retention_deferred = modem->retentionDeferred.load();
    outStatus->retention_failed = modem->retentionFailed.load();
    outStatus->sim = modem->sim.load();
    outStatus->circuit_registration = modem->circuitRegistration.load();
    outStatus->eps_registration = modem->epsRegistration.load();
    outStatus->diagnostics_stale = !modem->diagnosticsValid.load() ||
        xTaskGetTickCount() - modem->diagnosticsTick.load() > pdMS_TO_TICKS(pollSeconds * 2000);
    outStatus->last_modem_error = modem->lastModemError.load();
    return ERROR_NONE;
}

error_t a7682e_get_conversations(Device* device, A7682eConversation* outConversations,
                                 size_t capacity, size_t* outCount) {
    if (device == nullptr || outConversations == nullptr || outCount == nullptr ||
        device_get_type(device) != &A7682E_DEVICE_TYPE) {
        return ERROR_INVALID_ARGUMENT;
    }
    auto* modem = static_cast<ModemState*>(device_get_driver_data(device));
    if (modem == nullptr || !modem->initialized.load()) return ERROR_INVALID_STATE;
    history.conversations(outConversations, capacity, outCount);
    return ERROR_NONE;
}

error_t a7682e_get_messages(Device* device, const char* phoneNumber, A7682eMessage* outMessages,
                            size_t capacity, size_t* outCount) {
    if (device == nullptr || phoneNumber == nullptr || outMessages == nullptr || outCount == nullptr ||
        strlen(phoneNumber) > A7682E_PHONE_NUMBER_MAX || device_get_type(device) != &A7682E_DEVICE_TYPE) {
        return ERROR_INVALID_ARGUMENT;
    }
    auto* modem = static_cast<ModemState*>(device_get_driver_data(device));
    if (modem == nullptr || !modem->initialized.load() || !modem->historyReady.load()) {
        return ERROR_INVALID_STATE;
    }
    lockMutex(modem->fileMutex);
    const bool read = history.messages(phoneNumber, outMessages, capacity, outCount);
    unlockMutex(modem->fileMutex);
    return read ? ERROR_NONE : ERROR_RESOURCE;
}

error_t a7682e_mark_read(Device* device, const char* phoneNumber) {
    if (device == nullptr || phoneNumber == nullptr || strlen(phoneNumber) > A7682E_PHONE_NUMBER_MAX ||
        device_get_type(device) != &A7682E_DEVICE_TYPE) {
        return ERROR_INVALID_ARGUMENT;
    }
    auto* modem = static_cast<ModemState*>(device_get_driver_data(device));
    if (modem == nullptr || !modem->initialized.load() || !modem->historyReady.load()) {
        return ERROR_INVALID_STATE;
    }
    lockMutex(modem->fileMutex);
    const bool marked = history.markRead(phoneNumber);
    unlockMutex(modem->fileMutex);
    return marked ? ERROR_NONE : ERROR_RESOURCE;
}

error_t a7682e_send_sms(Device* device, const char* phoneNumber, const char* message) {
    if (device == nullptr || device_get_type(device) != &A7682E_DEVICE_TYPE ||
        !validNumber(phoneNumber) || message == nullptr || message[0] == '\0') {
        return ERROR_INVALID_ARGUMENT;
    }
    const size_t messageLength = strlen(message);
    if (messageLength > A7682E_MESSAGE_MAX) return ERROR_OUT_OF_RANGE;
    for (size_t i = 0; i < messageLength; ++i) {
        if (!isSingleSeptetAscii(static_cast<unsigned char>(message[i]))) {
            return ERROR_INVALID_ARGUMENT;
        }
    }

    auto* modem = static_cast<ModemState*>(device_get_driver_data(device));
    if (modem == nullptr || !modem->initialized.load()) return ERROR_INVALID_STATE;

    QueuedSms sms {};
    memcpy(sms.number, phoneNumber, strlen(phoneNumber) + 1);
    memcpy(sms.body, message, messageLength + 1);
    lockMutex(modem->controlMutex);
    if (!modem->powerSettingReady.load() || !a7682e_power::radioAvailable(*modem)) {
        unlockMutex(modem->controlMutex);
        return ERROR_INVALID_STATE;
    }
    if (!modem->deleteLoaded ||
        (modem->deletePending && std::strcmp(modem->deleteNumber, sms.number) == 0)) {
        unlockMutex(modem->controlMutex);
        return ERROR_INVALID_STATE;
    }
    uint8_t count = modem->outstanding.load();
    do {
        if (count >= A7682E_SEND_QUEUE_CAPACITY) {
            unlockMutex(modem->controlMutex);
            return ERROR_RESOURCE;
        }
    } while (!modem->outstanding.compare_exchange_weak(count, static_cast<uint8_t>(count + 1)));
    if (!history.protectQueued(sms.number)) {
        modem->outstanding.fetch_sub(1);
        unlockMutex(modem->controlMutex);
        return ERROR_RESOURCE;
    }
    if (xQueueSend(modem->sendQueue, &sms, 0) != pdPASS) {
        history.unprotectQueued(sms.number);
        modem->outstanding.fetch_sub(1);
        unlockMutex(modem->controlMutex);
        return ERROR_RESOURCE;
    }
    unlockMutex(modem->controlMutex);
    if (modem->worker != nullptr) {
        xTaskNotifyGive(modem->worker);
    }
    return ERROR_NONE;
}

error_t a7682e_set_power(Device* device, bool enabled) {
    if (device == nullptr || device_get_type(device) != &A7682E_DEVICE_TYPE) {
        return ERROR_INVALID_ARGUMENT;
    }
    auto* modem = static_cast<ModemState*>(device_get_driver_data(device));
    if (modem == nullptr || !modem->initialized.load()) return ERROR_INVALID_STATE;
    lockMutex(modem->controlMutex);
    if (!a7682e_power::request(*modem, enabled)) {
        unlockMutex(modem->controlMutex);
        return ERROR_INVALID_STATE;
    }
    unlockMutex(modem->controlMutex);
    if (modem->worker != nullptr) xTaskNotifyGive(modem->worker);
    return ERROR_NONE;
}

error_t a7682e_set_settings(Device* device, const A7682eSettings* settings) {
    if (device == nullptr || device_get_type(device) != &A7682E_DEVICE_TYPE || settings == nullptr ||
        settings->notification < A7682E_NOTIFICATION_FULL || settings->notification > A7682E_NOTIFICATION_OFF ||
        (settings->poll_seconds != 10 && settings->poll_seconds != 30 &&
         settings->poll_seconds != 60 && settings->poll_seconds != 120) ||
        (settings->retention != 50 && settings->retention != 100 && settings->retention != 200))
        return ERROR_INVALID_ARGUMENT;
    auto* modem = static_cast<ModemState*>(device_get_driver_data(device));
    if (modem == nullptr || !modem->initialized.load()) return ERROR_INVALID_STATE;
    lockMutex(modem->controlMutex);
    if (!modem->settingsReady) {
        unlockMutex(modem->controlMutex);
        return ERROR_INVALID_STATE;
    }
    modem->settings.notification = static_cast<unsigned>(settings->notification);
    modem->settings.pollSeconds = settings->poll_seconds;
    modem->settings.retention = settings->retention;
    modem->settings.retry = settings->retry;
    ++modem->settingsRequestGeneration;
    modem->settingsPending = true;
    unlockMutex(modem->controlMutex);
    if (modem->worker != nullptr) xTaskNotifyGive(modem->worker);
    return ERROR_NONE;
}

error_t a7682e_delete_conversation(Device* device, const char* number) {
    if (device == nullptr || device_get_type(device) != &A7682E_DEVICE_TYPE ||
        number == nullptr || !a7682e_delete::validNumber(number)) return ERROR_INVALID_ARGUMENT;
    auto* modem = static_cast<ModemState*>(device_get_driver_data(device));
    if (modem == nullptr || !modem->initialized.load() || !modem->historyReady.load()) return ERROR_INVALID_STATE;
    lockMutex(modem->controlMutex);
    if (!modem->deleteLoaded || modem->deletePending) {
        unlockMutex(modem->controlMutex);
        return ERROR_INVALID_STATE;
    }
    snprintf(modem->deleteNumber, sizeof(modem->deleteNumber), "%s", number);
    modem->deletePending = true;
    modem->deleteDurable = false;
    modem->deleteStatus = A7682E_DELETE_WORKING;
    unlockMutex(modem->controlMutex);
    if (modem->worker != nullptr) xTaskNotifyGive(modem->worker);
    return ERROR_NONE;
}

Module a7682e_module {
    .name = "a7682e",
    .start = startModule,
    .stop = stopModule,
    .drivers = moduleDrivers,
    .symbols = moduleSymbols,
    .internal = nullptr,
};

#define ENTRY_NAME_INNER(name) #name
#define ENTRY_NAME(name) ENTRY_NAME_INNER(name)
Module* module_main(int, char*[]) __asm__(ENTRY_NAME(main));

Module* module_main(int, char*[]) {
    return &a7682e_module;
}

}
