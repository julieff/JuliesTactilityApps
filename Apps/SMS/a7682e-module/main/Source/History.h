// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Persistent SMS history. It only depends on the C library so it can be tested on a host.
//
// Every conversation is one file of fixed-size slots that is used as a ring: a conversation never
// exposes more than A7682E_HISTORY_MESSAGES_PER_CONVERSATION messages. One extra slot is
// retained so an interrupted append never overwrites a message in the current visible history.

#include <a7682e/messages.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace a7682e_history {

constexpr uint32_t MAGIC = 0x534D5332;
constexpr size_t MAX_MESSAGES = A7682E_HISTORY_MESSAGES_PER_CONVERSATION;
constexpr size_t RING_SLOTS = MAX_MESSAGES + 1;
constexpr size_t MAX_CONVERSATIONS = A7682E_HISTORY_CONVERSATIONS;
constexpr size_t FILE_NAME_MAX = 48;
constexpr size_t PATH_MAX_LENGTH = 224;
// A damaged file can hold more slots than a ring may: slots beyond this are ignored
constexpr size_t MAX_SLOTS_READ = MAX_MESSAGES + 8;
constexpr size_t JOURNAL_SECTOR_SIZE = 4096;
constexpr size_t IDENTITY_MAX = 260;
constexpr uint32_t JOURNAL_MAGIC = 0x534D4A31;
constexpr const char* JOURNAL_FILE = "sms-append.journal";

struct JournalHeader {
    uint32_t magic;
    uint32_t offset;
    uint32_t length;
    uint32_t originalSize;
    uint32_t checksum;
    uint8_t prepared;
    uint8_t committed;
    char file[FILE_NAME_MAX + 4];
};

struct IdentityRecord {
    uint32_t magic;
    uint32_t length;
    uint32_t checksum;
    uint8_t data[IDENTITY_MAX];
};

struct Locks {
    void* context = nullptr;
    void (*lock)(void*) = nullptr;
    void (*unlock)(void*) = nullptr;
};

struct Record {
    uint32_t magic;
    uint32_t id;
    uint32_t fingerprint;
    uint32_t checksum;
    uint8_t state;
    uint8_t reserved[3];
    char number[A7682E_PHONE_NUMBER_MAX + 1];
    char text[A7682E_MESSAGE_MAX + 1];
};

constexpr size_t RECORD_SIZE = sizeof(Record);

inline uint32_t hashBytes(uint32_t hash, const void* data, size_t size) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (size_t i = 0; i < size; ++i) hash = (hash ^ bytes[i]) * 16777619U;
    return hash;
}

inline uint32_t fingerprintOf(const char* text) {
    return hashBytes(2166136261U, text, std::strlen(text));
}

inline bool syncFile(FILE* file) {
    if (std::fflush(file) != 0) return false;
#ifdef _WIN32
    return _commit(_fileno(file)) == 0;
#else
    return fsync(fileno(file)) == 0;
#endif
}

inline bool truncateFile(FILE* file, uint32_t size) {
#ifdef _WIN32
    return _chsize_s(_fileno(file), size) == 0;
#else
    return ftruncate(fileno(file), static_cast<off_t>(size)) == 0;
#endif
}

inline uint32_t checksumOf(const Record& record) {
    // The state is left out so that it can be changed in place with a one-byte write.
    // Only the direction is covered, and a state change never changes it.
    const uint8_t outgoing = a7682e_message_is_outgoing(record.state) ? 1 : 0;
    uint32_t hash = 2166136261U;
    hash = hashBytes(hash, &record.id, sizeof(record.id));
    hash = hashBytes(hash, &record.fingerprint, sizeof(record.fingerprint));
    hash = hashBytes(hash, &outgoing, sizeof(outgoing));
    hash = hashBytes(hash, record.number, sizeof(record.number));
    hash = hashBytes(hash, record.text, sizeof(record.text));
    return hash;
}

inline bool isValid(const Record& record) {
    return record.magic == MAGIC && record.state <= A7682E_MESSAGE_UNKNOWN &&
           record.number[sizeof(record.number) - 1] == '\0' &&
           record.text[sizeof(record.text) - 1] == '\0' && record.checksum == checksumOf(record);
}

/** The file name of a conversation: letters, digits and '+' are kept, anything else becomes '_'. */
inline void fileNameFor(const char* number, char* out, size_t capacity) {
    size_t length = 0;
    const char* prefix = "c_";
    for (; prefix[length] != '\0' && length + 1 < capacity; ++length) out[length] = prefix[length];
    for (size_t i = 0; number[i] != '\0' && i < A7682E_PHONE_NUMBER_MAX && length + 5 < capacity; ++i) {
        const char c = number[i];
        out[length++] = (std::isalnum(static_cast<unsigned char>(c)) || c == '+') ? c : '_';
    }
    const char* suffix = ".bin";
    for (size_t i = 0; suffix[i] != '\0' && length + 1 < capacity; ++i) out[length++] = suffix[i];
    out[length] = '\0';
}

inline bool isConversationFileName(const char* name) {
    const size_t length = std::strlen(name);
    return length > 6 && length < FILE_NAME_MAX && std::strncmp(name, "c_", 2) == 0 &&
           std::strcmp(name + length - 4, ".bin") == 0;
}

inline bool isIdentityFileName(const char* name) {
    const size_t length = std::strlen(name);
    if (length <= 4 || length >= FILE_NAME_MAX + 4 || std::strcmp(name + length - 4, ".pdu") != 0) return false;
    char conversation[FILE_NAME_MAX];
    std::memcpy(conversation, name, length - 4);
    conversation[length - 4] = '\0';
    return isConversationFileName(conversation);
}

class History {
public:
    enum class DeleteResult { Done, Removed, Protected, Error };
    struct Summary {
        bool used;
        char file[FILE_NAME_MAX];
        char number[A7682E_PHONE_NUMBER_MAX + 1];
        uint32_t lastId;
        uint32_t identity;
        uint32_t count;
        uint32_t unread;
        uint32_t pending;
        uint8_t lastState;
        char preview[A7682E_PREVIEW_MAX + 1];
    };

