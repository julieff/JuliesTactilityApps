// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace json {

enum class Error : uint8_t {
    None,
    /** The read function returned an error, or the write function failed */
    Source,
    /** The input ended inside a value */
    UnexpectedEnd,
    /** The input isn't valid JSON */
    Syntax,
    /** The value has another type than the one that was read, or a number isn't an integer */
    UnexpectedType,
    /** A number doesn't fit the type that was read, a string doesn't fit the buffer, or the output doesn't fit the buffer of a Writer */
    Overflow,
    /** Containers are nested deeper than MAX_DEPTH of the Reader or Writer */
    TooDeep,
    /** A key is longer than Reader::MAX_KEY_LENGTH */
    KeyTooLong,
    /** A function was called in the wrong state, e.g. nextKey() inside an array or a read without a pending value */
    Usage,
    /** A string has bytes that aren't well-formed UTF-8, e.g. an overlong encoding */
    InvalidUtf8,
    /** A key, or a string read into a char buffer, has an escaped NUL character, which would cut it short where it is NUL-terminated */
    NulCharacter,
    /** A number that JSON can't represent was written: NaN or infinity */
    InvalidNumber
};

/** @return a description of @a error in English */
const char* errorMessage(Error error);

}
