// SPDX-License-Identifier: Apache-2.0
#include <json/Reader.hpp>

#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace json {

namespace {

bool isWhitespace(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

bool isDigit(int c) {
    return c >= '0' && c <= '9';
}

/** @return true for ASCII that has no special meaning in a string */
bool isPlain(unsigned char c) {
    return c >= 0x20 && c < 0x80 && c != '"' && c != '\\';
}

int hexValue(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

Type typeOf(int c) {
    switch (c) {
        case '{': return Type::Object;
        case '[': return Type::Array;
        case '"': return Type::String;
        case 't':
        case 'f': return Type::Bool;
        case 'n': return Type::Null;
        default: return (c == '-' || isDigit(c)) ? Type::Number : Type::None;
    }
}

/** @return the number of bytes written to out */
size_t encodeUtf8(uint32_t codePoint, char out[4]) {
    if (codePoint < 0x80) {
        out[0] = static_cast<char>(codePoint);
        return 1;
    }
    if (codePoint < 0x800) {
        out[0] = static_cast<char>(0xC0 | (codePoint >> 6));
        out[1] = static_cast<char>(0x80 | (codePoint & 0x3F));
        return 2;
    }
    if (codePoint < 0x10000) {
        out[0] = static_cast<char>(0xE0 | (codePoint >> 12));
        out[1] = static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F));
        out[2] = static_cast<char>(0x80 | (codePoint & 0x3F));
        return 3;
    }
    out[0] = static_cast<char>(0xF0 | (codePoint >> 18));
    out[1] = static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F));
    out[2] = static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F));
    out[3] = static_cast<char>(0x80 | (codePoint & 0x3F));
    return 4;
}

/**
 * Converts a valid JSON number when one division gives the correctly rounded result: its digits and the power of 10 are
 * both exact as a double. That's most numbers without an exponent, and much faster than strtod().
 */
bool convertExact(const char* number, double& out) {
#if defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD == 0
    static constexpr double POWERS[] = {
        1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11,
        1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22
    };
    constexpr int MAX_POWER = 22;
    constexpr int64_t MAX_DIGITS = int64_t { 1 } << DBL_MANT_DIG;

    const bool negative = *number == '-';
    if (negative) {
        number++;
    }
    int64_t digits = 0;
    int power = 0;
    bool fraction = false;
    for (; isDigit(*number) || *number == '.'; number++) {
        if (*number == '.') {
            fraction = true;
            continue;
        }
        digits = digits * 10 + (*number - '0');
        if (digits > MAX_DIGITS) {
            return false;
        }
        if (fraction) {
            power--;
        }
    }
    // Not with an exponent
    if (*number != '\0' || power < -MAX_POWER) {
        return false;
    }
    const double value = static_cast<double>(digits) / POWERS[-power];
    out = negative ? -value : value;
    return true;
#else
    // Intermediate results have more precision, which would round twice
    (void)number;
    (void)out;
    return false;
#endif
}

/**
 * Converts a valid JSON number of at most 31 characters with strtod(). That expects the decimal point of the C locale, so
 * the number is passed without one: 1.5e3 becomes 15e2.
 */
double convertWithStrtod(const char* number) {
    char text[48];
    size_t length = 0;
    int exponent = 0;
    bool fraction = false;
    for (; *number == '-' || *number == '.' || isDigit(*number); number++) {
        if (*number == '.') {
            fraction = true;
            continue;
        }
        text[length++] = *number;
        if (fraction) {
            exponent--;
        }
    }
    if (*number != '\0') {
        number++;
        const bool negative = *number == '-';
        if (*number == '-' || *number == '+') {
            number++;
        }
        int value = 0;
        for (; *number != '\0'; number++) {
            // Larger exponents give the same result: zero or infinity
            if (value < 10000) {
                value = value * 10 + (*number - '0');
            }
        }
        exponent += negative ? -value : value;
    }
    text[length++] = 'e';
    if (exponent < 0) {
        text[length++] = '-';
        exponent = -exponent;
    }
    for (int divisor = 100000; divisor > 0; divisor /= 10) {
        text[length++] = static_cast<char>('0' + exponent / divisor % 10);
    }
    text[length] = '\0';
    return strtod(text, nullptr);
}

} // namespace

