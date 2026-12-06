#include "TransitApi.h"

#include <json/reader.h>
#ifdef ESP_PLATFORM
#include <esp_http_client.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <sdkconfig.h>
#if CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
#include <esp_crt_bundle.h>
#endif
#else
#include <http/client.h>
#include <tactility/log.h>
#endif

#include <chrono>
#include <climits>
#include <cstdio>
#include <cstring>
#include <utility>

namespace {

constexpr size_t MAX_RESPONSE = 96 * 1024;
constexpr size_t MAX_STOPS = 25;
constexpr size_t MAX_CONNECTIONS = 25;
constexpr size_t MAX_CONNECTION_DETAILS = 64;
#ifdef ESP_PLATFORM
constexpr int64_t FETCH_TIMEOUT_US = 20 * 1000 * 1000;
using FetchDeadline = int64_t;

FetchDeadline fetchDeadline() {
    return esp_timer_get_time() + FETCH_TIMEOUT_US;
}

bool fetchTimedOut(FetchDeadline deadline) {
    return esp_timer_get_time() >= deadline;
}
#else
constexpr auto FETCH_TIMEOUT = std::chrono::seconds(20);
using FetchClock = std::chrono::steady_clock;
using FetchDeadline = FetchClock::time_point;

FetchDeadline fetchDeadline() {
    return FetchClock::now() + FETCH_TIMEOUT;
}

bool fetchTimedOut(FetchDeadline deadline) {
    return FetchClock::now() >= deadline;
}
#endif

bool fetchShouldStop(FetchDeadline deadline, TransitFetchStopCheck shouldStop, void* stopUserData) {
    return (shouldStop && shouldStop(stopUserData)) || fetchTimedOut(deadline);
}

std::string encode(const std::string& value) {
    static const char hex[] = "0123456789ABCDEF";
    std::string encoded;
    for (unsigned char c : value) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            encoded += static_cast<char>(c);
        } else {
            encoded += '%';
            encoded += hex[c >> 4];
            encoded += hex[c & 15];
        }
    }
    return encoded;
}

struct StringChunks {
    std::string* output;
    bool terminated = false;
};

void appendStringChunk(void* context, const char* data, size_t size) {
    auto& chunks = *static_cast<StringChunks*>(context);
    if (chunks.terminated) return;

    const char* nul = static_cast<const char*>(memchr(data, '\0', size));
    size_t length = nul ? static_cast<size_t>(nul - data) : size;
    chunks.output->append(data, length);
    chunks.terminated = nul != nullptr;
}

bool readString(JsonReader* reader, std::string& output) {
    if (json_reader_peek(reader) != JSON_TYPE_STRING) return false;

    output.clear();
    StringChunks chunks {&output};
    return json_reader_read_string_chunks(reader, appendStringChunk, &chunks);
}

bool keyEquals(const char* key, size_t keyLength, const char* expected) {
    return json_key_equals(key, keyLength, expected);
}

struct TransitLeg {
    std::string line;
    std::string type;
    std::string direction;
    std::string departure;
    std::string fromStop;
    std::string fromPlatform;
    std::string arrival;
    std::string toStop;
    std::string toPlatform;
    bool valid = true;
};

struct TransitTransfer {
    std::string stop;
    std::string platform;
    std::string arrival;
    std::string fromLine;
    std::string boardStop;
    std::string boardPlatform;
    std::string departure;
    std::string toLine;
    std::string toDirection;
    std::string walk;
    std::string wait;
    bool valid = true;
};

struct TransitConnectionFields {
    std::string date;
    std::string departure;
    std::string arrival;
    std::string duration;
    int32_t changes = 0;
    std::vector<TransitLeg> legs;
    std::vector<TransitTransfer> transfers;
    bool legsValid = false;
    bool legsTruncated = false;
    bool transfersTruncated = false;
};

bool readStringField(JsonReader* reader, std::string& output) {
    if (readString(reader, output)) return true;
    return json_reader_skip(reader);
}

