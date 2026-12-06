// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <json/Error.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string_view>
#include <type_traits>

namespace json {

/** The type of a JSON value */
enum class Type : uint8_t {
    None,
    Object,
    Array,
    String,
    Number,
    Bool,
    Null
};

/**
 * Where a Reader gets its input: a function that reads the next chunk, and its context.
 *
 * ```cpp
 * json::Source::file(file);               // a FILE*
 * json::Source::from(httpStream);         // any object with: int32_t read(char* buffer, size_t size)
 * json::Source { &readFunction, context }; // a function
 * ```
 */
struct Source {
    /**
     * Reads the next chunk of the input
     * @return the number of bytes written to @a buffer (at most @a size), 0 at the end of the input, or a negative value on error
     */
    using ReadFunction = int32_t (*)(void* context, char* buffer, size_t size);

    ReadFunction read = nullptr;
    void* context = nullptr;

    /** Reads a FILE*, which must stay open while the reader is used */
    static Source file(FILE* file);

    /** Reads an object with a member function int32_t read(char* buffer, size_t size), which must outlive the reader */
    template <typename T>
    static Source from(T& object) {
        return {
            [](void* context, char* buffer, size_t size) -> int32_t {
                return static_cast<T*>(context)->read(buffer, size);
            },
            &object
        };
    }
};

/**
 * A streaming pull parser for JSON. It doesn't allocate memory: the input is read in chunks into a buffer of the caller.
 *
 * Every value is consumed once: read(), enterObject() or enterArray() with its own loop, or skip(). A value that isn't
 * consumed is skipped by the next nextKey() or nextItem().
 *
 * Errors are sticky: after the first error every function returns false and loops end. Check the result once with finish().
 *
 * ```cpp
 * std::string_view key;
 * reader.enterObject();
 * while (reader.nextKey(key)) {
 *     if (key == "name") reader.read(name);
 *     else if (key == "tags") reader.readArray(tags);
 * }
 * if (!reader.finish()) printf("%s at %zu\n", reader.errorMessage(), reader.offset());
 * ```
 */
class Reader {

public:

    /** Receives a part of a string. The parts of one string are passed in order, and may split a UTF-8 sequence. */
    using ChunkFunction = void (*)(void* context, const char* data, size_t size);

    static constexpr size_t MAX_DEPTH = 64;
    static constexpr size_t MAX_KEY_LENGTH = 63;

    /**
     * Reads the input of a source in chunks
     * @param[in] source reads the input, e.g. Source::file() or Source::from()
     * @param[in] buffer receives the chunks, it must stay valid while the reader is used
     * @param[in] bufferSize the size of @a buffer, any size works and larger sizes read less often
     */
    Reader(Source source, char* buffer, size_t bufferSize);

    /** Reads JSON that is in memory, without copying it. @a data must stay valid while the reader is used. */
    explicit Reader(std::string_view data);

    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;

    /** Consumes the pending value, which must be an object, and opens it. Iterate it with nextKey(). */
    bool enterObject();

    /**
     * Moves to the next member of the innermost open object
     * @param[out] key the key of the member, valid until the next call of nextKey()
     * @return true when there is a member, of which the value is now pending. False at the end of the object (which
     * closes it, so the parent continues) or on error.
     */
    bool nextKey(std::string_view& key);

    /** Consumes the pending value, which must be an array, and opens it. Iterate it with nextItem(). */
    bool enterArray();

    /**
     * Moves to the next item of the innermost open array
     * @return true when there is an item, which is now pending. False at the end of the array (which closes it, so the
     * parent continues) or on error.
     */
    bool nextItem();

    /** @return the type of the pending value without consuming it, or Type::None when there is none */
    Type peek();

    /**
     * Reads the pending value.
     * - bool: a boolean.
     * - integers: an integer number that fits the type. Fractions and exponents are Error::UnexpectedType.
     * - float, double: any number. Error::Overflow when it is too large for a double.
     * - any string type with clear() and append(const char*, size_t), e.g. std::string. There is no limit to the length:
     *   for input you don't trust, use read(out, maxLength).
     */
    template <typename T>
    bool read(T& out);