Source Source::file(FILE* file) {
    return {
        [](void* context, char* buffer, size_t size) -> int32_t {
            auto* stream = static_cast<FILE*>(context);
            const size_t limit = static_cast<size_t>(std::numeric_limits<int32_t>::max());
            const size_t count = fread(buffer, 1, size < limit ? size : limit, stream);
            if (count == 0 && ferror(stream)) {
                return -1;
            }
            return static_cast<int32_t>(count);
        },
        file
    };
}

Reader::Reader(Source source, char* buffer, size_t bufferSize)
    : source_(source), buffer_(buffer), bufferSize_(bufferSize) {
    if (source.read == nullptr || buffer == nullptr || bufferSize == 0) {
        fail(Error::Usage);
    }
}

Reader::Reader(std::string_view data) : data_(data.data()), end_(data.size()), endOfInput_(true) {}

// region Input

bool Reader::fail(Error error) {
    if (error_ == Error::None) {
        error_ = error;
    }
    return false;
}

/** Fails for a value that has another type than the one that was expected */
bool Reader::failType(int c) {
    if (c < 0) return fail(Error::UnexpectedEnd);
    return fail(typeOf(c) == Type::None ? Error::Syntax : Error::UnexpectedType);
}

/** @return true when a byte is available at position_ */
bool Reader::fill() {
    if (position_ < end_) {
        return true;
    }
    if (endOfInput_ || error_ != Error::None) {
        return false;
    }
    const int32_t count = source_.read(source_.context, buffer_, bufferSize_);
    if (count < 0 || static_cast<size_t>(count) > bufferSize_) {
        endOfInput_ = true;
        return fail(Error::Source);
    }
    consumed_ += end_;
    data_ = buffer_;
    position_ = 0;
    end_ = static_cast<size_t>(count);
    if (count == 0) {
        endOfInput_ = true;
        return false;
    }
    return true;
}

/** @return the next byte without consuming it, or -1 at the end of the input */
int Reader::peekChar() {
    return fill() ? static_cast<unsigned char>(data_[position_]) : -1;
}

int Reader::nextChar() {
    const int c = peekChar();
    if (c >= 0) {
        position_++;
    }
    return c;
}

void Reader::skipWhitespace() {
    if (!started_) {
        started_ = true;
        // UTF-8 byte order mark
        if (peekChar() == 0xEF) {
            position_++;
            if (nextChar() != 0xBB || nextChar() != 0xBF) {
                fail(Error::Syntax);
                return;
            }
        }
    }
    while (fill()) {
        // The loops over the buffer use local variables, which the compiler can keep in registers
        const char* const data = data_;
        const size_t end = end_;
        size_t position = position_;
        while (position < end && isWhitespace(data[position])) {
            position++;
        }
        position_ = position;
        if (position < end) {
            return;
        }
    }
}

// endregion

// region Structure

/** Moves to the start of the pending value */
bool Reader::beginValue() {
    if (error_ != Error::None) {
        return false;
    }
    if (!pending_) {
        return fail(Error::Usage);
    }
    skipWhitespace();
    if (peekChar() < 0) {
        return fail(Error::UnexpectedEnd);
    }
    return true;
}

bool Reader::enter(char open, bool object) {
    if (!beginValue()) {
        return false;
    }
    const int c = peekChar();
    if (c != open) {
        return failType(c);
    }
    if (depth_ >= MAX_DEPTH) {
        return fail(Error::TooDeep);
    }
    position_++;
    const uint64_t bit = uint64_t { 1 } << depth_;
    objectBits_ = object ? (objectBits_ | bit) : (objectBits_ & ~bit);
    depth_++;
    first_ = true;
    pending_ = false;
    return true;
}

bool Reader::innermostIsObject() const {
    return ((objectBits_ >> (depth_ - 1)) & 1) != 0;
}

/** Closes the innermost container, which is a consumed value of its parent */
void Reader::pop() {
    depth_--;
    first_ = false;
    pending_ = false;
}