    void setLocks(const Locks& newLocks) { locks = newLocks; }

    void clearQueuedProtection() {
        lock();
        std::memset(queuedProtection, 0, sizeof(queuedProtection));
        unlock();
    }

    bool protectQueued(const char* number) {
        char name[FILE_NAME_MAX];
        fileNameFor(number, name, sizeof(name));
        lock();
        for (auto& entry : queuedProtection) {
            if (entry.count != 0 && std::strcmp(entry.file, name) == 0) {
                ++entry.count;
                unlock();
                return true;
            }
        }
        for (auto& entry : queuedProtection) {
            if (entry.count == 0) {
                std::snprintf(entry.file, sizeof(entry.file), "%s", name);
                entry.count = 1;
                unlock();
                return true;
            }
        }
        unlock();
        return false;
    }

    void unprotectQueued(const char* number) {
        char name[FILE_NAME_MAX];
        fileNameFor(number, name, sizeof(name));
        lock();
        for (auto& entry : queuedProtection) {
            if (entry.count != 0 && std::strcmp(entry.file, name) == 0) {
                if (--entry.count == 0) entry.file[0] = '\0';
                break;
            }
        }
        unlock();
    }

    /** Forgets all conversations and uses @a newDirectory, which must exist. */
    void configure(const char* newDirectory) {
        lock();
        std::snprintf(directory, sizeof(directory), "%s", newDirectory);
        std::memset(table, 0, sizeof(table));
        std::memset(pendingRefresh, 0, sizeof(pendingRefresh));
        nextId = 1;
        unlock();
        bump();
    }

    /**
     * Adds a conversation file that exists in the directory to the index.
     * @param failSending sending messages that a previous run never finished are marked unknown
     */
    bool indexFile(const char* fileName, bool failSending) {
        if (!recoverJournal()) return false;
        if (!isConversationFileName(fileName)) return false;
        if (failSending) {
            FILE* file = open(fileName, "r+b");
            if (file == nullptr) return false;
            const bool marked = markSendingFailed(file, fileName);
            const bool closed = std::fclose(file) == 0;
            if (!marked || !closed) return false;
        }
        return refresh(fileName);
    }

    /**
     * Stores a message in the conversation with @a number.
     * @param duplicate set when @a dedupe is true and the conversation has the message already, in which case nothing is stored
     * @return false when the message couldn't be stored
     */
    bool append(const char* number, const char* text, uint8_t state, uint32_t fingerprint,
                bool dedupe, uint32_t* outId, bool* duplicate, bool pendingOnly = false,
                const uint8_t* identity = nullptr, size_t identityLength = 0) {
        if (!recoverJournal()) return false;
        if (pendingOnly && (identity == nullptr || identityLength == 0 || identityLength > IDENTITY_MAX)) return false;
        if (duplicate != nullptr) *duplicate = false;
        char fileName[FILE_NAME_MAX];
        fileNameFor(number, fileName, sizeof(fileName));
        if (!canAddConversation(fileName)) return false;
        if (!canRememberRefresh(fileName)) return false;
        FILE* file = open(fileName, "r+b");
        if (file == nullptr && errno == ENOENT) file = open(fileName, "w+b");
        if (file == nullptr) return false;

        size_t slotCount = 0;
        size_t freeSlot = SIZE_MAX;
        size_t oldestSlot = 0;
        uint32_t oldestId = UINT32_MAX;
        bool oldestPending = false;
        bool found = false;
        bool identityError = false;
        const bool readable = forEachSlot(file, [&](size_t index, const Record& record, bool valid) {
            slotCount = index + 1;
            if (index >= RING_SLOTS) return;
            if (!valid) {
                if (freeSlot == SIZE_MAX) freeSlot = index;
                return;
            }
            if (dedupe && !a7682e_message_is_outgoing(state) && !a7682e_message_is_outgoing(record.state) &&
                (!pendingOnly || record.reserved[0] == 1) &&
                record.fingerprint == fingerprint && std::strcmp(record.number, number) == 0 &&
                std::strcmp(record.text, text) == 0) {
                bool equal = true;
                if (pendingOnly && !sameIdentity(fileName, index, identity, identityLength, equal)) {
                    identityError = true;
                } else if (equal) {
                    found = true;
                    if (outId != nullptr) *outId = record.id;
                }
            }
            if (record.id < oldestId) {
                oldestId = record.id;
                oldestSlot = index;
                oldestPending = record.reserved[0] == 1 ||
                                (record.id == protectedId && std::strcmp(fileName, protectedFile) == 0);
            }
        });
        if (!readable || identityError) {
            std::fclose(file);
            return false;
        }
        if (found) {
            std::fclose(file);
            if (!refresh(fileName)) {
                rememberRefresh(fileName);
                return false;
            }
            if (duplicate != nullptr) *duplicate = true;
            return true;
        }

        size_t slot = freeSlot;
        if (slot == SIZE_MAX) {
            if (slotCount >= RING_SLOTS && oldestPending) {
                std::fclose(file);
                return false;
            }
            slot = slotCount < RING_SLOTS ? slotCount : oldestSlot;
        }

        Record record {};
        record.magic = MAGIC;
        record.id = allocateId();
        if (outId != nullptr) *outId = record.id;
        record.fingerprint = fingerprint;
        record.state = state;
        record.reserved[0] = pendingOnly ? 1 : 0;
        std::snprintf(record.number, sizeof(record.number), "%s", number);
        std::snprintf(record.text, sizeof(record.text), "%s", text);
        record.checksum = checksumOf(record);

        if (pendingOnly && !writeIdentity(fileName, slot, identity, identityLength)) {
            std::fclose(file);
            return false;
        }
        if (!prepareJournal(file, fileName, slot * RECORD_SIZE, RECORD_SIZE)) {
            std::fclose(file);
            return false;
        }
        const bool written = std::fseek(file, static_cast<long>(slot * RECORD_SIZE), SEEK_SET) == 0 &&
                             std::fwrite(&record, RECORD_SIZE, 1, file) == 1 && syncFile(file);
        const bool closed = std::fclose(file) == 0;
        if (!written || !closed) return false;
        if (!commitJournal()) return false;
        refreshOrRemember(fileName);
        return true;
    }

