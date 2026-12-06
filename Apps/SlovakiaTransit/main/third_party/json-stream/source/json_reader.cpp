// SPDX-License-Identifier: Apache-2.0
#include <json/reader.h>

#include <json/Reader.hpp>

#include <cstring>
#include <new>

static_assert(sizeof(json::Reader) <= JSON_READER_SIZE, "JSON_READER_SIZE is too small");
static_assert(alignof(json::Reader) <= alignof(JsonReader), "JsonReader isn't aligned enough");

static_assert(static_cast<int>(json::Type::Null) == JSON_TYPE_NULL);
static_assert(static_cast<int>(json::Error::InvalidNumber) == JSON_ERROR_INVALID_NUMBER);

namespace {

json::Reader& get(JsonReader* reader) {
    return *std::launder(reinterpret_cast<json::Reader*>(reader->opaque));
}

const json::Reader& get(const JsonReader* reader) {
    return *std::launder(reinterpret_cast<const json::Reader*>(reader->opaque));
}

}

extern "C" {

const char* json_error_message(JsonError error) {
    return json::errorMessage(static_cast<json::Error>(error));
}

JsonSource json_source_file(FILE* file) {
    const json::Source source = json::Source::file(file);
    return { source.read, source.context };
}

void json_reader_init(JsonReader* reader, JsonSource source, char* buffer, size_t buffer_size) {
    new (reader->opaque) json::Reader(json::Source { source.read, source.context }, buffer, buffer_size);
}

void json_reader_init_memory(JsonReader* reader, const char* data, size_t size) {
    new (reader->opaque) json::Reader(std::string_view(data, size));
}

bool json_reader_enter_object(JsonReader* reader) {
    return get(reader).enterObject();
}

bool json_reader_next_key(JsonReader* reader, const char** key, size_t* key_length) {
    std::string_view view;
    if (!get(reader).nextKey(view)) {
        return false;
    }
    // The key buffer of the reader is NUL-terminated
    *key = view.data();
    if (key_length != nullptr) {
        *key_length = view.size();
    }
    return true;
}

bool json_reader_enter_array(JsonReader* reader) {
    return get(reader).enterArray();
}

bool json_reader_next_item(JsonReader* reader) {
    return get(reader).nextItem();
}

JsonType json_reader_peek(JsonReader* reader) {
    return static_cast<JsonType>(get(reader).peek());
}

bool json_reader_read_bool(JsonReader* reader, bool* out) {
    return get(reader).read(*out);
}

bool json_reader_read_int32(JsonReader* reader, int32_t* out) {
    return get(reader).read(*out);
}

bool json_reader_read_int64(JsonReader* reader, int64_t* out) {
    return get(reader).read(*out);
}

bool json_reader_read_uint32(JsonReader* reader, uint32_t* out) {
    return get(reader).read(*out);
}

bool json_reader_read_uint64(JsonReader* reader, uint64_t* out) {
    return get(reader).read(*out);
}

bool json_reader_read_double(JsonReader* reader, double* out) {
    return get(reader).read(*out);
}

bool json_reader_read_string(JsonReader* reader, char* out, size_t size) {
    return get(reader).read(out, size);
}

bool json_reader_read_string_truncated(JsonReader* reader, char* out, size_t size, bool* truncated) {
    return get(reader).readTruncated(out, size, truncated);
}

bool json_reader_read_string_chunks(JsonReader* reader, JsonChunkFunction on_chunk, void* context) {
    return get(reader).readString(on_chunk, context);
}

bool json_reader_read_null(JsonReader* reader) {
    return get(reader).readNull();
}

bool json_reader_skip(JsonReader* reader) {
    return get(reader).skip();
}

bool json_reader_leave(JsonReader* reader) {
    return get(reader).leave();
}

bool json_reader_finish(JsonReader* reader) {
    return get(reader).finish();
}

JsonError json_reader_get_error(const JsonReader* reader) {
    return static_cast<JsonError>(get(reader).error());
}

const char* json_reader_get_error_message(const JsonReader* reader) {
    return get(reader).errorMessage();
}

size_t json_reader_get_offset(const JsonReader* reader) {
    return get(reader).offset();
}

bool json_key_equals(const char* key, size_t key_length, const char* text) {
    return strlen(text) == key_length && memcmp(key, text, key_length) == 0;
}

}
