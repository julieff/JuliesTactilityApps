// SPDX-License-Identifier: GPL-3.0-or-later
// Host tests: g++ -std=c++17 -I a7682e-module/include -I a7682e-module/main/Source tests/HistoryTests.cpp
#include "History.h"
#include "Inbox.h"

#include <cassert>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#ifdef _WIN32
#include <direct.h>
#define MAKE_DIRECTORY(path) _mkdir(path)
#define REMOVE_DIRECTORY(path) _rmdir(path)
#else
#include <sys/stat.h>
#include <unistd.h>
#define MAKE_DIRECTORY(path) mkdir(path, 0777)
#define REMOVE_DIRECTORY(path) rmdir(path)
#endif

using namespace a7682e_history;

class TestDirectories {
public:
    TestDirectories() {
        const auto seed = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto base = std::filesystem::temp_directory_path();
        for (unsigned attempt = 0; attempt < 100; ++attempt) {
            root = base / ("sms-history-tests-" + std::to_string(seed) + "-" + std::to_string(attempt));
            std::error_code error;
            if (std::filesystem::create_directory(root, error)) return;
            assert(!error || error == std::errc::file_exists);
        }
        std::abort();
    }

    ~TestDirectories() {
        for (const auto& directory : directories) {
            for (const auto& entry : std::filesystem::directory_iterator(directory)) {
                assert(std::filesystem::remove(entry.path()));
            }
            assert(std::filesystem::remove(directory));
        }
        assert(std::filesystem::remove(root));
    }

    std::string create(const char* name) {
        const auto path = root / name;
        assert(std::filesystem::create_directory(path));
        directories.push_back(path);
        return path.string();
    }

private:
    std::filesystem::path root;
    std::vector<std::filesystem::path> directories;
};

static std::string makeDirectory(const char* name) {
    static TestDirectories directories;
    return directories.create(name);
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
    history.conversations(conversations, 1, &count);
    assert(count == 1 && std::string(conversations[0].number) == "+31600000000");
    assert(history.append("+31699999999", "newest", A7682E_MESSAGE_UNREAD, 4, false, nullptr, nullptr));
    history.conversations(conversations, 1, &count);
    assert(count == 1 && std::string(conversations[0].number) == "+31699999999");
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
    assert(history.markRead("+31600000000", UINT32_MAX));
    auto messages = load(history, "+31600000000");
    assert(messages[0].state == A7682E_MESSAGE_SENT);
    assert(messages[1].state == A7682E_MESSAGE_READ);

    // A message that was still being sent when the device stopped has an unknown outcome
    uint32_t pending = 0;
    history.append("+31600000000", "stuck", A7682E_MESSAGE_SENDING, 0, false, &pending, nullptr);
    History reloaded;
    reloaded.configure(directory.c_str());
    assert(reloaded.indexFile("c_+31600000000.bin", true));
    assert(load(reloaded, "+31600000000").back().state == A7682E_MESSAGE_UNKNOWN);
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
    History reloaded;
    reloaded.configure(directory.c_str());
    assert(reloaded.append("+31600000000", "same", A7682E_MESSAGE_UNREAD, fingerprint, true, nullptr, &duplicate));
    assert(duplicate);
    A7682eConversation conversation {};
    size_t count = 0;
    reloaded.conversations(&conversation, 1, &count);
    assert(count == 1 && conversation.count == 1);
    // A message that was sent again isn't a duplicate
    assert(history.append("+31600000000", "same", A7682E_MESSAGE_SENDING, fingerprint, true, nullptr, &duplicate));
    assert(!duplicate);
}

