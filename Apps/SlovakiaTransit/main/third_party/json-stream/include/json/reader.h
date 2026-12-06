// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include <json/error.h>

#ifdef __cplusplus
extern "C" {
#endif

/** The storage size of a JsonReader, in bytes */
#define JSON_READER_SIZE 256

/**
 * A streaming pull parser for JSON, see json::Reader in <json/Reader.hpp> for how it works.
 * The caller owns the storage, e.g. on the stack: the reader doesn't allocate memory and needs no cleanup.
 */
typedef union JsonReader {
    unsigned char opaque[JSON_READER_SIZE];
    uint64_t align_u64;
    double align_double;
    void* align_pointer;
} JsonReader;

/** The type of a JSON value */
typedef enum JsonType {
    JSON_TYPE_NONE,
    JSON_TYPE_OBJECT,
    JSON_TYPE_ARRAY,
    JSON_TYPE_STRING,
    JSON_TYPE_NUMBER,
    JSON_TYPE_BOOL,
    JSON_TYPE_NULL
} JsonType;

/**
 * Reads the next chunk of the input
 * @return the number of bytes written to @a buffer (at most @a size), 0 at the end of the input, or a negative value on error
 */
typedef int32_t (*JsonReadFunction)(void* context, char* buffer, size_t size);

/**
 * Where a reader gets its input: a function that reads the next chunk, and its context.
 * Use json_source_file() for a FILE*, or set both fields for a source of your own, e.g. an HTTP response.
 */
typedef struct JsonSource {
    JsonReadFunction read;
    void* context;
} JsonSource;

/** Reads a FILE*, which must stay open while the reader is used */
JsonSource json_source_file(FILE* file);

/** Receives a part of a string. The parts of one string are passed in order, and may split a UTF-8 sequence. */
typedef void (*JsonChunkFunction)(void* context, const char* data, size_t size);

/**
 * Reads the input of a source in chunks
 * @param[in] buffer receives the chunks, it must stay valid while the reader is used. Any size works.
 */
void json_reader_init(JsonReader* reader, JsonSource source, char* buffer, size_t buffer_size);

/** Reads JSON that is in memory, without copying it. @a data must stay valid while the reader is used. */
void json_reader_init_memory(JsonReader* reader, const char* data, size_t size);

bool json_reader_enter_object(JsonReader* reader);

/**
 * @param[out] key the key, NUL-terminated and valid until the next call
 * @param[out] key_length the length of @a key, or NULL
 * @return true when there is a member, false at the end of the object or on error
 */
bool json_reader_next_key(JsonReader* reader, const char** key, size_t* key_length);

bool json_reader_enter_array(JsonReader* reader);

/** @return true when there is an item, false at the end of the array or on error */
bool json_reader_next_item(JsonReader* reader);

JsonType json_reader_peek(JsonReader* reader);

bool json_reader_read_bool(JsonReader* reader, bool* out);
bool json_reader_read_int32(JsonReader* reader, int32_t* out);
bool json_reader_read_int64(JsonReader* reader, int64_t* out);
bool json_reader_read_uint32(JsonReader* reader, uint32_t* out);
bool json_reader_read_uint64(JsonReader* reader, uint64_t* out);
bool json_reader_read_double(JsonReader* reader, double* out);

/** Reads a string into a NUL-terminated buffer. JSON_ERROR_OVERFLOW when it doesn't fit, which leaves the buffer empty. */
bool json_reader_read_string(JsonReader* reader, char* out, size_t size);

/**
 * Reads a string and keeps at most its first @a size - 1 bytes, NUL-terminated. The rest is skipped without an error.
 * It is never cut inside a UTF-8 character.
 * @param[out] truncated set to whether the string was cut, or NULL
 */
bool json_reader_read_string_truncated(JsonReader* reader, char* out, size_t size, bool* truncated);

/** Reads a string in parts, for strings of any length */
bool json_reader_read_string_chunks(JsonReader* reader, JsonChunkFunction on_chunk, void* context);

/** @return true when the pending value is null, which is then consumed. False without an error otherwise. */
bool json_reader_read_null(JsonReader* reader);

bool json_reader_skip(JsonReader* reader);
bool json_reader_leave(JsonReader* reader);

/** @return true when the whole input was valid and every read succeeded */
bool json_reader_finish(JsonReader* reader);

JsonError json_reader_get_error(const JsonReader* reader);
const char* json_reader_get_error_message(const JsonReader* reader);
size_t json_reader_get_offset(const JsonReader* reader);

/** @return true when the key of json_reader_next_key() equals @a text */
bool json_key_equals(const char* key, size_t key_length, const char* text);

#ifdef __cplusplus
}
#endif
