// SPDX-License-Identifier: Apache-2.0
#include <json/Error.hpp>

namespace json {

const char* errorMessage(Error error) {
    switch (error) {
        case Error::None: return "no error";
        case Error::Source: return "the input could not be read or the output could not be written";
        case Error::UnexpectedEnd: return "unexpected end of input";
        case Error::Syntax: return "invalid JSON";
        case Error::UnexpectedType: return "unexpected type";
        case Error::Overflow: return "value doesn't fit";
        case Error::TooDeep: return "nested too deep";
        case Error::KeyTooLong: return "key too long";
        case Error::Usage: return "invalid use of the reader or writer";
        case Error::InvalidUtf8: return "invalid UTF-8";
        case Error::NulCharacter: return "\\u0000 in a key or C string";
        case Error::InvalidNumber: return "NaN or infinity can't be written";
    }
    return "unknown error";
}

}
