#pragma once

// Persistent SMS history. It only depends on the C library so it can be tested on a host.
//
// Every conversation is one file of fixed-size slots that is used as a ring: a conversation never
// holds more than A7682E_HISTORY_MESSAGES_PER_CONVERSATION messages, and a new message overwrites
// the slot of the oldest one. Nothing is rewritten or moved, so an interrupted write can only
// damage the slot that was being overwritten, which a checksum then detects.

#include <a7682e/messages.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace a7682e_history {

constexpr uint32_t MAGIC = 0x534D5332;
constexpr size_t MAX_MESSAGES = A7682E_HISTORY_MESSAGES_PER_CONVERSATION;
constexpr size_t MAX_CONVERSATIONS = A7682E_HISTORY_CONVERSATIONS;
constexpr size_t FILE_NAME_MAX = 48;
constexpr size_t PATH_MAX_LENGTH = 224;
// A damaged file can hold more slots than a ring may: slots beyond this are ignored
constexpr size_t MAX_SLOTS_READ = MAX_MESSAGES + 8;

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
    return record.magic == MAGIC && record.state <= A7682E_MESSAGE_FAILED &&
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

class History {
public:
    struct Summary {
        bool used;
        char file[FILE_NAME_MAX];
        char number[A7682E_PHONE_NUMBER_MAX + 1];
        uint32_t lastId;
        uint32_t count;
        uint32_t unread;
        uint8_t lastState;
        char preview[A7682E_PREVIEW_MAX + 1];
    };

    void setLocks(const Locks& newLocks) { locks = newLocks; }

    /** Forgets all conversations and uses @a newDirectory, which must exist. */
    void configure(const char* newDirectory) {
        lock();
        std::snprintf(directory, sizeof(directory), "%s", newDirectory);
        std::memset(table, 0, sizeof(table));
        nextId = 1;
        unlock();
        bump();
    }

    /**
     * Adds a conversation file that exists in the directory to the index.
     * @param failSending sending messages that a previous run never finished are marked as failed
     */
    bool indexFile(const char* fileName, bool failSending) {
        if (!isConversationFileName(fileName)) return false;
        if (failSending) {
            FILE* file = open(fileName, "r+b");
            if (file == nullptr) return false;
            markSendingFailed(file);
            std::fclose(file);
        }
        return refresh(fileName);
    }

    /**
     * Stores a message in the conversation with @a number.
     * @param duplicate set when @a dedupe is true and the conversation has the message already, in which case nothing is stored
     * @return false when the message couldn't be stored
     */
    bool append(const char* number, const char* text, uint8_t state, uint32_t fingerprint,
                bool dedupe, uint32_t* outId, bool* duplicate) {
        if (duplicate != nullptr) *duplicate = false;
        char fileName[FILE_NAME_MAX];
        fileNameFor(number, fileName, sizeof(fileName));
        FILE* file = open(fileName, "r+b");
        if (file == nullptr) file = open(fileName, "w+b");
        if (file == nullptr) return false;

        size_t slotCount = 0;
        size_t freeSlot = SIZE_MAX;
        size_t oldestSlot = 0;
        uint32_t oldestId = UINT32_MAX;
        bool found = false;
        const bool readable = forEachSlot(file, [&](size_t index, const Record& record, bool valid) {
            slotCount = index + 1;
            if (!valid) {
                if (freeSlot == SIZE_MAX) freeSlot = index;
                return;
            }
            if (dedupe && !a7682e_message_is_outgoing(state) && !a7682e_message_is_outgoing(record.state) &&
                record.fingerprint == fingerprint && std::strcmp(record.text, text) == 0) {
                found = true;
            }
            if (record.id < oldestId) {
                oldestId = record.id;
                oldestSlot = index;
            }
        });
        if (!readable) {
            std::fclose(file);
            return false;
        }
        if (found) {
            std::fclose(file);
            if (duplicate != nullptr) *duplicate = true;
            return true;
        }

        size_t slot = freeSlot;
        if (slot == SIZE_MAX) slot = slotCount < MAX_MESSAGES ? slotCount : oldestSlot;

        Record record {};
        record.magic = MAGIC;
        record.id = allocateId();
        record.fingerprint = fingerprint;
        record.state = state;
        std::snprintf(record.number, sizeof(record.number), "%s", number);
        std::snprintf(record.text, sizeof(record.text), "%s", text);
        record.checksum = checksumOf(record);

        const bool written = std::fseek(file, static_cast<long>(slot * RECORD_SIZE), SEEK_SET) == 0 &&
                             std::fwrite(&record, RECORD_SIZE, 1, file) == 1 && std::fflush(file) == 0;
        const bool closed = std::fclose(file) == 0;
        if (!written || !closed) return false;
        if (outId != nullptr) *outId = record.id;
        refresh(fileName);
        return true;
    }