bool parseLegs(JsonReader* reader, TransitConnectionFields& fields) {
    if (json_reader_peek(reader) != JSON_TYPE_ARRAY) return json_reader_skip(reader);
    if (!json_reader_enter_array(reader)) return false;

    const char* key;
    size_t keyLength;
    while (json_reader_next_item(reader)) {
        if (fields.legs.size() == MAX_CONNECTION_DETAILS) {
            fields.legsTruncated = true;
            json_reader_skip(reader);
            continue;
        }
        if (json_reader_peek(reader) != JSON_TYPE_OBJECT) {
            json_reader_skip(reader);
            TransitLeg invalidLeg;
            invalidLeg.valid = false;
            fields.legs.push_back(std::move(invalidLeg));
            continue;
        }

        TransitLeg leg;
        if (!json_reader_enter_object(reader)) return false;
        bool lineSeen = false;
        bool typeSeen = false;
        bool directionSeen = false;
        bool departureSeen = false;
        bool fromStopSeen = false;
        bool fromPlatformSeen = false;
        bool arrivalSeen = false;
        bool toStopSeen = false;
        bool toPlatformSeen = false;
        while (json_reader_next_key(reader, &key, &keyLength)) {
            if (!lineSeen && keyEquals(key, keyLength, "line")) {
                lineSeen = true;
                readStringField(reader, leg.line);
            } else if (!typeSeen && keyEquals(key, keyLength, "type")) {
                typeSeen = true;
                readStringField(reader, leg.type);
            } else if (!directionSeen && keyEquals(key, keyLength, "direction")) {
                directionSeen = true;
                readStringField(reader, leg.direction);
            } else if (!departureSeen && keyEquals(key, keyLength, "dep")) {
                departureSeen = true;
                readStringField(reader, leg.departure);
            } else if (!fromStopSeen && keyEquals(key, keyLength, "from_stop")) {
                fromStopSeen = true;
                readStringField(reader, leg.fromStop);
            } else if (!fromPlatformSeen && keyEquals(key, keyLength, "from_platform")) {
                fromPlatformSeen = true;
                readStringField(reader, leg.fromPlatform);
            } else if (!arrivalSeen && keyEquals(key, keyLength, "arr")) {
                arrivalSeen = true;
                readStringField(reader, leg.arrival);
            } else if (!toStopSeen && keyEquals(key, keyLength, "to_stop")) {
                toStopSeen = true;
                readStringField(reader, leg.toStop);
            } else if (!toPlatformSeen && keyEquals(key, keyLength, "to_platform")) {
                toPlatformSeen = true;
                readStringField(reader, leg.toPlatform);
            }
        }
        fields.legs.push_back(std::move(leg));
    }
    fields.legsValid = !fields.legs.empty();
    return json_reader_get_error(reader) == JSON_ERROR_NONE;
}