/** Moves to the next member or item of the innermost container. Its pending value must be consumed. */
bool Reader::advance(bool object, bool storeKey) {
    if (error_ != Error::None) {
        return false;
    }
    if (depth_ == 0 || innermostIsObject() != object) {
        return fail(Error::Usage);
    }
    skipWhitespace();
    int c = peekChar();
    if (c == (object ? '}' : ']')) {
        position_++;
        pop();
        return false;
    }
    if (!first_) {
        if (c != ',') {
            return fail(c < 0 ? Error::UnexpectedEnd : Error::Syntax);
        }
        position_++;
        skipWhitespace();
        c = peekChar();
    }
    if (c < 0) {
        return fail(Error::UnexpectedEnd);
    }
    if (object) {
        if (c != '"') {
            return fail(Error::Syntax);
        }
        position_++;
        keyLength_ = 0;
        if (!scanString(storeKey ? &Reader::keySink : nullptr, this, Error::KeyTooLong, !storeKey)) {
            return false;
        }
        key_[keyLength_] = '\0';
        skipWhitespace();
        c = nextChar();
        if (c != ':') {
            return fail(c < 0 ? Error::UnexpectedEnd : Error::Syntax);
        }
    }
    first_ = false;
    pending_ = true;
    return true;
}

/** Consumes values until the reader is back at @a depth with no pending value. Iterative, so the stack use is constant. */
bool Reader::skipTo(uint8_t depth) {
    while (error_ == Error::None) {
        if (pending_) {
            skipWhitespace();
            const int c = peekChar();
            const bool entered = c == '{' ? enter('{', true) : c == '[' ? enter('[', false) : skipScalar();
            if (!entered) {
                return false;
            }
        }
        if (depth_ <= depth) {
            return true;
        }
        advance(innermostIsObject(), false);
    }
    return false;
}

bool Reader::enterObject() {
    return enter('{', true);
}

bool Reader::nextKey(std::string_view& key) {
    if (pending_ && depth_ > 0 && !skipTo(depth_)) {
        return false;
    }
    if (!advance(true, true)) {
        return false;
    }
    key = std::string_view(key_, keyLength_);
    return true;
}

bool Reader::enterArray() {
    return enter('[', false);
}

bool Reader::nextItem() {
    if (pending_ && depth_ > 0 && !skipTo(depth_)) {
        return false;
    }
    return advance(false, false);
}

Type Reader::peek() {
    if (error_ != Error::None || !pending_) {
        return Type::None;
    }
    skipWhitespace();
    return typeOf(peekChar());
}

bool Reader::skip() {
    if (!beginValue()) {
        return false;
    }
    return skipTo(depth_);
}

bool Reader::leave() {
    if (error_ != Error::None) {
        return false;
    }
    if (depth_ == 0) {
        return fail(Error::Usage);
    }
    return skipTo(depth_ - 1);
}

bool Reader::finish() {
    if (!skipTo(0)) {
        return false;
    }
    skipWhitespace();
    if (peekChar() >= 0) {
        return fail(Error::Syntax);
    }
    return error_ == Error::None;
}

// endregion

// region Values

bool Reader::skipScalar() {
    if (!beginValue()) {
        return false;
    }
    const int c = peekChar();
    bool success;
    switch (typeOf(c)) {
        case Type::String:
            position_++;
            success = scanString(nullptr, nullptr, Error::Overflow, true);
            break;
        case Type::Bool:
            success = matchLiteral(c == 't' ? "true" : "false");
            break;
        case Type::Null:
            success = matchLiteral("null");
            break;
        case Type::Number: {
            bool isInteger;
            success = scanNumber(isInteger);
            break;
        }
        default:
            return failType(c);
    }
    if (success) {
        pending_ = false;
    }
    return success;
}

bool Reader::matchLiteral(const char* literal) {
    for (const char* expected = literal; *expected != '\0'; expected++) {
        const int c = nextChar();
        if (c != static_cast<unsigned char>(*expected)) {
            return fail(c < 0 ? Error::UnexpectedEnd : Error::Syntax);
        }
    }
    return true;
}

/**
 * Scans a string after its opening quote. @a sink receives the decoded bytes, or nothing when it's nullptr.
 * Raw bytes must be well-formed UTF-8: no overlong encodings, surrogates or code points beyond U+10FFFF.
 */
