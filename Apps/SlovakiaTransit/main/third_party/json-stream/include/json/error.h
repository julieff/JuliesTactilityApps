// SPDX-License-Identifier: Apache-2.0
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/** See json::Error in <json/Error.hpp> */
typedef enum JsonError {
    JSON_ERROR_NONE,
    JSON_ERROR_SOURCE,
    JSON_ERROR_UNEXPECTED_END,
    JSON_ERROR_SYNTAX,
    JSON_ERROR_UNEXPECTED_TYPE,
    JSON_ERROR_OVERFLOW,
    JSON_ERROR_TOO_DEEP,
    JSON_ERROR_KEY_TOO_LONG,
    JSON_ERROR_USAGE,
    JSON_ERROR_INVALID_UTF8,
    JSON_ERROR_NUL_CHARACTER,
    JSON_ERROR_INVALID_NUMBER
} JsonError;

/** @return a description of @a error in English */
const char* json_error_message(JsonError error);

#ifdef __cplusplus
}
#endif