    /** Checks whether an append whose result was uncertain committed this ID. */
    bool hasMessage(const char* number, uint32_t id, bool& found) {
        found = false;
        if (!recoverJournal()) return false;
        char fileName[FILE_NAME_MAX];
        fileNameFor(number, fileName, sizeof(fileName));
        FILE* file = open(fileName, "rb");
        if (file == nullptr) return errno == ENOENT;
        const bool readable = forEachSlot(file, [&](size_t, const Record& record, bool valid) {
            if (valid && record.id == id) found = true;
        });
        const bool closed = std::fclose(file) == 0;
        if (readable && closed && found) refreshOrRemember(fileName);
        return readable && closed;
    }

    /** Retires the deduplication marker after the modem confirms deletion. */
    bool finishIncoming(const char* number, uint32_t id) {
        if (!recoverJournal()) return false;
        char fileName[FILE_NAME_MAX];
        fileNameFor(number, fileName, sizeof(fileName));
        FILE* file = open(fileName, "r+b");
        if (file == nullptr) return false;
        size_t target = SIZE_MAX;
        const bool readable = forEachSlot(file, [&](size_t index, const Record& record, bool valid) {
            if (valid && record.id == id && !a7682e_message_is_outgoing(record.state)) target = index;
        });
        if (!readable || target == SIZE_MAX || !prepareJournal(file, fileName, target * RECORD_SIZE, RECORD_SIZE)) {
            std::fclose(file);
            return false;
        }
        const uint8_t cleared = 0;
        const bool written = std::fseek(file, static_cast<long>(target * RECORD_SIZE + offsetof(Record, reserved)), SEEK_SET) == 0 &&
            std::fwrite(&cleared, 1, 1, file) == 1 && syncFile(file);
        const bool closed = std::fclose(file) == 0;
        if (!written || !closed || !commitJournal()) return false;
        refreshOrRemember(fileName);
        return true;
    }

    /** Reads the newest messages of a conversation, oldest first. Returns false when it can't be read. */
    bool messages(const char* number, A7682eMessage* out, size_t capacity, size_t* count) {
        *count = 0;
        if (!recoverJournal()) return false;
        char fileName[FILE_NAME_MAX];
        fileNameFor(number, fileName, sizeof(fileName));
        FILE* file = open(fileName, "rb");
        if (file == nullptr) return errno == ENOENT;

        struct Slot { uint32_t id; uint32_t index; };
        Slot slots[MAX_SLOTS_READ];
        size_t slotCount = 0;
        const bool readable = forEachSlot(file, [&](size_t index, const Record& record, bool valid) {
            if (valid && slotCount < MAX_SLOTS_READ) {
                slots[slotCount++] = { record.id, static_cast<uint32_t>(index) };
            }
        });
        if (!readable) {
            std::fclose(file);
            return false;
        }
        std::sort(slots, slots + slotCount, [](const Slot& a, const Slot& b) { return a.id < b.id; });
        const size_t limit = std::min(capacity, MAX_MESSAGES);
        const size_t first = slotCount > limit ? slotCount - limit : 0;
        bool ok = true;
        for (size_t i = first; i < slotCount && ok; ++i) {
            Record record {};
            ok = std::fseek(file, static_cast<long>(slots[i].index * RECORD_SIZE), SEEK_SET) == 0 &&
                 std::fread(&record, RECORD_SIZE, 1, file) == 1 && isValid(record);
            if (!ok) break;
            A7682eMessage& message = out[(*count)++];
            message.id = record.id;
            message.state = record.state;
            std::snprintf(message.text, sizeof(message.text), "%s", record.text);
        }
        std::fclose(file);
        return ok;
    }

    /** Marks the received messages of a conversation up to and including lastId as read. */
    bool markRead(const char* number, uint32_t lastId) {
        if (!recoverJournal()) return false;
        char fileName[FILE_NAME_MAX];
        fileNameFor(number, fileName, sizeof(fileName));
        if (!canRememberRefresh(fileName)) return false;
        FILE* file = open(fileName, "r+b");
        if (file == nullptr) return errno == ENOENT;
        size_t indexes[MAX_SLOTS_READ];
        size_t unread = 0;
        const bool readable = forEachSlot(file, [&](size_t index, const Record& record, bool valid) {
            if (valid && record.state == A7682E_MESSAGE_UNREAD && record.id <= lastId && unread < MAX_SLOTS_READ) {
                indexes[unread++] = index;
            }
        });
        bool ok = readable;
        for (size_t i = 0; i < unread && ok; ++i) {
            ok = transactionalWriteState(file, fileName, indexes[i], A7682E_MESSAGE_READ);
        }
        ok = (std::fclose(file) == 0) && ok;
        if (unread > 0) refreshOrRemember(fileName);
        return ok;
    }