    /** Reads a string into a NUL-terminated buffer. Error::Overflow when it doesn't fit, which leaves the buffer empty. */
    bool read(char* out, size_t size);

    template <size_t N>
    bool read(char (&out)[N]) { return read(out, N); }

    /**
     * Reads a string of at most @a maxLength bytes into any string type with clear(), size() and append(const char*, size_t).
     * Error::Overflow when it is longer, which leaves @a out empty. The string never grows beyond @a maxLength.
     */
    template <typename S, typename = std::enable_if_t<!std::is_array_v<S> && !std::is_arithmetic_v<S>>>
    bool read(S& out, size_t maxLength);

    /**
     * Reads a string and keeps at most its first @a size - 1 bytes, NUL-terminated. The rest is skipped without an error.
     * It is never cut inside a UTF-8 character.
     * @param[out] truncated set to whether the string was cut, or nullptr
     */
    bool readTruncated(char* out, size_t size, bool* truncated = nullptr);

    template <size_t N>
    bool readTruncated(char (&out)[N], bool* truncated = nullptr) { return readTruncated(out, N, truncated); }

    /**
     * Reads a string and keeps at most its first @a maxLength bytes, see readTruncated(char*, size_t, bool*).
     * For any string type with clear(), size(), data(), append(const char*, size_t) and resize(size_t).
     */
    template <typename S, typename = std::enable_if_t<!std::is_array_v<S> && !std::is_pointer_v<S>>>
    bool readTruncated(S& out, size_t maxLength, bool* truncated = nullptr);

    /** Reads a string in parts, for strings of any length */
    bool readString(ChunkFunction onChunk, void* context);

    /**
     * Reads an array into a container with clear(), size(), emplace_back() and back(), e.g. std::vector<std::string>.
     * There is no limit to the number of items or the length of strings: for input you don't trust, use
     * readArray(out, maxItems, maxLength).
     */
    template <typename V>
    bool readArray(V& out);

    /**
     * Reads an array of at most @a maxItems items, of which strings are at most @a maxLength bytes.
     * Error::Overflow when there are more items or a string is longer, which leaves @a out empty.
     */
    template <typename V>
    bool readArray(V& out, size_t maxItems, size_t maxLength = std::numeric_limits<size_t>::max());

    /** @return true when the pending value is null, which is then consumed. False without an error otherwise. */
    bool readNull();

    /** Consumes the pending value, of any type and size. Its syntax is still checked. */
    bool skip();

    /** Skips the rest of the innermost open container and closes it */
    bool leave();

    /**
     * Skips what wasn't read yet and checks that only whitespace follows the value
     * @return true when the whole input was valid and every read succeeded
     */
    bool finish();

    Error error() const { return error_; }
    bool hasError() const { return error_ != Error::None; }
    const char* errorMessage() const;

    /** @return the number of bytes of the input that were consumed, e.g. the position of an error */
    size_t offset() const { return consumed_ + position_; }

private:

    using Sink = bool (*)(void* context, const char* data, size_t size);

    Source source_;
    char* buffer_ = nullptr;
    size_t bufferSize_ = 0;

    const char* data_ = nullptr;
    size_t position_ = 0;
    size_t end_ = 0;
    /** The offset of data_[0] in the input */
    size_t consumed_ = 0;

    /** Bit i is set when open container i is an object */
    uint64_t objectBits_ = 0;
    uint8_t depth_ = 0;
    /** The innermost open container has no members or items yet */
    bool first_ = false;
    /** A value is pending: the root value, or the value of the last member or item */
    bool pending_ = true;
    bool endOfInput_ = false;
    bool started_ = false;
    bool numberTooLong_ = false;
    Error error_ = Error::None;

    uint8_t keyLength_ = 0;
    char key_[MAX_KEY_LENGTH + 1] = {};
    uint8_t numberLength_ = 0;
    char number_[32] = {};

