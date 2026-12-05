#include "../main/Source/TransitApi.h"

#include <http/client.h>
#include <tactility/log.h>

#include <algorithm>
#include <cassert>
#include <cstring>
#include <string>

struct HttpClient {};

namespace {
HttpClient client;
std::string response;
std::string requestedUrl;
size_t position = 0;
size_t failAt = std::string::npos;
int status = 200;
bool failAllocation = false;
bool failOpen = false;
bool freed = false;
uint32_t timeout = 0;
size_t readCount = 0;
bool stopAfterRead = false;

void reset(const std::string& body) {
    response = body;
    requestedUrl.clear();
    position = 0;
    failAt = std::string::npos;
    status = 200;
    failAllocation = false;
    failOpen = false;
    freed = false;
    timeout = 0;
    readCount = 0;
    stopAfterRead = false;
}

bool shouldStopFetch(void*) {
    return stopAfterRead && readCount > 0;
}
}

extern "C" {
HttpClient* http_client_alloc() { return failAllocation ? nullptr : &client; }
void http_client_free(HttpClient*) { freed = true; }
void http_client_set_timeout(HttpClient*, uint32_t value) { timeout = value; }
error_t http_client_open(HttpClient*, const char* url) {
    requestedUrl = url;
    return failOpen ? ERROR_RESOURCE : ERROR_NONE;
}
int http_client_get_status_code(HttpClient*) { return status; }
HttpClientFailure http_client_get_failure(HttpClient*) { return HTTP_CLIENT_FAILURE_PROTOCOL; }
int http_client_read(HttpClient*, void* buffer, size_t size) {
    ++readCount;
    if (position >= failAt) return -1;
    size_t count = std::min({size, response.size() - position, failAt - position});
    memcpy(buffer, response.data() + position, count);
    position += count;
    return static_cast<int>(count);
}
void log_generic(LogLevel, const char*, const char*, ...) {}
}

int main() {
    TransitRequest stops {RequestKind::FromStops, "Bratislava hl.st.", "", "", ""};
    reset("[\"Bratislava hl.st.\",\"Bratislava-N.Mesto\"]");
    TransitResult result = transitFetch(stops);
    assert(freed && timeout == 20000);
    assert(requestedUrl == "https://cpskapi.lib.tuke.sk/mhd-stops?mode=trainbus&q=Bratislava%20hl.st.");
    assert(result.stops.size() == 2 && result.stops[0] == "Bratislava hl.st.");

    TransitRequest connections {RequestKind::Connections, "A", "B", "2026-12-04", "12:00"};
    reset("{\"connections\":[{\"date\":\"2026-12-04\",\"departure\":\"12:00\","
          "\"arrival\":\"13:00\",\"legs\":[{\"line\":\"R 1\",\"from_stop\":\"A\",\"to_stop\":\"B\"}]}]}");
    result = transitFetch(connections);
    assert(freed && result.connections.size() == 1);
    assert(result.connections[0].summary.find("R 1") != std::string::npos);
    assert(requestedUrl.find("date=2026-12-04&time=12%3A00") != std::string::npos);

    reset("{\"error\":\"Maintenance\",\"connections\":[false]}");
    result = transitFetch(connections);
    assert(freed && result.connections.empty() && result.message == "Service error: Maintenance");

    reset("{\"connections\":[{\"date\":\"2026-12-04\"}],\"error\":\"Maintenance\"}");
    result = transitFetch(connections);
    assert(freed && result.connections.empty() && result.message == "Service error: Maintenance");

    reset("{\"connections\":[{}]}");
    result = transitFetch(connections);
    assert(freed && result.connections.size() == 1 &&
           result.connections[0].details.find("Leg details unavailable.") != std::string::npos);

    std::string manyLegs = "{\"connections\":[{\"legs\":[";
    for (size_t index = 0; index <= 64; ++index) {
        if (index > 0) manyLegs += ",";
        manyLegs += "{\"line\":\"R\"}";
    }
    manyLegs += "]}]}";
    result = transitParse(connections, manyLegs.c_str());
    assert(result.connections.size() == 1 &&
           result.connections[0].details.find("Additional leg or transfer details were omitted.") !=
               std::string::npos);

    reset("{\"connections\":[false]}");
    result = transitFetch(connections);
    assert(freed && result.connections.empty() && result.message == "Unexpected connection response.");

    reset("{\"connections\":{}}");
    result = transitFetch(connections);
    assert(freed && result.connections.empty() && result.message == "Unexpected connection response.");

    reset("[]" + std::string(96 * 1024 - 2, ' '));
    result = transitFetch(stops);
    assert(freed && result.message == "No stops found.");
    reset("[]" + std::string(96 * 1024 - 1, ' '));
    result = transitFetch(stops);
    assert(freed && result.message == "Service response exceeds 96 KB.");

    reset("[]");
    status = 301;
    result = transitFetch(stops);
    assert(freed && position == 0 && result.message.find("HTTP 301") != std::string::npos);
    reset("[]");
    failOpen = true;
    result = transitFetch(stops);
    assert(freed && result.message.find("Request failed.") == 0);
    reset("[\"partial\"]");
    failAt = 4;
    result = transitFetch(stops);
    assert(freed && result.message.find("Request failed.") == 0);
    reset("[]");
    failAllocation = true;
    result = transitFetch(stops);
    assert(!freed && result.message == "Could not create HTTPS client.");
    reset("{");
    result = transitFetch(stops);
    assert(freed && result.message == "Invalid JSON response from the service.");

    reset("[\"partial\"]");
    stopAfterRead = true;
    result = transitFetch(stops, shouldStopFetch);
    assert(freed && readCount == 1 && result.message.find("Request failed.") == 0);
}