    /** Changes the state of one message, which keeps its direction. */
    bool setState(const char* number, uint32_t id, uint8_t state, bool* missing = nullptr) {
        if (missing != nullptr) *missing = false;
        if (!recoverJournal()) return false;
        char fileName[FILE_NAME_MAX];
        fileNameFor(number, fileName, sizeof(fileName));
        if (!canRememberRefresh(fileName)) return false;
        FILE* file = open(fileName, "r+b");
        if (file == nullptr) {
            if (missing != nullptr && errno == ENOENT) *missing = true;
            return false;
        }
        size_t target = SIZE_MAX;
        bool sameDirection = false;
        const bool readable = forEachSlot(file, [&](size_t index, const Record& record, bool valid) {
            if (valid && record.id == id) {
                target = index;
                sameDirection = a7682e_message_is_outgoing(record.state) == a7682e_message_is_outgoing(state);
            }
        });
        bool ok = readable && target != SIZE_MAX && sameDirection &&
                  transactionalWriteState(file, fileName, target, state);
        const bool closed = std::fclose(file) == 0;
        if (missing != nullptr && readable && closed && target == SIZE_MAX) *missing = true;
        ok = closed && ok;
        if (ok) refreshOrRemember(fileName);
        return ok;
    }

    /** Retry index updates for records already committed to disk. Caller holds the file lock. */
    bool recoverRefreshes() {
        if (!recoverJournal()) return false;
        bool ok = true;
        for (auto& name : pendingRefresh) {
            if (name[0] == '\0') continue;
            if (refresh(name)) name[0] = '\0';
            else ok = false;
        }
        return ok;
    }

    /** Caller holds the file lock while an outgoing record is in flight. */
    void protectOutgoing(const char* number, uint32_t id) {
        if (id == 0) {
            protectedFile[0] = '\0';
            protectedId = 0;
            return;
        }
        fileNameFor(number, protectedFile, sizeof(protectedFile));
        protectedId = id;
    }

    /**
     * Clear markers for the same store and modem slot when that slot is empty
     * or now has another PDU. Legacy identities have no store and are left alone.
     */
    bool reconcileSlot(const char* storage, unsigned slot, const uint8_t* identity,
                       size_t identityLength, const std::atomic<bool>* stop = nullptr,
                       bool* ambiguousLegacy = nullptr) {
        if (ambiguousLegacy != nullptr) *ambiguousLegacy = false;
        if (storage == nullptr || storage[0] == '\0' || storage[1] == '\0' || storage[2] != '\0' ||
            slot == 0 || slot > 65535 || (identity == nullptr && identityLength != 0)) return false;
        if (!recoverJournal()) return false;
        for (size_t i = 0; i < MAX_CONVERSATIONS; ++i) {
            if (stop != nullptr && stop->load()) return false;
            Summary entry {};
            lock();
            entry = table[i];
            unlock();
            if (!entry.used || entry.pending == 0) continue;
            FILE* file = open(entry.file, "rb");
            if (file == nullptr) return false;
            uint32_t stale[MAX_SLOTS_READ] {};
            size_t staleCount = 0;
            bool identityOk = true;
            const bool readable = forEachSlot(file, [&](size_t index, const Record& record, bool valid) {
                if (stop != nullptr && stop->load()) {
                    identityOk = false;
                    return;
                }
                if (!identityOk || !valid || a7682e_message_is_outgoing(record.state) || record.reserved[0] != 1) return;
                IdentityRecord saved {};
                if (!readIdentity(entry.file, index, saved)) {
                    identityOk = false;
                    return;
                }
                if (ambiguousLegacy != nullptr && identity != nullptr && saved.length >= 4 &&
                    saved.data[2] == 0 && saved.data[3] == 0 &&
                    (static_cast<unsigned>(saved.data[0]) | (static_cast<unsigned>(saved.data[1]) << 8)) == slot &&
                    saved.length == identityLength &&
                    std::memcmp(saved.data + 4, identity + 4, identityLength - 4) == 0) {
                    *ambiguousLegacy = true;
                }
                if (saved.length < 4 || saved.data[0] != static_cast<uint8_t>(storage[0]) ||
                    saved.data[1] != static_cast<uint8_t>(storage[1]) ||
                    (static_cast<unsigned>(saved.data[2]) | (static_cast<unsigned>(saved.data[3]) << 8)) != slot) return;
                if (identity == nullptr || saved.length != identityLength ||
                    std::memcmp(saved.data, identity, identityLength) != 0) {
                    stale[staleCount++] = record.id;
                }
            });
            const bool closed = std::fclose(file) == 0;
            if (!readable || !closed || !identityOk) return false;
            for (size_t j = 0; j < staleCount; ++j) {
                if (stop != nullptr && stop->load()) return false;
                if (!finishIncoming(entry.number, stale[j])) return false;
            }
        }
        return true;
    }

    /** Restores an interrupted incoming append before indexing or writing history. */
    bool recoverJournal() {
        FILE* journal = open(JOURNAL_FILE, "rb");
        if (journal == nullptr) return errno == ENOENT;
        JournalHeader header {};
        const size_t headerRead = std::fread(&header, 1, sizeof(header), journal);
        if (headerRead < sizeof(header) || header.prepared == 0) {
            if (std::ferror(journal)) {
                std::fclose(journal);
                return false;
            }
            const bool closed = std::fclose(journal) == 0;
            char path[PATH_MAX_LENGTH + FILE_NAME_MAX];
            return closed && pathFor(JOURNAL_FILE, path, sizeof(path)) && std::remove(path) == 0;
        }
        bool ok = header.magic == JOURNAL_MAGIC && header.prepared == 1 && header.committed <= 1 &&
                  header.file[sizeof(header.file) - 1] == '\0' &&
                  (isConversationFileName(header.file) || isIdentityFileName(header.file)) &&
                  std::strchr(header.file, '/') == nullptr && std::strchr(header.file, '\\') == nullptr &&
                  header.length <= 2 * JOURNAL_SECTOR_SIZE && header.offset <= header.originalSize &&
                  header.length <= header.originalSize - header.offset;
        uint32_t hash = journalHash(header);
        unsigned char buffer[512];
        uint32_t remaining = header.length;
        while (ok && remaining > 0) {
            const size_t amount = std::min(static_cast<size_t>(remaining), sizeof(buffer));
            ok = std::fread(buffer, 1, amount, journal) == amount;
            if (ok) hash = hashBytes(hash, buffer, amount);
            remaining -= static_cast<uint32_t>(amount);
        }
        ok = ok && hash == header.checksum && std::fgetc(journal) == EOF && !std::ferror(journal);
        if (ok && header.committed == 0) {
            FILE* file = open(header.file, "r+b");
            if (file == nullptr) ok = false;
            else {
                ok = std::fseek(journal, static_cast<long>(sizeof(header)), SEEK_SET) == 0 &&
                     std::fseek(file, static_cast<long>(header.offset), SEEK_SET) == 0;
                remaining = header.length;
                while (ok && remaining > 0) {
                    const size_t amount = std::min(static_cast<size_t>(remaining), sizeof(buffer));
                    ok = std::fread(buffer, 1, amount, journal) == amount &&
                         std::fwrite(buffer, 1, amount, file) == amount;
                    remaining -= static_cast<uint32_t>(amount);
                }
                ok = ok && std::fflush(file) == 0 && truncateFile(file, header.originalSize) && syncFile(file);
                ok = (std::fclose(file) == 0) && ok;
            }
        }
        ok = (std::fclose(journal) == 0) && ok;
        if (!ok) return false;
        char path[PATH_MAX_LENGTH + FILE_NAME_MAX + 4];
        return pathFor(JOURNAL_FILE, path, sizeof(path)) && std::remove(path) == 0;
    }

