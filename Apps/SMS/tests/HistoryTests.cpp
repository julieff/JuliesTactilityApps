// Host tests: g++ -std=c++17 -I a7682e-module/include -I a7682e-module/main/Source tests/HistoryTests.cpp
#include "History.h"
#include "Inbox.h"

#include <cassert>
#include <cstdlib>
#include <string>
#include <vector>

#ifdef _WIN32
#include <direct.h>
#define MAKE_DIRECTORY(path) _mkdir(path)
#else
#include <sys/stat.h>
#define MAKE_DIRECTORY(path) mkdir(path, 0777)
#endif

using namespace a7682e_history;

static std::string makeDirectory(const char* name) {
    const std::string path = std::string(std::getenv("TEMP") != nullptr ? std::getenv("TEMP") : "/tmp") + "/" + name;
    MAKE_DIRECTORY(path.c_str());
    for (const char* file : { "c_+31612345678.bin", "c_+31600000000.bin", "c_+31699999999.bin" }) {
        std::remove((path + "/" + file).c_str());
    }
    return path;
}

static std::vector<A7682eMessage> load(History& history, const char* number) {
    std::vector<A7682eMessage> messages(MAX_MESSAGES);
    size_t count = 0;
    assert(history.messages(number, messages.data(), messages.size(), &count));
    messages.resize(count);
    return messages;
}

static void testKeepsOnly200MessagesPerConversationAndSurvivesReload() {
    const std::string directory = makeDirectory("sms-history-test");
    History history;
    history.configure(directory.c_str());
    for (int i = 0; i < 250; ++i) {
        const std::string text = "message " + std::to_string(i);
        uint32_t id = 0;
        assert(history.append("+31612345678", text.c_str(), i % 2 ? A7682E_MESSAGE_SENT : A7682E_MESSAGE_UNREAD,
                              fingerprintOf(text.c_str()), false, &id, nullptr));
    }
    auto messages = load(history, "+31612345678");
    assert(messages.size() == 200);
    assert(std::string(messages.front().text) == "message 50");
    assert(std::string(messages.back().text) == "message 249");
    for (size_t i = 1; i < messages.size(); ++i) assert(messages[i - 1].id < messages[i].id);

    // Another run of the module reads the same history back
    History reloaded;
    reloaded.configure(directory.c_str());
    assert(reloaded.indexFile("c_+31612345678.bin", true));
    A7682eConversation conversations[A7682E_HISTORY_CONVERSATIONS];
    size_t count = 0;
    reloaded.conversations(conversations, A7682E_HISTORY_CONVERSATIONS, &count);
    assert(count == 1);
    assert(std::string(conversations[0].number) == "+31612345678");
    assert(conversations[0].count == 200);
    assert(std::string(conversations[0].preview) == "message 249");
    uint32_t id = 0;
    assert(reloaded.append("+31612345678", "after reboot", A7682E_MESSAGE_UNREAD, 1, false, &id, nullptr));
    assert(id > messages.back().id);
}

static void testConversationsAreSeparateAndOrdered() {
    const std::string directory = makeDirectory("sms-history-test-order");
    History history;
    history.configure(directory.c_str());
    history.append("+31600000000", "first", A7682E_MESSAGE_UNREAD, 1, false, nullptr, nullptr);
    history.append("+31699999999", "second", A7682E_MESSAGE_SENDING, 2, false, nullptr, nullptr);
    history.append("+31600000000", "third", A7682E_MESSAGE_UNREAD, 3, false, nullptr, nullptr);
    A7682eConversation conversations[A7682E_HISTORY_CONVERSATIONS];
    size_t count = 0;
    history.conversations(conversations, A7682E_HISTORY_CONVERSATIONS, &count);
    assert(count == 2);
    assert(std::string(conversations[0].number) == "+31600000000");
    assert(conversations[0].count == 2 && conversations[0].unread == 2);
    assert(std::string(conversations[1].number) == "+31699999999");
    assert(load(history, "+31699999999").size() == 1);
}

static void testStatesAndUnreadAreStored() {
    const std::string directory = makeDirectory("sms-history-test-state");
    History history;
    history.configure(directory.c_str());
    uint32_t sendingId = 0;
    history.append("+31600000000", "hello", A7682E_MESSAGE_SENDING, 0, false, &sendingId, nullptr);
    history.append("+31600000000", "hi", A7682E_MESSAGE_UNREAD, 5, false, nullptr, nullptr);
    assert(history.setState("+31600000000", sendingId, A7682E_MESSAGE_SENT));
    assert(!history.setState("+31600000000", sendingId, A7682E_MESSAGE_UNREAD)); // direction can't change
    assert(history.markRead("+31600000000"));
    auto messages = load(history, "+31600000000");
    assert(messages[0].state == A7682E_MESSAGE_SENT);
    assert(messages[1].state == A7682E_MESSAGE_READ);

    // A message that was still being sent when the device stopped is a failed one
    uint32_t pending = 0;
    history.append("+31600000000", "stuck", A7682E_MESSAGE_SENDING, 0, false, &pending, nullptr);
    History reloaded;
    reloaded.configure(directory.c_str());
    assert(reloaded.indexFile("c_+31600000000.bin", true));
    assert(load(reloaded, "+31600000000").back().state == A7682E_MESSAGE_FAILED);
}