bool parseTransfers(JsonReader* reader, TransitConnectionFields& fields) {
    if (json_reader_peek(reader) != JSON_TYPE_ARRAY) return json_reader_skip(reader);
    if (!json_reader_enter_array(reader)) return false;

    const char* key;
    size_t keyLength;
    while (json_reader_next_item(reader)) {
        if (fields.transfers.size() == MAX_CONNECTION_DETAILS) {
            fields.transfersTruncated = true;
            json_reader_skip(reader);
            continue;
        }
        if (json_reader_peek(reader) != JSON_TYPE_OBJECT) {
            json_reader_skip(reader);
            TransitTransfer invalidTransfer;
            invalidTransfer.valid = false;
            fields.transfers.push_back(std::move(invalidTransfer));
            continue;
        }

        TransitTransfer transfer;
        if (!json_reader_enter_object(reader)) return false;
        bool stopSeen = false;
        bool platformSeen = false;
        bool arrivalSeen = false;
        bool fromLineSeen = false;
        bool boardStopSeen = false;
        bool boardPlatformSeen = false;
        bool departureSeen = false;
        bool toLineSeen = false;
        bool toDirectionSeen = false;
        bool walkSeen = false;
        bool waitSeen = false;
        while (json_reader_next_key(reader, &key, &keyLength)) {
            if (!stopSeen && keyEquals(key, keyLength, "stop")) {
                stopSeen = true;
                readStringField(reader, transfer.stop);
            } else if (!platformSeen && keyEquals(key, keyLength, "platform")) {
                platformSeen = true;
                readStringField(reader, transfer.platform);
            } else if (!arrivalSeen && keyEquals(key, keyLength, "arrival")) {
                arrivalSeen = true;
                readStringField(reader, transfer.arrival);
            } else if (!fromLineSeen && keyEquals(key, keyLength, "from_line")) {
                fromLineSeen = true;
                readStringField(reader, transfer.fromLine);
            } else if (!boardStopSeen && keyEquals(key, keyLength, "board_stop")) {
                boardStopSeen = true;
                readStringField(reader, transfer.boardStop);
            } else if (!boardPlatformSeen && keyEquals(key, keyLength, "board_platform")) {
                boardPlatformSeen = true;
                readStringField(reader, transfer.boardPlatform);
            } else if (!departureSeen && keyEquals(key, keyLength, "departure")) {
                departureSeen = true;
                readStringField(reader, transfer.departure);
            } else if (!toLineSeen && keyEquals(key, keyLength, "to_line")) {
                toLineSeen = true;
                readStringField(reader, transfer.toLine);
            } else if (!toDirectionSeen && keyEquals(key, keyLength, "to_direction")) {
                toDirectionSeen = true;
                readStringField(reader, transfer.toDirection);
            } else if (!walkSeen && keyEquals(key, keyLength, "walk")) {
                walkSeen = true;
                readStringField(reader, transfer.walk);
            } else if (!waitSeen && keyEquals(key, keyLength, "wait")) {
                waitSeen = true;
                readStringField(reader, transfer.wait);
            }
        }
        fields.transfers.push_back(std::move(transfer));
    }
    return json_reader_get_error(reader) == JSON_ERROR_NONE;
}

bool parseConnection(JsonReader* reader, TransitConnectionFields& fields) {
    if (json_reader_peek(reader) != JSON_TYPE_OBJECT) {
        json_reader_skip(reader);
        return false;
    }
    if (!json_reader_enter_object(reader)) return false;

    const char* key;
    size_t keyLength;
    bool dateSeen = false;
    bool departureSeen = false;
    bool arrivalSeen = false;
    bool durationSeen = false;
    bool changesSeen = false;
    bool legsSeen = false;
    bool transfersSeen = false;
    while (json_reader_next_key(reader, &key, &keyLength)) {
        if (!dateSeen && keyEquals(key, keyLength, "date")) {
            dateSeen = true;
            readStringField(reader, fields.date);
        } else if (!departureSeen && keyEquals(key, keyLength, "departure")) {
            departureSeen = true;
            readStringField(reader, fields.departure);
        } else if (!arrivalSeen && keyEquals(key, keyLength, "arrival")) {
            arrivalSeen = true;
            readStringField(reader, fields.arrival);
        } else if (!durationSeen && keyEquals(key, keyLength, "duration")) {
            durationSeen = true;
            readStringField(reader, fields.duration);
        } else if (!changesSeen && keyEquals(key, keyLength, "changes")) {
            changesSeen = true;
            if (json_reader_peek(reader) == JSON_TYPE_NUMBER) {
                double value = 0;
                if (json_reader_read_double(reader, &value) &&
                    value >= INT_MIN && value <= INT_MAX) {
                    fields.changes = static_cast<int32_t>(value);
                }
            } else {
                json_reader_skip(reader);
            }
        } else if (!legsSeen && keyEquals(key, keyLength, "legs")) {
            legsSeen = true;
            parseLegs(reader, fields);
        } else if (!transfersSeen && keyEquals(key, keyLength, "transfers")) {
            transfersSeen = true;
            parseTransfers(reader, fields);
        }
    }
    return json_reader_get_error(reader) == JSON_ERROR_NONE;
}

const char* text(const std::string& value, const char* fallback = "?") {
    return value.empty() ? fallback : value.c_str();
}