    /** The conversations, most recently active first. Only reads memory. */
    void conversations(A7682eConversation* out, size_t capacity, size_t* count) {
        size_t used = 0;
        lock();
        for (const auto& entry : table) {
            if (!entry.used || capacity == 0) continue;
            size_t position = 0;
            while (position < used && out[position].last_id > entry.lastId) ++position;
            if (position >= capacity) continue;
            if (used < capacity) ++used;
            for (size_t i = used - 1; i > position; --i) out[i] = out[i - 1];
            A7682eConversation& conversation = out[position];
            std::snprintf(conversation.number, sizeof(conversation.number), "%s", entry.number);
            conversation.identity = entry.identity;
            conversation.last_id = entry.lastId;
            conversation.count = entry.count;
            conversation.unread = entry.unread;
            conversation.last_state = entry.lastState;
            std::snprintf(conversation.preview, sizeof(conversation.preview), "%s", entry.preview);
        }
        unlock();
        *count = used;
    }

    /** The number of the conversation in a table position, which stays the same until the conversation is removed. */
    bool numberAt(size_t position, char* out, size_t capacity) {
        bool found = false;
        lock();
        if (position < MAX_CONVERSATIONS && table[position].used) {
            std::snprintf(out, capacity, "%s", table[position].number);
            found = true;
        }
        unlock();
        return found;
    }

    /** The table position of a conversation, or SIZE_MAX. */
    size_t positionOf(const char* number) {
        char fileName[FILE_NAME_MAX];
        fileNameFor(number, fileName, sizeof(fileName));
        size_t position = SIZE_MAX;
        lock();
        for (size_t i = 0; i < MAX_CONVERSATIONS; ++i) {
            if (table[i].used && std::strcmp(table[i].file, fileName) == 0) position = i;
        }
        unlock();
        return position;
    }

    /** The caller holds the file lock. Each call removes at most one eligible record. */
    bool trimOne(const char* number, size_t limit, bool& removed, bool& deferred) {
        removed = false;
        deferred = false;
        if (!recoverJournal()) return false;
        char fileName[FILE_NAME_MAX];
        fileNameFor(number, fileName, sizeof(fileName));
        lock();
        const bool protectedConversation = queuedProtectedLocked(fileName);
        unlock();
        FILE* file = open(fileName, "r+b");
        if (file == nullptr) return errno == ENOENT;
        size_t count = 0;
        size_t oldest = SIZE_MAX;
        uint32_t oldestId = UINT32_MAX;
        const bool readable = forEachSlot(file, [&](size_t index, const Record& record, bool valid) {
            if (!valid) return;
            ++count;
            const bool protectedRecord = protectedConversation || record.reserved[0] == 1 ||
                (record.id == protectedId && std::strcmp(fileName, protectedFile) == 0);
            if (!protectedRecord && record.id < oldestId) {
                oldest = index;
                oldestId = record.id;
            }
        });
        bool ok = readable;
        if (ok && count > limit) {
            if (oldest == SIZE_MAX) {
                deferred = true;
            } else {
                const uint32_t invalid = 0;
                ok = prepareJournal(file, fileName, oldest * RECORD_SIZE, RECORD_SIZE) &&
                     std::fseek(file, static_cast<long>(oldest * RECORD_SIZE), SEEK_SET) == 0 &&
                     std::fwrite(&invalid, sizeof(invalid), 1, file) == 1 && syncFile(file) && commitJournal();
                removed = ok;
            }
        }
        ok = std::fclose(file) == 0 && ok;
        if (removed) refreshOrRemember(fileName);
        return ok;
    }

    /** The caller holds the file lock and blocks new sends to this conversation. */
    bool deletionProtected(const char* number, bool& protectedResult) {
        protectedResult = false;
        if (!recoverJournal()) return false;
        char fileName[FILE_NAME_MAX];
        fileNameFor(number, fileName, sizeof(fileName));
        lock();
        protectedResult = queuedProtectedLocked(fileName);
        unlock();
        if (protectedResult || std::strcmp(fileName, protectedFile) == 0) {
            protectedResult = true;
            return true;
        }
        FILE* file = open(fileName, "rb");
        if (file == nullptr) return errno == ENOENT;
        bool damaged = false;
        const bool ok = forEachSlot(file, [&](size_t, const Record& record, bool valid) {
            if (valid && (record.reserved[0] == 1 || record.state == A7682E_MESSAGE_SENDING))
                protectedResult = true;
            if (!valid && record.magic != 0) damaged = true;
        });
        return std::fclose(file) == 0 && ok && !damaged;
    }