bool Reader::scanString(Sink sink, void* context, Error overflowError, bool allowNul) {
    // The continuation bytes of the current UTF-8 sequence, which can span chunks
    uint8_t remaining = 0;
    unsigned char lower = 0x80;
    unsigned char upper = 0xBF;
    while (true) {
        if (!fill()) {
            return fail(Error::UnexpectedEnd);
        }
        const char* const data = data_;
        const size_t end = end_;
        const size_t start = position_;
        size_t position = start;
        bool invalid = false;
        while (position < end) {
            if (remaining == 0) {
                // Most strings are mostly plain ASCII
                while (position < end && isPlain(static_cast<unsigned char>(data[position]))) {
                    position++;
                }
                if (position == end) {
                    break;
                }
            }
            const auto c = static_cast<unsigned char>(data[position]);
            if (remaining > 0) {
                if (c < lower || c > upper) {
                    invalid = true;
                    break;
                }
                remaining--;
                lower = 0x80;
                upper = 0xBF;
            } else if (c < 0x80) {
                // A quote, backslash or control character
                break;
            } else if (c >= 0xC2 && c <= 0xDF) {
                remaining = 1;
            } else if (c == 0xE0) {
                remaining = 2;
                lower = 0xA0;
            } else if ((c >= 0xE1 && c <= 0xEC) || c == 0xEE || c == 0xEF) {
                remaining = 2;
            } else if (c == 0xED) {
                // Not U+D800 to U+DFFF
                remaining = 2;
                upper = 0x9F;
            } else if (c == 0xF0) {
                remaining = 3;
                lower = 0x90;
            } else if (c >= 0xF1 && c <= 0xF3) {
                remaining = 3;
            } else if (c == 0xF4) {
                // Not beyond U+10FFFF
                remaining = 3;
                upper = 0x8F;
            } else {
                invalid = true;
                break;
            }
            position++;
        }
        position_ = position;
        if (invalid) {
            return fail(Error::InvalidUtf8);
        }
        if (position_ > start && sink != nullptr && !sink(context, data_ + start, position_ - start)) {
            return fail(overflowError);
        }
        if (position_ == end_) {
            continue;
        }
        const auto c = static_cast<unsigned char>(data_[position_++]);
        if (c == '"') {
            return true;
        }
        if (c < 0x20) {
            return fail(Error::Syntax);
        }
        if (!scanEscape(sink, context, overflowError, allowNul)) {
            return false;
        }
    }
}

/** Scans an escape sequence after its backslash */
bool Reader::scanEscape(Sink sink, void* context, Error overflowError, bool allowNul) {
    auto readHex4 = [this](uint32_t& out) {
        out = 0;
        for (int i = 0; i < 4; i++) {
            const int c = nextChar();
            const int value = hexValue(c);
            if (value < 0) {
                return fail(c < 0 ? Error::UnexpectedEnd : Error::Syntax);
            }
            out = (out << 4) | static_cast<uint32_t>(value);
        }
        return true;
    };

    char out[4];
    size_t length = 1;
    const int c = nextChar();
    switch (c) {
        case '"':
        case '\\':
        case '/':
            out[0] = static_cast<char>(c);
            break;
        case 'b': out[0] = '\b'; break;
        case 'f': out[0] = '\f'; break;
        case 'n': out[0] = '\n'; break;
        case 'r': out[0] = '\r'; break;
        case 't': out[0] = '\t'; break;
        case 'u': {
            uint32_t codePoint;
            if (!readHex4(codePoint)) {
                return false;
            }
            if (codePoint >= 0xD800 && codePoint <= 0xDBFF) {
                // A high surrogate must be followed by a low surrogate
                uint32_t low;
                const int backslash = nextChar();
                if (backslash != '\\') {
                    return fail(backslash < 0 ? Error::UnexpectedEnd : Error::Syntax);
                }
                const int u = nextChar();
                if (u != 'u') {
                    return fail(u < 0 ? Error::UnexpectedEnd : Error::Syntax);
                }
                if (!readHex4(low)) {
                    return false;
                }
                if (low < 0xDC00 || low > 0xDFFF) {
                    return fail(Error::Syntax);
                }
                codePoint = 0x10000 + ((codePoint - 0xD800) << 10) + (low - 0xDC00);
            } else if (codePoint >= 0xDC00 && codePoint <= 0xDFFF) {
                return fail(Error::Syntax);
            } else if (codePoint == 0 && !allowNul) {
                return fail(Error::NulCharacter);
            }
            length = encodeUtf8(codePoint, out);
            break;
        }
        default:
            return fail(c < 0 ? Error::UnexpectedEnd : Error::Syntax);
    }
    if (sink != nullptr && !sink(context, out, length)) {
        return fail(overflowError);
    }
    return true;
}