void optional(std::string& output, const std::string& value, const char* prefix) {
    if (!value.empty()) {
        output += prefix;
        output += value;
    }
}

void optionalNonzeroNumber(std::string& output, int32_t value, const char* prefix) {
    if (value != 0) {
        output += prefix;
        output += std::to_string(value);
    }
}

TransitConnection renderConnection(TransitConnectionFields& fields) {
    TransitConnection connection;
    connection.summary += text(fields.date);
    connection.summary += "\n";
    connection.summary += text(fields.departure);
    connection.summary += " - ";
    connection.summary += text(fields.arrival);
    optional(connection.summary, fields.duration, "  ");
    optionalNonzeroNumber(connection.summary, fields.changes, "\nChanges: ");
    connection.details = connection.summary + "\n";

    if (!fields.legsValid) {
        connection.details += "Leg details unavailable.\n";
    } else {
        for (const auto& leg : fields.legs) {
            if (!leg.valid) {
                connection.details += "Leg details unavailable.\n";
                continue;
            }
            connection.summary += "\n";
            connection.summary += text(leg.line);
            connection.details += "\n";
            connection.details += text(leg.line);
            optional(connection.details, leg.type, " (");
            if (!leg.type.empty()) connection.details += ")";
            optional(connection.details, leg.direction, " toward ");
            connection.details += "\n";
            connection.details += text(leg.departure);
            connection.details += "  ";
            connection.details += text(leg.fromStop);
            optional(connection.details, leg.fromPlatform, "  platform ");
            connection.details += "\n";
            connection.details += text(leg.arrival);
            connection.details += "  ";
            connection.details += text(leg.toStop);
            optional(connection.details, leg.toPlatform, "  platform ");
            connection.details += "\n";
        }
    }

    for (const auto& transfer : fields.transfers) {
        if (!transfer.valid) {
            connection.details += "\nTransfer details unavailable.\n";
            continue;
        }
        connection.details += "\nTransfer: ";
        connection.details += text(transfer.stop);
        optional(connection.details, transfer.platform, "\nAlighting platform: ");
        optional(connection.details, transfer.arrival, "\nArrival: ");
        optional(connection.details, transfer.fromLine, "\nFrom line: ");
        optional(connection.details, transfer.boardStop, "\nBoarding stop: ");
        optional(connection.details, transfer.boardPlatform, "\nBoarding platform: ");
        optional(connection.details, transfer.departure, "\nDeparture: ");
        optional(connection.details, transfer.toLine, "\nTo line: ");
        optional(connection.details, transfer.toDirection, "\nDirection: ");
        optional(connection.details, transfer.walk, "\nWalk: ");
        optional(connection.details, transfer.wait, "\nWait: ");
        connection.details += "\n";
    }
    if (fields.legsTruncated || fields.transfersTruncated) {
        connection.details += "\nAdditional leg or transfer details were omitted.\n";
    }
    return connection;
}

#ifdef ESP_PLATFORM
struct Response {
    std::string body;
    bool tooLarge = false;
    bool cancelled = false;
};

esp_err_t onHttpEvent(esp_http_client_event_t* event) {
    auto* response = static_cast<Response*>(event->user_data);
    if (event->event_id == HTTP_EVENT_ON_DATA && event->data_len > 0) {
        size_t length = static_cast<size_t>(event->data_len);
        if (length > MAX_RESPONSE - response->body.size()) {
            response->tooLarge = true;
            return ESP_OK;
        }
        response->body.append(static_cast<const char*>(event->data), length);
    }
    return ESP_OK;
}
#endif

} // namespace

std::string transitUrl(const TransitRequest& request) {
    std::string url = "https://cpskapi.lib.tuke.sk/";
    if (request.kind == RequestKind::Connections) {
        url += "mhd?mode=trainbus&from=" + encode(request.from) + "&to=" + encode(request.to);
        if (!request.date.empty()) url += "&date=" + encode(request.date);
        if (!request.time.empty()) url += "&time=" + encode(request.time);
    } else {
        url += "mhd-stops?mode=trainbus&q=" +
            encode(request.kind == RequestKind::FromStops ? request.from : request.to);
    }
    return url;
}