    /** The caller holds the file lock and blocks new sends to this conversation. */
    DeleteResult deleteOne(const char* number) {
        if (!recoverJournal()) return DeleteResult::Error;
        char fileName[FILE_NAME_MAX];
        fileNameFor(number, fileName, sizeof(fileName));
        lock();
        const bool queued = queuedProtectedLocked(fileName);
        unlock();
        if (queued || std::strcmp(fileName, protectedFile) == 0) return DeleteResult::Protected;
        FILE* file = open(fileName, "r+b");
        if (file == nullptr && errno != ENOENT) return DeleteResult::Error;
        size_t count = 0;
        size_t first = SIZE_MAX;
        bool pending = false;
        bool damaged = false;
        bool ok = true;
        if (file != nullptr) {
            ok = forEachSlot(file, [&](size_t index, const Record& record, bool valid) {
                if (!valid) {
                    if (record.magic != 0) damaged = true;
                    return;
                }
                ++count;
                if (first == SIZE_MAX) first = index;
                if (record.reserved[0] == 1 || record.state == A7682E_MESSAGE_SENDING) pending = true;
            });
            if (ok && !pending && !damaged && count > 0) {
                const uint32_t invalid = 0;
                ok = prepareJournal(file, fileName, first * RECORD_SIZE, RECORD_SIZE) &&
                     std::fseek(file, static_cast<long>(first * RECORD_SIZE), SEEK_SET) == 0 &&
                     std::fwrite(&invalid, sizeof(invalid), 1, file) == 1 && syncFile(file) && commitJournal();
            }
            ok = std::fclose(file) == 0 && ok;
        }
        if (!ok || damaged) return DeleteResult::Error;
        if (pending) return DeleteResult::Protected;
        if (count > 0) {
            if (count > 1) refreshOrRemember(fileName);
            return DeleteResult::Removed;
        }

        char path[PATH_MAX_LENGTH + FILE_NAME_MAX + 4];
        if (!pathFor(fileName, path, sizeof(path)) || (std::remove(path) != 0 && errno != ENOENT))
            return DeleteResult::Error;
        char identity[FILE_NAME_MAX + 4];
        if (!identityName(fileName, identity, sizeof(identity)) || !pathFor(identity, path, sizeof(path)) ||
            (std::remove(path) != 0 && errno != ENOENT)) return DeleteResult::Error;
        lock();
        for (auto& entry : table) {
            if (entry.used && std::strcmp(entry.file, fileName) == 0) entry = Summary {};
        }
        unlock();
        bump();
        return DeleteResult::Done;
    }

    uint32_t identityOf(const char* number) {
        uint32_t identity = 0;
        lock();
        for (const auto& entry : table) {
            if (entry.used && std::strcmp(entry.number, number) == 0) {
                identity = entry.identity;
                break;
            }
        }
        unlock();
        return identity;
    }

    /** Changes with every change of the stored messages */
    uint32_t revision() const { return revisionCounter.load(); }

private:
    Locks locks;
    char directory[PATH_MAX_LENGTH] {};
    Summary table[MAX_CONVERSATIONS] {};
    char pendingRefresh[MAX_CONVERSATIONS][FILE_NAME_MAX] {};
    uint32_t nextId = 1;
    uint32_t nextIdentity = 1;
    char protectedFile[FILE_NAME_MAX] {};
    uint32_t protectedId = 0;
    struct QueuedProtection {
        char file[FILE_NAME_MAX];
        unsigned count;
    };
    QueuedProtection queuedProtection[MAX_CONVERSATIONS] {};
    std::atomic<uint32_t> revisionCounter { 0 };

    void lock() { if (locks.lock != nullptr) locks.lock(locks.context); }
    void unlock() { if (locks.unlock != nullptr) locks.unlock(locks.context); }
    void bump() { revisionCounter.fetch_add(1); }

    bool queuedProtectedLocked(const char* fileName) const {
        for (const auto& entry : queuedProtection) {
            if (entry.count != 0 && std::strcmp(entry.file, fileName) == 0) return true;
        }
        return false;
    }

    bool canAddConversation(const char* fileName) {
        bool available = false;
        lock();
        for (const auto& entry : table) {
            if (!entry.used || std::strcmp(entry.file, fileName) == 0 ||
                (entry.pending == 0 && std::strcmp(entry.file, protectedFile) != 0 &&
                 !queuedProtectedLocked(entry.file))) {
                available = true;
                break;
            }
        }
        unlock();
        return available;
    }

    static bool identityName(const char* fileName, char* out, size_t capacity) {
        const int length = std::snprintf(out, capacity, "%s.pdu", fileName);
        return length > 0 && static_cast<size_t>(length) < capacity;
    }

    bool readIdentity(const char* fileName, size_t slot, IdentityRecord& record) {
        char name[FILE_NAME_MAX + 4];
        if (!identityName(fileName, name, sizeof(name))) return false;
        FILE* file = open(name, "rb");
        if (file == nullptr) return false;
        const bool ok = std::fseek(file, static_cast<long>(slot * sizeof(record)), SEEK_SET) == 0 &&
                        std::fread(&record, sizeof(record), 1, file) == 1 &&
                        record.magic == JOURNAL_MAGIC && record.length <= IDENTITY_MAX &&
                        record.checksum == hashBytes(2166136261U, record.data, record.length);
        const bool closed = std::fclose(file) == 0;
        return ok && closed;
    }

    bool sameIdentity(const char* fileName, size_t slot, const uint8_t* identity, size_t length, bool& same) {
        IdentityRecord record {};
        if (!readIdentity(fileName, slot, record)) return false;
        same = record.length == length && std::memcmp(record.data, identity, length) == 0;
        return true;
    }