static void testDuplicateReceivedMessagesAreIgnored() {
    const std::string directory = makeDirectory("sms-history-test-dup");
    History history;
    history.configure(directory.c_str());
    bool duplicate = false;
    const uint32_t fingerprint = 77;
    assert(history.append("+31600000000", "same", A7682E_MESSAGE_UNREAD, fingerprint, true, nullptr, &duplicate));
    assert(!duplicate);
    assert(history.append("+31600000000", "same", A7682E_MESSAGE_UNREAD, fingerprint, true, nullptr, &duplicate));
    assert(duplicate);
    assert(load(history, "+31600000000").size() == 1);
    // A message that was sent again isn't a duplicate
    assert(history.append("+31600000000", "same", A7682E_MESSAGE_SENDING, fingerprint, true, nullptr, &duplicate));
    assert(!duplicate);
}

static void testDamagedSlotIsSkippedAndReused() {
    const std::string directory = makeDirectory("sms-history-test-damage");
    History history;
    history.configure(directory.c_str());
    history.append("+31600000000", "one", A7682E_MESSAGE_UNREAD, 1, false, nullptr, nullptr);
    history.append("+31600000000", "two", A7682E_MESSAGE_UNREAD, 2, false, nullptr, nullptr);
    const std::string path = directory + "/c_+31600000000.bin";
    FILE* file = std::fopen(path.c_str(), "r+b");
    std::fseek(file, static_cast<long>(RECORD_SIZE + 40), SEEK_SET);
    std::fputc('X', file);
    std::fclose(file);
    assert(load(history, "+31600000000").size() == 1);
    history.append("+31600000000", "three", A7682E_MESSAGE_UNREAD, 3, false, nullptr, nullptr);
    auto messages = load(history, "+31600000000");
    assert(messages.size() == 2 && std::string(messages[1].text) == "three");
}

static std::vector<a7682e_inbox::IncomingSms> parse(const char* text, bool truncated = false) {
    std::string copy = text;
    std::vector<a7682e_inbox::IncomingSms> result;
    const bool ok = a7682e_inbox::parseListing(copy.data(), truncated, [&](const a7682e_inbox::IncomingSms& sms) {
        result.push_back(sms);
        return true;
    });
    assert(ok || truncated);
    return result;
}

static void testParsesListing() {
    assert(parse("\r\nOK\r\n").empty());
    auto messages = parse(
        "\r\n+CMGL: 1,\"REC UNREAD\",\"+31612345678\",\"\",\"25/10/22,16:18:10+32\"\r\nHello there\r\n"
        "+CMGL: 2,\"REC READ\",\"+31698765432\",\"\",\"25/10/22,16:19:10+32\"\r\nOK\r\n"
        "+CMGL: 3,\"STO SENT\",\"+31600000000\",\"\"\r\nnot received\r\n"
        "+CMGL: 4,\"REC UNREAD\",\"BANK\",\"\",\"25/10/22,16:20:10+32\"\r\nline one\r\nline two\r\n\r\nOK\r\n");
    assert(messages.size() == 3);
    assert(messages[0].index == 1 && std::string(messages[0].number) == "+31612345678");
    assert(std::string(messages[0].text) == "Hello there");
    assert(std::string(messages[1].text) == "OK"); // a message that says OK isn't the end of the listing
    assert(messages[2].index == 4 && std::string(messages[2].number) == "BANK");
    assert(std::string(messages[2].text) == "line one\nline two");
    assert(messages[0].fingerprint != messages[2].fingerprint);
}

static void testTruncatedListingSkipsLastMessage() {
    auto messages = parse(
        "+CMGL: 1,\"REC UNREAD\",\"+31612345678\",\"\",\"t\"\r\nfirst\r\n"
        "+CMGL: 2,\"REC UNREAD\",\"+31612345678\",\"\",\"t\"\r\nsecond is cut o", true);
    assert(messages.size() == 1 && messages[0].index == 1);
    std::string unterminated = "+CMGL: 1,\"REC UNREAD\",\"+31612345678\",\"\",\"t\"\r\nhello\r\n";
    assert(!a7682e_inbox::parseListing(unterminated.data(), false, [](const a7682e_inbox::IncomingSms&) { return true; }));
}

int main() {
    testKeepsOnly200MessagesPerConversationAndSurvivesReload();
    testConversationsAreSeparateAndOrdered();
    testStatesAndUnreadAreStored();
    testDuplicateReceivedMessagesAreIgnored();
    testDamagedSlotIsSkippedAndReused();
    testParsesListing();
    testTruncatedListingSkipsLastMessage();
}