    bool fail(Error error);
    bool failType(int c);
    bool fill();
    int peekChar();
    int nextChar();
    void skipWhitespace();
    bool beginValue();
    bool enter(char open, bool object);
    bool innermostIsObject() const;
    void pop();
    bool advance(bool object, bool storeKey);
    bool skipTo(uint8_t depth);
    bool skipScalar();
    bool matchLiteral(const char* literal);
    bool scanString(Sink sink, void* context, Error overflowError, bool allowNul);
    bool scanEscape(Sink sink, void* context, Error overflowError, bool allowNul);
    bool scanNumber(bool& isInteger);
    bool readNumber(bool& isInteger);
    bool readInteger(bool& negative, uint64_t& magnitude);
    bool readBool(bool& out);
    bool readSigned(int64_t& out, int64_t min, int64_t max);
    bool readUnsigned(uint64_t& out, uint64_t max);
    bool readDouble(double& out);
    bool readStringWith(Sink sink, void* context, bool allowNul);

    /** @return the length of the longest prefix of valid UTF-8 @a data that doesn't end inside a character */
    static size_t completeUtf8Length(const char* data, size_t length);
    static bool keySink(void* context, const char* data, size_t size);
};

template <typename T>
bool Reader::read(T& out) {
    if constexpr (std::is_same_v<T, bool>) {
        return readBool(out);
    } else if constexpr (std::is_integral_v<T> && std::is_signed_v<T>) {
        int64_t value;
        if (!readSigned(value, std::numeric_limits<T>::min(), std::numeric_limits<T>::max())) {
            return false;
        }
        out = static_cast<T>(value);
        return true;
    } else if constexpr (std::is_integral_v<T>) {
        uint64_t value;
        if (!readUnsigned(value, std::numeric_limits<T>::max())) {
            return false;
        }
        out = static_cast<T>(value);
        return true;
    } else if constexpr (std::is_floating_point_v<T>) {
        double value;
        if (!readDouble(value)) {
            return false;
        }
        out = static_cast<T>(value);
        return true;
    } else {
        out.clear();
        return readStringWith([](void* context, const char* data, size_t size) {
            static_cast<T*>(context)->append(data, size);
            return true;
        }, &out, true);
    }
}

template <typename S, typename>
bool Reader::read(S& out, size_t maxLength) {
    out.clear();
    struct Target {
        S& out;
        size_t maxLength;
    } target { out, maxLength };
    const bool success = readStringWith([](void* context, const char* data, size_t size) {
        auto* target = static_cast<Target*>(context);
        if (size > target->maxLength - target->out.size()) {
            return false;
        }
        target->out.append(data, size);
        return true;
    }, &target, true);
    if (!success) {
        out.clear();
    }
    return success;
}

template <typename S, typename>
bool Reader::readTruncated(S& out, size_t maxLength, bool* truncated) {
    out.clear();
    struct Target {
        S& out;
        size_t maxLength;
        bool cut;
    } target { out, maxLength, false };
    const bool success = readStringWith([](void* context, const char* data, size_t size) {
        auto* target = static_cast<Target*>(context);
        const size_t room = target->maxLength - target->out.size();
        if (size > room) {
            target->out.append(data, room);
            target->cut = true;
        } else {
            target->out.append(data, size);
        }
        return true;
    }, &target, true);
    if (!success) {
        out.clear();
        target.cut = false;
    } else if (target.cut) {
        out.resize(completeUtf8Length(out.data(), out.size()));
    }
    if (truncated != nullptr) {
        *truncated = target.cut;
    }
    return success;
}

template <typename V>
bool Reader::readArray(V& out) {
    out.clear();
    if (!enterArray()) {
        return false;
    }
    while (nextItem()) {
        out.emplace_back();
        if (!read(out.back())) {
            return false;
        }
    }
    return !hasError();
}

template <typename V>
bool Reader::readArray(V& out, size_t maxItems, size_t maxLength) {
    out.clear();
    if (!enterArray()) {
        return false;
    }
    while (nextItem()) {
        if (out.size() >= maxItems) {
            out.clear();
            return fail(Error::Overflow);
        }
        out.emplace_back();
        using Item = std::decay_t<decltype(out.back())>;
        bool success;
        if constexpr (std::is_arithmetic_v<Item>) {
            success = read(out.back());
        } else {
            success = read(out.back(), maxLength);
        }
        if (!success) {
            out.clear();
            return false;
        }
    }
    return !hasError();
}

}