    bool writeIdentity(const char* fileName, size_t slot, const uint8_t* identity, size_t length) {
        char name[FILE_NAME_MAX + 4];
        if (!identityName(fileName, name, sizeof(name))) return false;
        FILE* file = open(name, "r+b");
        if (file == nullptr && errno == ENOENT) file = open(name, "w+b");
        if (file == nullptr) return false;
        IdentityRecord record {};
        record.magic = JOURNAL_MAGIC;
        record.length = static_cast<uint32_t>(length);
        std::memcpy(record.data, identity, length);
        record.checksum = hashBytes(2166136261U, record.data, length);
        if (!prepareJournal(file, name, slot * sizeof(record), sizeof(record))) {
            std::fclose(file);
            return false;
        }
        const bool written = std::fseek(file, static_cast<long>(slot * sizeof(record)), SEEK_SET) == 0 &&
                             std::fwrite(&record, sizeof(record), 1, file) == 1 && syncFile(file);
        const bool closed = std::fclose(file) == 0;
        return written && closed && commitJournal();
    }

    static uint32_t journalHash(const JournalHeader& header) {
        uint32_t hash = hashBytes(2166136261U, &header.magic, sizeof(header.magic));
        hash = hashBytes(hash, &header.offset, sizeof(header.offset));
        hash = hashBytes(hash, &header.length, sizeof(header.length));
        hash = hashBytes(hash, &header.originalSize, sizeof(header.originalSize));
        return hashBytes(hash, header.file, sizeof(header.file));
    }

    bool prepareJournal(FILE* file, const char* fileName, size_t recordOffset, size_t recordSize) {
        if (std::fseek(file, 0, SEEK_END) != 0) return false;
        const long fileSize = std::ftell(file);
        if (fileSize < 0) return false;
        const size_t sectorStart = recordOffset / JOURNAL_SECTOR_SIZE * JOURNAL_SECTOR_SIZE;
        const size_t sectorEnd = ((recordOffset + recordSize + JOURNAL_SECTOR_SIZE - 1) /
                                  JOURNAL_SECTOR_SIZE) * JOURNAL_SECTOR_SIZE;
        JournalHeader header {};
        header.magic = JOURNAL_MAGIC;
        header.originalSize = static_cast<uint32_t>(fileSize);
        header.offset = static_cast<uint32_t>(std::min(sectorStart, static_cast<size_t>(fileSize)));
        header.length = static_cast<uint32_t>(std::min(sectorEnd, static_cast<size_t>(fileSize)) - header.offset);
        std::snprintf(header.file, sizeof(header.file), "%s", fileName);
        FILE* journal = open(JOURNAL_FILE, "w+b");
        if (journal == nullptr) return false;
        bool ok = std::fwrite(&header, sizeof(header), 1, journal) == 1 &&
                  std::fseek(file, static_cast<long>(header.offset), SEEK_SET) == 0;
        uint32_t hash = journalHash(header);
        uint32_t remaining = header.length;
        unsigned char buffer[512];
        while (ok && remaining > 0) {
            const size_t amount = std::min(static_cast<size_t>(remaining), sizeof(buffer));
            ok = std::fread(buffer, 1, amount, file) == amount &&
                 std::fwrite(buffer, 1, amount, journal) == amount;
            if (ok) hash = hashBytes(hash, buffer, amount);
            remaining -= static_cast<uint32_t>(amount);
        }
        header.checksum = hash;
        ok = ok && std::fseek(journal, 0, SEEK_SET) == 0 &&
             std::fwrite(&header, sizeof(header), 1, journal) == 1 && syncFile(journal);
        const uint8_t prepared = 1;
        ok = ok && std::fseek(journal, static_cast<long>(offsetof(JournalHeader, prepared)), SEEK_SET) == 0 &&
             std::fwrite(&prepared, 1, 1, journal) == 1 && syncFile(journal);
        ok = (std::fclose(journal) == 0) && ok;
        if (!ok) {
            char path[PATH_MAX_LENGTH + FILE_NAME_MAX + 4];
            if (pathFor(JOURNAL_FILE, path, sizeof(path))) std::remove(path);
        }
        return ok;
    }

    bool commitJournal() {
        FILE* journal = open(JOURNAL_FILE, "r+b");
        if (journal == nullptr) return false;
        const uint8_t committed = 1;
        const bool written = std::fseek(journal, static_cast<long>(offsetof(JournalHeader, committed)), SEEK_SET) == 0 &&
                             std::fwrite(&committed, 1, 1, journal) == 1 && syncFile(journal);
        const bool closed = std::fclose(journal) == 0;
        if (!written || !closed) return false;
        char path[PATH_MAX_LENGTH + FILE_NAME_MAX];
        return pathFor(JOURNAL_FILE, path, sizeof(path)) && std::remove(path) == 0;
    }

    bool canRememberRefresh(const char* fileName) {
        for (const auto& name : pendingRefresh) {
            if (name[0] == '\0' || std::strcmp(name, fileName) == 0) return true;
        }
        recoverRefreshes();
        for (const auto& name : pendingRefresh) {
            if (name[0] == '\0') return true;
        }
        return false;
    }

    void refreshOrRemember(const char* fileName) {
        if (refresh(fileName)) return;
        rememberRefresh(fileName);
    }

    void rememberRefresh(const char* fileName) {
        for (const auto& name : pendingRefresh) {
            if (std::strcmp(name, fileName) == 0) return;
        }
        for (auto& name : pendingRefresh) {
            if (name[0] == '\0') {
                std::snprintf(name, sizeof(name), "%s", fileName);
                return;
            }
        }
    }

    uint32_t allocateId() {
        lock();
        const uint32_t id = nextId++;
        unlock();
        return id;
    }

    bool pathFor(const char* fileName, char* out, size_t capacity) const {
        const int written = std::snprintf(out, capacity, "%s/%s", directory, fileName);
        return written > 0 && static_cast<size_t>(written) < capacity;
    }

    FILE* open(const char* fileName, const char* mode) const {
        char path[PATH_MAX_LENGTH + FILE_NAME_MAX + 4];
        if (!pathFor(fileName, path, sizeof(path))) {
            errno = ENAMETOOLONG;
            return nullptr;
        }
        return std::fopen(path, mode);
    }