TransitResult transitParse(const TransitRequest& request, const char* json) {
    TransitResult result;
    JsonReader reader;
    json_reader_init_memory(&reader, json, strlen(json));

    if (request.kind != RequestKind::Connections) {
        bool expectedResponse = false;
        size_t stopCount = 0;
        if (json_reader_peek(&reader) == JSON_TYPE_ARRAY &&
            json_reader_enter_array(&reader)) {
            expectedResponse = true;
            while (json_reader_next_item(&reader)) {
                ++stopCount;
                if (json_reader_peek(&reader) != JSON_TYPE_STRING) {
                    json_reader_skip(&reader);
                    expectedResponse = false;
                    continue;
                }
                std::string stop;
                if (!readString(&reader, stop)) break;
                if (result.stops.size() < MAX_STOPS) result.stops.push_back(std::move(stop));
            }
        }
        if (!json_reader_finish(&reader)) {
            result.stops.clear();
            result.message = "Invalid JSON response from the service.";
        } else if (!expectedResponse) {
            result.stops.clear();
            result.message = "Unexpected stop search response.";
        } else {
            result.message = result.stops.empty() ? "No stops found." : "Select a stop below.";
            if (stopCount > MAX_STOPS) {
                result.message += " Showing the first 25; refine your search for more.";
            }
        }
        return result;
    }

    std::string serviceError;
    std::vector<TransitConnectionFields> parsedConnections;
    size_t connectionCount = 0;
    bool expectedResponse = false;
    bool errorSeen = false;
    bool connectionsSeen = false;
    bool connectionsArray = false;
    if (json_reader_peek(&reader) == JSON_TYPE_OBJECT &&
        json_reader_enter_object(&reader)) {
        expectedResponse = true;
        const char* key;
        size_t keyLength;
        while (json_reader_next_key(&reader, &key, &keyLength)) {
            if (!errorSeen && keyEquals(key, keyLength, "error")) {
                errorSeen = true;
                if (json_reader_peek(&reader) == JSON_TYPE_STRING) {
                    readString(&reader, serviceError);
                } else {
                    json_reader_skip(&reader);
                }
                if (!serviceError.empty()) parsedConnections.clear();
            } else if (!connectionsSeen && keyEquals(key, keyLength, "connections")) {
                connectionsSeen = true;
                if (!serviceError.empty()) {
                    json_reader_skip(&reader);
                    continue;
                }
                if (json_reader_peek(&reader) != JSON_TYPE_ARRAY ||
                    !json_reader_enter_array(&reader)) {
                    json_reader_skip(&reader);
                    continue;
                }
                connectionsArray = true;
                while (json_reader_next_item(&reader)) {
                    ++connectionCount;
                    if (!expectedResponse || parsedConnections.size() == MAX_CONNECTIONS) {
                        json_reader_skip(&reader);
                        continue;
                    }
                    TransitConnectionFields fields;
                    if (!parseConnection(&reader, fields)) {
                        expectedResponse = false;
                        parsedConnections.clear();
                        continue;
                    }
                    parsedConnections.push_back(std::move(fields));
                }
            }
        }
    }

    if (!json_reader_finish(&reader)) {
        result.connections.clear();
        result.message = "Invalid JSON response from the service.";
        return result;
    }
    if (!expectedResponse || !connectionsSeen || !connectionsArray || !serviceError.empty()) {
        if (!serviceError.empty()) {
            result.connections.clear();
            result.message = "Service error: " + serviceError;
        } else {
            result.connections.clear();
            result.message = "Unexpected connection response.";
        }
    } else if (connectionCount == 0) {
        result.message = "No connections found.";
    } else {
        result.connections.reserve(parsedConnections.size());
        for (auto& fields : parsedConnections) {
            result.connections.push_back(renderConnection(fields));
        }
        result.message = "Verify times and transfers on CP.sk; this unofficial service can make mistakes.";
        if (connectionCount > MAX_CONNECTIONS) {
            result.message += " Showing the first 25.";
        }
    }
    return result;
}