    /** Reads the newest messages of a conversation, oldest first. Returns false when it can't be read. */
    bool messages(const char* number, A7682eMessage* out, size_t capacity, size_t* count) {
        *count = 0;
        char fileName[FILE_NAME_MAX];
        fileNameFor(number, fileName, sizeof(fileName));
        FILE* file = open(fileName, "rb");
        if (file == nullptr) return !fileExists(fileName);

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
        const size_t first = slotCount > capacity ? slotCount - capacity : 0;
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

    /** Marks the received messages of a conversation as read. */
    bool markRead(const char* number) {
        char fileName[FILE_NAME_MAX];
        fileNameFor(number, fileName, sizeof(fileName));
        FILE* file = open(fileName, "r+b");
        if (file == nullptr) return !fileExists(fileName);
        size_t indexes[MAX_SLOTS_READ];
        size_t unread = 0;
        const bool readable = forEachSlot(file, [&](size_t index, const Record& record, bool valid) {
            if (valid && record.state == A7682E_MESSAGE_UNREAD && unread < MAX_SLOTS_READ) {
                indexes[unread++] = index;
            }
        });
        bool ok = readable;
        for (size_t i = 0; i < unread && ok; ++i) ok = writeState(file, indexes[i], A7682E_MESSAGE_READ);
        ok = ok && std::fflush(file) == 0;
        ok = (std::fclose(file) == 0) && ok;
        if (unread > 0) refresh(fileName);
        return ok;
    }

    /** Changes the state of one message, which keeps its direction. */
    bool setState(const char* number, uint32_t id, uint8_t state) {
        char fileName[FILE_NAME_MAX];
        fileNameFor(number, fileName, sizeof(fileName));
        FILE* file = open(fileName, "r+b");
        if (file == nullptr) return false;
        size_t target = SIZE_MAX;
        bool sameDirection = false;
        const bool readable = forEachSlot(file, [&](size_t index, const Record& record, bool valid) {
            if (valid && record.id == id) {
                target = index;
                sameDirection = a7682e_message_is_outgoing(record.state) == a7682e_message_is_outgoing(state);
            }
        });
        bool ok = readable && target != SIZE_MAX && sameDirection && writeState(file, target, state);
        ok = ok && std::fflush(file) == 0;
        ok = (std::fclose(file) == 0) && ok;
        if (ok) refresh(fileName);
        return ok;
    }

    /** The conversations, most recently active first. Only reads memory. */
    void conversations(A7682eConversation* out, size_t capacity, size_t* count) {
        size_t used = 0;
        lock();
        for (const auto& entry : table) {
            if (!entry.used || used >= capacity) continue;
            A7682eConversation& conversation = out[used++];
            std::snprintf(conversation.number, sizeof(conversation.number), "%s", entry.number);
            conversation.last_id = entry.lastId;
            conversation.count = entry.count;
            conversation.unread = entry.unread;
            conversation.last_state = entry.lastState;
            std::snprintf(conversation.preview, sizeof(conversation.preview), "%s", entry.preview);
        }
        unlock();
        std::sort(out, out + used, [](const A7682eConversation& a, const A7682eConversation& b) {
            return a.last_id > b.last_id;
        });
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

    /** Changes with every change of the stored messages */
    uint32_t revision() const { return revisionCounter.load(); }

private:
    Locks locks;
    char directory[PATH_MAX_LENGTH] {};
    Summary table[MAX_CONVERSATIONS] {};
    uint32_t nextId = 1;
    std::atomic<uint32_t> revisionCounter { 0 };

    void lock() { if (locks.lock != nullptr) locks.lock(locks.context); }
    void unlock() { if (locks.unlock != nullptr) locks.unlock(locks.context); }
    void bump() { revisionCounter.fetch_add(1); }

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
        char path[PATH_MAX_LENGTH + FILE_NAME_MAX];
        if (!pathFor(fileName, path, sizeof(path))) return nullptr;
        return std::fopen(path, mode);
    }

    bool fileExists(const char* fileName) const {
        FILE* file = open(fileName, "rb");
        if (file == nullptr) return false;
        std::fclose(file);
        return true;
    }

    void removeFile(const char* fileName) const {
        char path[PATH_MAX_LENGTH + FILE_NAME_MAX];
        if (pathFor(fileName, path, sizeof(path))) std::remove(path);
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

    static void markSendingFailed(FILE* file) {
        size_t indexes[MAX_SLOTS_READ];
        size_t sending = 0;
        forEachSlot(file, [&](size_t index, const Record& record, bool valid) {
            if (valid && record.state == A7682E_MESSAGE_SENDING && sending < MAX_SLOTS_READ) {
                indexes[sending++] = index;
            }
        });
        for (size_t i = 0; i < sending; ++i) writeState(file, indexes[i], A7682E_MESSAGE_FAILED);
        std::fflush(file);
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
        char text[A7682E_MESSAGE_MAX + 1] {};
        const bool readable = forEachSlot(file, [&](size_t, const Record& record, bool valid) {
            if (!valid) return;
            summary.count++;
            if (record.state == A7682E_MESSAGE_UNREAD) summary.unread++;
            highestId = std::max(highestId, record.id);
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
        size_t oldest = 0;
        for (size_t i = 0; i < MAX_CONVERSATIONS; ++i) {
            if (!table[i].used) {
                if (free == SIZE_MAX) free = i;
                continue;
            }
            if (std::strcmp(table[i].file, fileName) == 0) position = i;
            if (table[i].lastId < table[oldest].lastId || !table[oldest].used) oldest = i;
        }
        if (summary.count == 0) {
            if (position != SIZE_MAX) table[position] = Summary {};
        } else {
            if (position == SIZE_MAX) position = free;
            if (position == SIZE_MAX) {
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