    void removeFile(const char* fileName) const {
        char path[PATH_MAX_LENGTH + FILE_NAME_MAX];
        if (pathFor(fileName, path, sizeof(path))) std::remove(path);
        char name[FILE_NAME_MAX + 4];
        char identityPath[PATH_MAX_LENGTH + FILE_NAME_MAX + 4];
        if (identityName(fileName, name, sizeof(name)) && pathFor(name, identityPath, sizeof(identityPath))) {
            std::remove(identityPath);
        }
    }

    // Calls visit(index, record, valid) for every slot, also for a damaged or partial one
    template<typename Visitor>
    static bool forEachSlot(FILE* file, Visitor&& visit) {
        if (std::fseek(file, 0, SEEK_SET) != 0) return false;
        for (size_t index = 0; index < MAX_SLOTS_READ; ++index) {
            Record record {};
            const size_t read = std::fread(&record, 1, RECORD_SIZE, file);
            if (read == 0) break;
            visit(index, record, read == RECORD_SIZE && isValid(record));
            if (read < RECORD_SIZE) break;
        }
        return std::ferror(file) == 0;
    }

    static bool writeState(FILE* file, size_t index, uint8_t state) {
        const long offset = static_cast<long>(index * RECORD_SIZE + offsetof(Record, state));
        return std::fseek(file, offset, SEEK_SET) == 0 && std::fwrite(&state, 1, 1, file) == 1;
    }

    bool transactionalWriteState(FILE* file, const char* fileName, size_t index, uint8_t state) {
        return prepareJournal(file, fileName, index * RECORD_SIZE, RECORD_SIZE) &&
               writeState(file, index, state) && syncFile(file) && commitJournal();
    }

    bool markSendingFailed(FILE* file, const char* fileName) {
        size_t indexes[MAX_SLOTS_READ];
        size_t sending = 0;
        const bool readable = forEachSlot(file, [&](size_t index, const Record& record, bool valid) {
            if (valid && record.state == A7682E_MESSAGE_SENDING && sending < MAX_SLOTS_READ) {
                indexes[sending++] = index;
            }
        });
        if (!readable) return false;
        for (size_t i = 0; i < sending; ++i) {
            if (!transactionalWriteState(file, fileName, indexes[i], A7682E_MESSAGE_UNKNOWN)) return false;
        }
        return true;
    }

    // Reads the file again and updates the index. A conversation without messages is removed.
    bool refresh(const char* fileName) {
        FILE* file = open(fileName, "rb");
        if (file == nullptr) return false;
        Summary summary {};
        summary.used = true;
        std::snprintf(summary.file, sizeof(summary.file), "%s", fileName);
        uint32_t newestId = 0;
        uint32_t highestId = 0;
        uint32_t ids[MAX_SLOTS_READ] {};
        size_t validCount = 0;
        char text[A7682E_MESSAGE_MAX + 1] {};
        bool readable = forEachSlot(file, [&](size_t, const Record& record, bool valid) {
            if (!valid) return;
            ids[validCount++] = record.id;
        });
        std::sort(ids, ids + validCount);
        const uint32_t firstId = validCount > MAX_MESSAGES ? ids[validCount - MAX_MESSAGES] : 0;
        if (readable) readable = forEachSlot(file, [&](size_t, const Record& record, bool valid) {
            if (!valid) return;
            if (!a7682e_message_is_outgoing(record.state) && record.reserved[0] == 1) summary.pending++;
            highestId = std::max(highestId, record.id);
            if (record.id < firstId) return;
            summary.count++;
            if (record.state == A7682E_MESSAGE_UNREAD) summary.unread++;
            if (summary.count == 1 || record.id >= newestId) {
                newestId = record.id;
                summary.lastId = record.id;
                summary.lastState = record.state;
                std::snprintf(summary.number, sizeof(summary.number), "%s", record.number);
                std::snprintf(text, sizeof(text), "%s", record.text);
            }
        });
        std::fclose(file);
        if (!readable) return false;

        for (size_t i = 0; i < A7682E_PREVIEW_MAX && text[i] != '\0'; ++i) {
            summary.preview[i] = (text[i] == '\n' || text[i] == '\r') ? ' ' : text[i];
        }

        char evicted[FILE_NAME_MAX] {};
        lock();
        nextId = std::max(nextId, highestId + 1);
        size_t position = SIZE_MAX;
        size_t free = SIZE_MAX;
        size_t oldest = SIZE_MAX;
        for (size_t i = 0; i < MAX_CONVERSATIONS; ++i) {
            if (!table[i].used) {
                if (free == SIZE_MAX) free = i;
                continue;
            }
            if (std::strcmp(table[i].file, fileName) == 0) position = i;
            if (table[i].pending == 0 && std::strcmp(table[i].file, protectedFile) != 0 &&
                !queuedProtectedLocked(table[i].file) &&
                (oldest == SIZE_MAX || table[i].lastId < table[oldest].lastId)) oldest = i;
        }
        if (summary.count == 0) {
            if (position != SIZE_MAX) table[position] = Summary {};
        } else {
            if (position != SIZE_MAX) summary.identity = table[position].identity;
            else {
                summary.identity = nextIdentity++;
                if (summary.identity == 0) summary.identity = nextIdentity++;
            }
            if (position == SIZE_MAX) position = free;
            if (position == SIZE_MAX) {
                if (oldest == SIZE_MAX) {
                    unlock();
                    return false;
                }
                position = oldest;
                std::snprintf(evicted, sizeof(evicted), "%s", table[position].file);
            }
            table[position] = summary;
        }
        unlock();

        if (summary.count == 0) removeFile(fileName);
        if (evicted[0] != '\0') removeFile(evicted);
        bump();
        return true;
    }
};

} // namespace a7682e_history