TransitResult transitFetch(const TransitRequest& request, TransitFetchStopCheck shouldStop, void* stopUserData) {
    const FetchDeadline deadline = fetchDeadline();
#ifdef ESP_PLATFORM
    Response response;
    std::string url = transitUrl(request);
    esp_http_client_config_t config {};
    config.url = url.c_str();
    config.timeout_ms = 20000;
    config.event_handler = onHttpEvent;
    config.user_data = &response;
    config.is_async = true;
#if CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
    config.crt_bundle_attach = esp_crt_bundle_attach;
#else
    return {"This firmware has no HTTPS certificate bundle.", {}, {}};
#endif
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return {"Could not create HTTPS client.", {}, {}};
    esp_err_t error = ESP_OK;
    while (true) {
        if (response.tooLarge ||
            fetchShouldStop(deadline, shouldStop, stopUserData)) {
            response.cancelled = true;
            esp_http_client_cancel_request(client);
            error = ESP_FAIL;
            break;
        }
        error = esp_http_client_perform(client);
        if (error != ESP_ERR_HTTP_EAGAIN) break;
        vTaskDelay(1);
    }
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    if (response.tooLarge) return {"Service response exceeds 96 KB.", {}, {}};
    if (response.cancelled || error != ESP_OK ||
        fetchShouldStop(deadline, shouldStop, stopUserData)) {
        return {"Request failed. Check Wi-Fi, device time and HTTPS certificates.", {}, {}};
    }
    if (status < 200 || status >= 300) {
        char message[100];
        snprintf(message, sizeof(message), "Service returned HTTP %d. Check your search and try again.", status);
        return {message, {}, {}};
    }
    return transitParse(request, response.body.c_str());
#else
    HttpClient* client = http_client_alloc();
    if (!client) {
        LOG_E("SlovakiaTransit", "Could not allocate HTTPS client");
        return {"Could not create HTTPS client.", {}, {}};
    }
    http_client_set_timeout(client, std::chrono::duration_cast<std::chrono::milliseconds>(FETCH_TIMEOUT).count());
    const std::string url = transitUrl(request);
    if (http_client_open(client, url.c_str()) != ERROR_NONE) {
        LOG_E("SlovakiaTransit", "HTTPS request failed: %d", http_client_get_failure(client));
        http_client_free(client);
        return {"Request failed. Check network, device time and HTTPS certificates.", {}, {}};
    }
    if (fetchShouldStop(deadline, shouldStop, stopUserData)) {
        http_client_free(client);
        return {"Request failed. Check network, device time and HTTPS certificates.", {}, {}};
    }
    const int status = http_client_get_status_code(client);
    if (status < 200 || status >= 300) {
        http_client_free(client);
        char message[100];
        snprintf(message, sizeof(message), "Service returned HTTP %d. Check your search and try again.", status);
        return {message, {}, {}};
    }
    std::string body;
    char buffer[1024];
    int count;
    while (true) {
        if (fetchShouldStop(deadline, shouldStop, stopUserData)) {
            http_client_free(client);
            return {"Request failed. Check network, device time and HTTPS certificates.", {}, {}};
        }
        count = http_client_read(client, buffer, sizeof(buffer));
        if (fetchShouldStop(deadline, shouldStop, stopUserData)) {
            http_client_free(client);
            return {"Request failed. Check network, device time and HTTPS certificates.", {}, {}};
        }
        if (count <= 0) break;
        if (static_cast<size_t>(count) > MAX_RESPONSE - body.size()) {
            LOG_E("SlovakiaTransit", "Service response exceeds 96 KB");
            http_client_free(client);
            return {"Service response exceeds 96 KB.", {}, {}};
        }
        body.append(buffer, static_cast<size_t>(count));
    }
    if (count < 0) {
        LOG_E("SlovakiaTransit", "HTTPS response read failed: %d", http_client_get_failure(client));
        http_client_free(client);
        return {"Request failed. Check network, device time and HTTPS certificates.", {}, {}};
    }
    http_client_free(client);
    return transitParse(request, body.c_str());
#endif
}