static void testOpenErrorIsNotMissingConversation() {
    const std::string directory = makeDirectory("sms-history-test-open");
    const std::string path = directory + "/c_1.bin";
    MAKE_DIRECTORY(path.c_str());
    History history;
    history.configure(directory.c_str());
    A7682eMessage message {};
    size_t count = 0;
    assert(!history.messages("1", &message, 1, &count));
    assert(!history.markRead("1", UINT32_MAX));
    assert(!history.append("1", "test", A7682E_MESSAGE_SENT, 0, false, nullptr, nullptr));
    bool missing = false;
    assert(!history.setState("1", 1, A7682E_MESSAGE_SENT, &missing) && !missing);
    REMOVE_DIRECTORY(path.c_str());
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

static void testInterruptedAppendPreservesRetainedMessages() {
    const std::string directory = makeDirectory("sms-history-test-interrupted");
    History history;
    history.configure(directory.c_str());
    for (size_t i = 0; i < MAX_MESSAGES; ++i) {
        const std::string text = "message " + std::to_string(i);
        assert(history.append("+31600000000", text.c_str(), A7682E_MESSAGE_UNREAD, i, false, nullptr, nullptr));
    }
    const std::string path = directory + "/c_+31600000000.bin";
    FILE* file = std::fopen(path.c_str(), "r+b");
    assert(file != nullptr);
    assert(std::fseek(file, static_cast<long>(MAX_MESSAGES * RECORD_SIZE), SEEK_SET) == 0);
    const char partial[] = "partial";
    assert(std::fwrite(partial, 1, sizeof(partial), file) == sizeof(partial));
    assert(std::fclose(file) == 0);
    auto messages = load(history, "+31600000000");
    assert(messages.size() == MAX_MESSAGES);
    assert(std::string(messages.front().text) == "message 0");
    assert(std::string(messages.back().text) == "message 199");
    assert(history.append("+31600000000", "new", A7682E_MESSAGE_UNREAD, 201, false, nullptr, nullptr));
    messages = load(history, "+31600000000");
    assert(messages.size() == MAX_MESSAGES);
    assert(std::string(messages.front().text) == "message 1");
    assert(std::string(messages.back().text) == "new");
}

static void testJournalRestoresAdjacentRecords() {
    const std::string directory = makeDirectory("sms-history-test-journal");
    const std::string journalPath = directory + "/" + JOURNAL_FILE;
    std::remove(journalPath.c_str());
    History history;
    history.configure(directory.c_str());
    assert(history.append("+31600000000", "one", A7682E_MESSAGE_UNREAD, 1, false, nullptr, nullptr));
    assert(history.append("+31600000000", "two", A7682E_MESSAGE_UNREAD, 2, false, nullptr, nullptr));
    const std::string path = directory + "/c_+31600000000.bin";
    FILE* file = std::fopen(path.c_str(), "rb");
    assert(file != nullptr);
    std::vector<uint8_t> original(2 * RECORD_SIZE);
    assert(std::fread(original.data(), 1, original.size(), file) == original.size());
    assert(std::fclose(file) == 0);

    JournalHeader header {};
    header.magic = JOURNAL_MAGIC;
    header.prepared = 1;
    header.originalSize = static_cast<uint32_t>(original.size());
    header.length = header.originalSize;
    std::snprintf(header.file, sizeof(header.file), "%s", "c_+31600000000.bin");
    uint32_t hash = hashBytes(2166136261U, &header.magic, sizeof(header.magic));
    hash = hashBytes(hash, &header.offset, sizeof(header.offset));
    hash = hashBytes(hash, &header.length, sizeof(header.length));
    hash = hashBytes(hash, &header.originalSize, sizeof(header.originalSize));
    hash = hashBytes(hash, header.file, sizeof(header.file));
    header.checksum = hashBytes(hash, original.data(), original.size());
    FILE* journal = std::fopen(journalPath.c_str(), "wb");
    assert(journal != nullptr);
    assert(std::fwrite(&header, sizeof(header), 1, journal) == 1);
    assert(std::fwrite(original.data(), 1, original.size(), journal) == original.size());
    assert(std::fclose(journal) == 0);
    file = std::fopen(path.c_str(), "r+b");
    assert(file != nullptr);
    assert(std::fseek(file, 40, SEEK_SET) == 0);
    for (size_t i = 0; i < RECORD_SIZE; ++i) assert(std::fputc('X', file) != EOF);
    assert(std::fclose(file) == 0);

    History recovered;
    recovered.configure(directory.c_str());
    assert(recovered.recoverJournal());
    assert(recovered.indexFile("c_+31600000000.bin", false));
    const auto messages = load(recovered, "+31600000000");
    assert(messages.size() == 2);
    assert(std::string(messages[0].text) == "one" && std::string(messages[1].text) == "two");

    header.prepared = 0;
    journal = std::fopen(journalPath.c_str(), "wb");
    assert(journal != nullptr);
    assert(std::fwrite(&header, sizeof(header), 1, journal) == 1);
    assert(std::fclose(journal) == 0);
    assert(recovered.recoverJournal());
    header.prepared = 1;
    header.checksum ^= 1;
    journal = std::fopen(journalPath.c_str(), "wb");
    assert(journal != nullptr);
    assert(std::fwrite(&header, sizeof(header), 1, journal) == 1);
    assert(std::fwrite(original.data(), 1, original.size(), journal) == original.size());
    assert(std::fclose(journal) == 0);
    assert(!recovered.recoverJournal());
    assert(std::remove(journalPath.c_str()) == 0);
}

static std::string formatPdu(const std::vector<uint8_t>& pdu) {
    const char* hex = "0123456789ABCDEF";
    std::string response = "\r\n+CMGR: 0,," + std::to_string(pdu.size() - 1) + "\r\n";
    for (uint8_t byte : pdu) {
        response += hex[byte >> 4];
        response += hex[byte & 15];
    }
    return response + "\r\n\r\nOK\r\n";
}

static std::string pduResponse(const std::string& body, bool gsm7 = false) {
    std::vector<uint8_t> pdu = { 0, 0, 4, 0x91, 0x21, 0x43, 0, static_cast<uint8_t>(gsm7 ? 0 : 4),
                                 0x52, 0x01, 0x01, 0, 0, 0, 0, static_cast<uint8_t>(body.size()) };
    if (gsm7) {
        std::vector<uint8_t> packed((body.size() * 7 + 7) / 8, 0);
        for (size_t i = 0; i < body.size(); ++i) {
            const size_t bit = i * 7;
            packed[bit / 8] |= static_cast<uint8_t>(body[i] << (bit % 8));
            if (bit % 8 > 1 && bit / 8 + 1 < packed.size()) {
                packed[bit / 8 + 1] |= static_cast<uint8_t>(body[i] >> (8 - bit % 8));
            }
        }
        pdu.insert(pdu.end(), packed.begin(), packed.end());
    } else {
        pdu.insert(pdu.end(), body.begin(), body.end());
    }
    return formatPdu(pdu);
}

static void testIndexedPduParsing() {
    const std::string body = "first\n+CMGL: 99,\"REC UNREAD\",\"999\"\nlast";
    const std::string response = pduResponse(body);
    a7682e_inbox::IncomingSms sms {};
    assert(a7682e_inbox::parseRead(response.c_str(), 4, "SM", sms) == a7682e_inbox::ReadResult::Received);
    assert(sms.index == 4 && std::string(sms.number) == "+1234" && std::string(sms.text) == body);
    a7682e_inbox::IncomingSms other {};
    assert(a7682e_inbox::parseRead(response.c_str(), 5, "SM", other) == a7682e_inbox::ReadResult::Received);
    assert(sms.fingerprint != other.fingerprint);
    assert(a7682e_inbox::parseRead(response.c_str(), 4, "ME", other) == a7682e_inbox::ReadResult::Received);
    assert(sms.fingerprint == other.fingerprint &&
           std::memcmp(sms.identity, other.identity, sms.identityLength) != 0);
    const std::string gsm = pduResponse("Hello world", true);
    assert(a7682e_inbox::parseRead(gsm.c_str(), 1, "SM", sms) == a7682e_inbox::ReadResult::Received);
    assert(std::string(sms.text) == "Hello world");
    const std::string ucs = formatPdu({ 0, 0, 4, 0x91, 0x21, 0x43, 0, 8,
                                        0x52, 0x01, 0x01, 0, 0, 0, 0, 6, 0, 'A', 0x20, 0xac, 0, 'B' });
    assert(a7682e_inbox::parseRead(ucs.c_str(), 1, "SM", sms) == a7682e_inbox::ReadResult::Received);
    assert(std::string(sms.text) == "A?B");
    const std::string udh = formatPdu({ 0, 0x40, 4, 0x91, 0x21, 0x43, 0, 0,
                                        0x52, 0x01, 0x01, 0, 0, 0, 0, 8,
                                        5, 0, 3, 42, 2, 1, 0x82 });
    assert(a7682e_inbox::parseRead(udh.c_str(), 1, "SM", sms) == a7682e_inbox::ReadResult::Received);
    assert(std::string(sms.text) == "A");
    const std::string truncated = response.substr(0, response.size() - 8);
    assert(a7682e_inbox::parseRead(truncated.c_str(), 4, "SM", sms) == a7682e_inbox::ReadResult::Invalid);
    assert(a7682e_inbox::parseRead("\r\n+CMGR: 3,,0\r\n00\r\nOK\r\n", 1, "SM", sms) ==
           a7682e_inbox::ReadResult::Other);
    char storage[3] {};
    unsigned capacity = 0;
    assert(a7682e_inbox::parseStorageCapacity("\r\n+CPMS: \"SM\",2,50,\"SM\",2,50,\"SM\",2,50\r\nOK\r\n", storage, capacity));
    assert(capacity == 50 && std::string(storage) == "SM");
    assert(!a7682e_inbox::parseStorageCapacity("+CPMS: \"SM\",x,50", storage, capacity));
    assert(a7682e_inbox::isEmptySlotResponse("\r\n+CMS ERROR: 321\r\n"));
    assert(!a7682e_inbox::isEmptySlotResponse("+CMS ERROR: 3210\r\n"));
    assert(!a7682e_inbox::isEmptySlotResponse("+CMS ERROR: 321"));
}

static void testPendingIdentityRetiredAfterDelete() {
    const std::string directory = makeDirectory("sms-history-test-pending");
    History history;
    history.configure(directory.c_str());
    bool duplicate = false;
    uint32_t first = 0;
    const uint8_t identity[] = { 1, 2, 3 };
    const uint8_t different[] = { 1, 2, 4 };
    assert(history.append("+31600000000", "same", A7682E_MESSAGE_UNREAD, 77, true, &first, &duplicate, true,
                          identity, sizeof(identity)));
    assert(!duplicate);
    History reloaded;
    reloaded.configure(directory.c_str());
    uint32_t retry = 0;
    assert(reloaded.append("+31600000000", "same", A7682E_MESSAGE_UNREAD, 77, true, &retry, &duplicate, true,
                           identity, sizeof(identity)));
    assert(duplicate && retry == first);
    uint32_t differentId = 0;
    assert(reloaded.append("+31600000000", "same", A7682E_MESSAGE_UNREAD, 77, true, &differentId, &duplicate, true,
                           different, sizeof(different)));
    assert(!duplicate && differentId != first);
    assert(reloaded.finishIncoming("+31600000000", first));
    assert(reloaded.append("+31600000000", "same", A7682E_MESSAGE_UNREAD, 77, true, &retry, &duplicate, true,
                           identity, sizeof(identity)));
    assert(!duplicate && retry != first);
    assert(load(reloaded, "+31600000000").size() == 3);
}

static void testPendingConversationsCannotBeEvicted() {
    const std::string directory = makeDirectory("sms-history-test-pending-capacity");
    for (size_t i = 0; i <= MAX_CONVERSATIONS; ++i) {
        const std::string file = directory + "/c_" + std::to_string(1000 + i) + ".bin";
        std::remove(file.c_str());
        std::remove((file + ".pdu").c_str());
    }
    std::remove((directory + "/c_9999.bin").c_str());
    std::remove((directory + "/c_9999.bin.pdu").c_str());
    History history;
    history.configure(directory.c_str());
    const uint8_t identity[] = { 1 };
    uint32_t first = 0;
    for (size_t i = 0; i < MAX_CONVERSATIONS; ++i) {
        const std::string number = std::to_string(1000 + i);
        uint32_t id = 0;
        assert(history.append(number.c_str(), "pending", A7682E_MESSAGE_UNREAD, i, true, &id, nullptr, true,
                              identity, sizeof(identity)));
        if (i == 0) first = id;
    }
    assert(!history.append("9999", "new", A7682E_MESSAGE_UNREAD, 1, false, nullptr, nullptr));
    assert(history.finishIncoming("1000", first));
    assert(history.append("9999", "new", A7682E_MESSAGE_UNREAD, 1, false, nullptr, nullptr));
    assert(history.identityOf("1000") == 0);
}

static void testReconcilePendingSlots() {
    const std::string directory = makeDirectory("sms-history-test-reconcile");
    const uint8_t sm[] = { 'S', 'M', 7, 0, 1, 2 };
    const uint8_t smChanged[] = { 'S', 'M', 7, 0, 1, 3 };
    const uint8_t me[] = { 'M', 'E', 7, 0, 1, 2 };
    const uint8_t legacy[] = { 7, 0, 0, 0, 1, 2 };
    History history;
    history.configure(directory.c_str());
    bool duplicate = false;
    assert(history.append("+31600000000", "same", A7682E_MESSAGE_UNREAD, 1, true, nullptr, &duplicate, true, sm, sizeof(sm)));
    assert(history.append("+31699999999", "same", A7682E_MESSAGE_UNREAD, 1, true, nullptr, &duplicate, true, me, sizeof(me)));
    assert(history.append("+31612345678", "legacy", A7682E_MESSAGE_UNREAD, 2, true, nullptr, &duplicate, true, legacy, sizeof(legacy)));

    History restarted;
    restarted.configure(directory.c_str());
    assert(restarted.indexFile("c_+31600000000.bin", false));
    assert(restarted.indexFile("c_+31699999999.bin", false));
    assert(restarted.indexFile("c_+31612345678.bin", false));
    std::atomic<bool> stop { true };
    assert(!restarted.reconcileSlot("SM", 7, nullptr, 0, &stop));
    bool ambiguous = false;
    assert(restarted.reconcileSlot("SM", 7, sm, sizeof(sm), nullptr, &ambiguous));
    assert(ambiguous);
    assert(restarted.reconcileSlot("SM", 7, sm, sizeof(sm)));
    assert(restarted.append("+31600000000", "same", A7682E_MESSAGE_UNREAD, 1, true, nullptr, &duplicate, true, sm, sizeof(sm)));
    assert(duplicate);
    ambiguous = false;
    assert(restarted.reconcileSlot("SM", 7, smChanged, sizeof(smChanged), nullptr, &ambiguous));
    assert(!ambiguous);
    assert(restarted.append("+31600000000", "same", A7682E_MESSAGE_UNREAD, 1, true, nullptr, &duplicate, true, sm, sizeof(sm)));
    assert(!duplicate);
    assert(restarted.reconcileSlot("SM", 7, nullptr, 0));
    assert(restarted.append("+31600000000", "same", A7682E_MESSAGE_UNREAD, 1, true, nullptr, &duplicate, true, sm, sizeof(sm)));
    assert(!duplicate);
    assert(restarted.append("+31699999999", "same", A7682E_MESSAGE_UNREAD, 1, true, nullptr, &duplicate, true, me, sizeof(me)));
    assert(duplicate);
    assert(restarted.append("+31612345678", "legacy", A7682E_MESSAGE_UNREAD, 2, true, nullptr, &duplicate, true, legacy, sizeof(legacy)));
    assert(duplicate);
}

static void testActiveOutgoingRetentionAndMissingResult() {
    const std::string directory = makeDirectory("sms-history-test-outgoing-protection");
    History history;
    history.configure(directory.c_str());
    uint32_t active = 0;
    assert(history.append("1000", "in flight", A7682E_MESSAGE_SENDING, 0, false, &active, nullptr));
    history.protectOutgoing("1000", active);
    for (size_t i = 0; i < MAX_MESSAGES; ++i) {
        assert(history.append("1000", "other", A7682E_MESSAGE_UNREAD, i, false, nullptr, nullptr));
    }
    assert(!history.append("1000", "would overwrite", A7682E_MESSAGE_UNREAD, 0, false, nullptr, nullptr));
    for (size_t i = 1; i < MAX_CONVERSATIONS; ++i) {
        const std::string number = std::to_string(1000 + i);
        assert(history.append(number.c_str(), "other", A7682E_MESSAGE_UNREAD, i, false, nullptr, nullptr));
    }
    assert(history.append("9999", "new", A7682E_MESSAGE_UNREAD, 0, false, nullptr, nullptr));
    assert(history.identityOf("1000") != 0);
    bool missing = false;
    assert(!history.setState("1000", active, A7682E_MESSAGE_UNREAD, &missing) && !missing);
    assert(history.setState("1000", active, A7682E_MESSAGE_SENT, &missing));
    history.protectOutgoing("", 0);
    assert(history.append("1000", "now allowed", A7682E_MESSAGE_UNREAD, 0, false, nullptr, nullptr));
    assert(!history.setState("1000", active, A7682E_MESSAGE_SENT, &missing) && missing);
    uint32_t replacement = 0;
    assert(history.append("1000", "in flight", A7682E_MESSAGE_SENT, 0, false, &replacement, nullptr));
    bool found = false;
    assert(history.hasMessage("1000", replacement, found) && found);
}

static void testTrimProtectsPendingAndQueuedMessages() {
    const std::string directory = makeDirectory("sms-history-test-trim");
    History history;
    history.configure(directory.c_str());
    const uint8_t identity[] = { 1, 0, 'S', 'M' };
    uint32_t pending = 0;
    assert(history.append("1000", "pending", A7682E_MESSAGE_UNREAD, 1, true,
                          &pending, nullptr, true, identity, sizeof(identity)));
    for (unsigned i = 0; i < 52; ++i) {
        const auto text = std::to_string(i);
        assert(history.append("1000", text.c_str(), A7682E_MESSAGE_READ, i, false, nullptr, nullptr));
    }
    assert(history.protectQueued("1000"));
    assert(history.protectQueued("1000"));
    bool removed = false, deferred = false;
    assert(history.trimOne("1000", 50, removed, deferred));
    assert(!removed && deferred);
    history.unprotectQueued("1000");
    assert(history.trimOne("1000", 50, removed, deferred));
    assert(!removed && deferred);
    history.unprotectQueued("1000");
    for (unsigned i = 0; i < 3; ++i) {
        assert(history.trimOne("1000", 50, removed, deferred) && removed);
    }
    assert(history.trimOne("1000", 50, removed, deferred) && !removed && !deferred);
    const auto messages = load(history, "1000");
    assert(messages.size() == 50);
    assert(std::string(messages.front().text) == "pending");
    assert(std::string(messages[1].text) == "3");
    History reloaded;
    reloaded.configure(directory.c_str());
    assert(reloaded.indexFile("c_1000.bin", true));
    assert(load(reloaded, "1000").size() == 50);
    bool found = false;
    assert(reloaded.hasMessage("1000", pending, found) && found);
}

static void testDeleteProtectsPendingAndQueuedMessages() {
    const std::string directory = makeDirectory("sms-history-test-delete");
    History history;
    history.configure(directory.c_str());
    const uint8_t identity[] = { 1, 0, 'S', 'M' };
    uint32_t pending = 0;
    assert(history.append("1000", "pending", A7682E_MESSAGE_UNREAD, 1, true,
                          &pending, nullptr, true, identity, sizeof(identity)));
    assert(history.append("1000", "sent", A7682E_MESSAGE_SENT, 0, false, nullptr, nullptr));
    bool protectedResult = false;
    assert(history.deletionProtected("1000", protectedResult) && protectedResult);
    assert(history.deleteOne("1000") == History::DeleteResult::Protected);
    assert(history.finishIncoming("1000", pending));
    assert(history.protectQueued("1000"));
    assert(history.deletionProtected("1000", protectedResult) && protectedResult);
    assert(history.deleteOne("1000") == History::DeleteResult::Protected);
    history.unprotectQueued("1000");
    assert(history.deletionProtected("1000", protectedResult) && !protectedResult);
    assert(history.deleteOne("1000") == History::DeleteResult::Removed);
    History restarted;
    restarted.configure(directory.c_str());
    assert(restarted.indexFile("c_1000.bin", true));
    assert(restarted.deleteOne("1000") == History::DeleteResult::Removed);
    assert(restarted.deleteOne("1000") == History::DeleteResult::Done);
    assert(restarted.identityOf("1000") == 0);
    assert(!std::filesystem::exists(std::filesystem::path(directory) / "c_1000.bin"));
    assert(!std::filesystem::exists(std::filesystem::path(directory) / "c_1000.bin.pdu"));
}

static void testMarkReadStopsAtTheLastShownMessage() {
    const std::string directory = makeDirectory("sms-history-test-mark-read");
    History history;
    history.configure(directory.c_str());
    uint32_t shown = 0;
    assert(history.append("1000", "shown", A7682E_MESSAGE_UNREAD, 1, false, &shown, nullptr));
    assert(history.append("1000", "arrived later", A7682E_MESSAGE_UNREAD, 2, false, nullptr, nullptr));
    assert(history.markRead("1000", shown));
    const auto messages = load(history, "1000");
    assert(messages.size() == 2);
    assert(messages[0].state == A7682E_MESSAGE_READ && messages[1].state == A7682E_MESSAGE_UNREAD);

    // A conversation that replaced the shown one stays unread
    while (history.deleteOne("1000") == History::DeleteResult::Removed) {}
    assert(history.identityOf("1000") == 0);
    assert(history.append("1000", "replacement", A7682E_MESSAGE_UNREAD, 3, false, nullptr, nullptr));
    assert(history.markRead("1000", shown));
    assert(load(history, "1000")[0].state == A7682E_MESSAGE_UNREAD);
}

static void testReplacedConversationHasAnotherIdentity() {
    const std::string directory = makeDirectory("sms-history-test-identity");
    History history;
    history.configure(directory.c_str());
    A7682eConversation conversation {};
    size_t count = 0;
    assert(history.append("1000", "first", A7682E_MESSAGE_UNREAD, 1, false, nullptr, nullptr));
    history.conversations(&conversation, 1, &count);
    const uint32_t original = conversation.identity;
    assert(count == 1 && original != 0 && original == history.identityOf("1000"));
    assert(history.append("1000", "second", A7682E_MESSAGE_UNREAD, 2, false, nullptr, nullptr));
    history.conversations(&conversation, 1, &count);
    assert(conversation.identity == original);
    while (history.deleteOne("1000") == History::DeleteResult::Removed) {}
    assert(history.append("1000", "replacement", A7682E_MESSAGE_UNREAD, 3, false, nullptr, nullptr));
    history.conversations(&conversation, 1, &count);
    assert(count == 1 && conversation.identity != 0 && conversation.identity != original);
}

static void testQueuedConversationsCannotBeEvicted() {
    const std::string directory = makeDirectory("sms-history-test-queued-eviction");
    History history;
    history.configure(directory.c_str());
    for (size_t i = 0; i < MAX_CONVERSATIONS; ++i) {
        const auto number = std::to_string(1000 + i);
        assert(history.append(number.c_str(), "message", A7682E_MESSAGE_READ, i, false, nullptr, nullptr));
    }
    assert(history.protectQueued("1000"));
    assert(history.protectQueued("1001"));
    assert(history.append("9999", "new", A7682E_MESSAGE_READ, 0, false, nullptr, nullptr));
    assert(history.identityOf("1000") != 0 && history.identityOf("1001") != 0);
    assert(history.identityOf("1002") == 0);
    history.unprotectQueued("1000");
    assert(history.append("9998", "new", A7682E_MESSAGE_READ, 0, false, nullptr, nullptr));
    assert(history.identityOf("1000") == 0 && history.identityOf("1001") != 0);
}

int main() {
    testKeepsOnly200MessagesPerConversationAndSurvivesReload();
    testConversationsAreSeparateAndOrdered();
    testStatesAndUnreadAreStored();
    testDuplicateReceivedMessagesAreIgnored();
    testOpenErrorIsNotMissingConversation();
    testDamagedSlotIsSkippedAndReused();
    testInterruptedAppendPreservesRetainedMessages();
    testJournalRestoresAdjacentRecords();
    testIndexedPduParsing();
    testPendingIdentityRetiredAfterDelete();
    testPendingConversationsCannotBeEvicted();
    testReconcilePendingSlots();
    testActiveOutgoingRetentionAndMissingResult();
    testTrimProtectsPendingAndQueuedMessages();
    testDeleteProtectsPendingAndQueuedMessages();
    testMarkReadStopsAtTheLastShownMessage();
    testReplacedConversationHasAnotherIdentity();
    testQueuedConversationsCannotBeEvicted();
}