/** Scans a number into number_. A number that doesn't fit sets numberTooLong_ but is still validated. */
bool Reader::scanNumber(bool& isInteger) {
    numberLength_ = 0;
    numberTooLong_ = false;
    isInteger = true;
    auto take = [this] {
        const int c = nextChar();
        if (numberLength_ < sizeof(number_) - 1) {
            number_[numberLength_++] = static_cast<char>(c);
        } else {
            numberTooLong_ = true;
        }
        return peekChar();
    };
    // At least one digit, c is the character after them
    auto takeDigits = [&](int& c) {
        if (!isDigit(c)) {
            return fail(c < 0 ? Error::UnexpectedEnd : Error::Syntax);
        }
        while (isDigit(c)) {
            const char* const data = data_;
            const size_t end = end_;
            size_t position = position_;
            size_t length = numberLength_;
            while (position < end && isDigit(data[position])) {
                if (length < sizeof(number_) - 1) {
                    number_[length++] = data[position];
                } else {
                    numberTooLong_ = true;
                }
                position++;
            }
            position_ = position;
            numberLength_ = static_cast<uint8_t>(length);
            c = peekChar();
        }
        return true;
    };

    int c = peekChar();
    if (c == '-') {
        c = take();
    }
    if (c == '0') {
        c = take();
    } else if (!takeDigits(c)) {
        return false;
    }
    if (c == '.') {
        isInteger = false;
        c = take();
        if (!takeDigits(c)) {
            return false;
        }
    }
    if (c == 'e' || c == 'E') {
        isInteger = false;
        c = take();
        if (c == '+' || c == '-') {
            c = take();
        }
        if (!takeDigits(c)) {
            return false;
        }
    }
    number_[numberLength_] = '\0';
    return true;
}

/** Consumes the pending value, which must be a number */
bool Reader::readNumber(bool& isInteger) {
    if (!beginValue()) {
        return false;
    }
    const int c = peekChar();
    if (typeOf(c) != Type::Number) {
        return failType(c);
    }
    if (!scanNumber(isInteger)) {
        return false;
    }
    pending_ = false;
    return true;
}

bool Reader::readBool(bool& out) {
    if (!beginValue()) {
        return false;
    }
    const int c = peekChar();
    if (typeOf(c) != Type::Bool) {
        return failType(c);
    }
    if (!matchLiteral(c == 't' ? "true" : "false")) {
        return false;
    }
    pending_ = false;
    out = c == 't';
    return true;
}

/** Consumes the pending value, which must be an integer, as its sign and magnitude */
bool Reader::readInteger(bool& negative, uint64_t& magnitude) {
    bool isInteger;
    if (!readNumber(isInteger)) {
        return false;
    }
    if (!isInteger) {
        return fail(Error::UnexpectedType);
    }
    if (numberTooLong_) {
        return fail(Error::Overflow);
    }
    negative = number_[0] == '-';
    magnitude = 0;
    for (const char* digit = number_ + (negative ? 1 : 0); *digit != '\0'; digit++) {
        const auto value = static_cast<uint64_t>(*digit - '0');
        if (magnitude > (std::numeric_limits<uint64_t>::max() - value) / 10) {
            return fail(Error::Overflow);
        }
        magnitude = magnitude * 10 + value;
    }
    return true;
}

bool Reader::readSigned(int64_t& out, int64_t min, int64_t max) {
    bool negative;
    uint64_t magnitude;
    if (!readInteger(negative, magnitude)) {
        return false;
    }
    if (negative) {
        // -(min + 1) + 1 avoids the overflow of -min
        const uint64_t limit = static_cast<uint64_t>(-(min + 1)) + 1;
        if (magnitude > limit) {
            return fail(Error::Overflow);
        }
        out = magnitude == 0 ? 0 : -static_cast<int64_t>(magnitude - 1) - 1;
    } else {
        if (magnitude > static_cast<uint64_t>(max)) {
            return fail(Error::Overflow);
        }
        out = static_cast<int64_t>(magnitude);
    }
    return true;
}

bool Reader::readUnsigned(uint64_t& out, uint64_t max) {
    bool negative;
    uint64_t magnitude;
    if (!readInteger(negative, magnitude)) {
        return false;
    }
    if ((negative && magnitude != 0) || magnitude > max) {
        return fail(Error::Overflow);
    }
    out = magnitude;
    return true;
}

bool Reader::readDouble(double& out) {
    bool isInteger;
    if (!readNumber(isInteger)) {
        return false;
    }
    if (numberTooLong_) {
        return fail(Error::Overflow);
    }
    if (convertExact(number_, out)) {
        return true;
    }
    const double value = convertWithStrtod(number_);
    if (std::isinf(value)) {
        return fail(Error::Overflow);
    }
    out = value;
    return true;
}

bool Reader::readStringWith(Sink sink, void* context, bool allowNul) {
    if (!beginValue()) {
        return false;
    }
    const int c = peekChar();
    if (c != '"') {
        return failType(c);
    }
    position_++;
    if (!scanString(sink, context, Error::Overflow, allowNul)) {
        return false;
    }
    pending_ = false;
    return true;
}

bool Reader::readString(ChunkFunction onChunk, void* context) {
    struct Forward {
        ChunkFunction onChunk;
        void* context;
    } forward { onChunk, context };
    return readStringWith([](void* forwardContext, const char* data, size_t size) {
        const auto* target = static_cast<Forward*>(forwardContext);
        if (target->onChunk != nullptr) {
            target->onChunk(target->context, data, size);
        }
        return true;
    }, &forward, true);
}

bool Reader::read(char* out, size_t size) {
    if (out == nullptr || size == 0) {
        return fail(Error::Usage);
    }
    out[0] = '\0';
    struct Target {
        char* out;
        size_t size;
        size_t length;
    } target { out, size, 0 };
    const bool success = readStringWith([](void* targetContext, const char* data, size_t dataSize) {
        auto* target = static_cast<Target*>(targetContext);
        if (dataSize > target->size - 1 - target->length) {
            return false;
        }
        memcpy(target->out + target->length, data, dataSize);
        target->length += dataSize;
        return true;
    }, &target, false);
    // A string that doesn't fit leaves the buffer empty
    out[success ? target.length : 0] = '\0';
    return success;
}

bool Reader::readTruncated(char* out, size_t size, bool* truncated) {
    if (truncated != nullptr) {
        *truncated = false;
    }
    if (out == nullptr || size == 0) {
        return fail(Error::Usage);
    }
    out[0] = '\0';
    struct Target {
        char* out;
        size_t capacity;
        size_t length;
        bool cut;
    } target { out, size - 1, 0, false };
    const bool success = readStringWith([](void* targetContext, const char* data, size_t dataSize) {
        auto* target = static_cast<Target*>(targetContext);
        const size_t room = target->capacity - target->length;
        const size_t count = dataSize < room ? dataSize : room;
        memcpy(target->out + target->length, data, count);
        target->length += count;
        if (dataSize > room) {
            target->cut = true;
        }
        return true;
    }, &target, false);
    if (!success) {
        out[0] = '\0';
        return false;
    }
    if (target.cut) {
        target.length = completeUtf8Length(out, target.length);
    }
    out[target.length] = '\0';
    if (truncated != nullptr) {
        *truncated = target.cut;
    }
    return true;
}

size_t Reader::completeUtf8Length(const char* data, size_t length) {
    if (length == 0) {
        return 0;
    }
    size_t lead = length - 1;
    size_t continuations = 0;
    while (lead > 0 && continuations < 3 && (static_cast<unsigned char>(data[lead]) & 0xC0) == 0x80) {
        lead--;
        continuations++;
    }
    const auto c = static_cast<unsigned char>(data[lead]);
    const size_t needed = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
    return lead + needed <= length ? length : lead;
}

bool Reader::readNull() {
    if (error_ != Error::None) {
        return false;
    }
    if (!pending_) {
        return fail(Error::Usage);
    }
    skipWhitespace();
    if (peekChar() != 'n') {
        return false;
    }
    if (!matchLiteral("null")) {
        return false;
    }
    pending_ = false;
    return true;
}

bool Reader::keySink(void* context, const char* data, size_t size) {
    auto* reader = static_cast<Reader*>(context);
    if (size > MAX_KEY_LENGTH - reader->keyLength_) {
        return false;
    }
    memcpy(reader->key_ + reader->keyLength_, data, size);
    reader->keyLength_ = static_cast<uint8_t>(reader->keyLength_ + size);
    return true;
}

// endregion

const char* Reader::errorMessage() const {
    return json::errorMessage(error_);
}

}
