#include "Status.h"
#include "Text.h"

#include <json/reader.h>

#include <cstring>

namespace mastodon {
namespace {

constexpr size_t MAX_STATUSES = 40;
constexpr size_t MAX_MENTIONS = 32;
constexpr size_t MAX_POLL_OPTIONS = 8;
constexpr size_t MAX_SEARCH_RESULTS = 10;

bool readText(JsonReader* reader, std::string& out, bool& truncated, size_t limit = 4096) {
    std::vector<char> buffer(limit + 1);
    bool cut = false;
    if (!json_reader_read_string_truncated(reader, buffer.data(), buffer.size(), &cut)) return false;
    out.assign(buffer.data());
    truncated |= cut;
    return true;
}

/** Drops a tag that the cut of truncated content left open, so that no part of a tag is shown */
void dropOpenTag(std::string& html) {
    const size_t open = html.rfind('<');
    if (open != std::string::npos && html.find('>', open) == std::string::npos) html.erase(open);
}

bool readExactText(JsonReader* reader, std::string& out, size_t limit) {
    bool truncated = false;
    return readText(reader, out, truncated, limit) && !truncated;
}

/** A flag that a server may send as null, as it does for the relationship of a signed-out viewer */
bool readFlag(JsonReader* reader, bool& out) {
    if (json_reader_peek(reader) == JSON_TYPE_NULL) return json_reader_read_null(reader);
    return json_reader_read_bool(reader, &out);
}

bool readPoll(JsonReader* reader, Poll& poll, bool& truncated) {
    if (!json_reader_enter_object(reader)) return false;
    Poll parsed;
    const char* key;
    size_t size;
    while (json_reader_next_key(reader, &key, &size)) {
        if (json_key_equals(key, size, "id")) {
            if (!readExactText(reader, parsed.id, 256)) return false;
        } else if (json_key_equals(key, size, "expired")) {
            if (!json_reader_read_bool(reader, &parsed.expired)) return false;
        } else if (json_key_equals(key, size, "multiple")) {
            if (!json_reader_read_bool(reader, &parsed.multiple)) return false;
        } else if (json_key_equals(key, size, "voted")) {
            if (!readFlag(reader, parsed.voted)) return false;
        } else if (json_key_equals(key, size, "votes_count")) {
            if (!json_reader_read_uint32(reader, &parsed.votes)) return false;
        } else if (json_key_equals(key, size, "options")) {
            if (json_reader_peek(reader) == JSON_TYPE_NULL) {
                if (!json_reader_read_null(reader)) return false;
                continue;
            }
            if (!json_reader_enter_array(reader)) return false;
            while (json_reader_next_item(reader)) {
                if (!json_reader_enter_object(reader)) return false;
                PollOption option;
                while (json_reader_next_key(reader, &key, &size)) {
                    if (json_key_equals(key, size, "title")) {
                        if (!readText(reader, option.title, truncated, 256)) return false;
                    } else if (json_key_equals(key, size, "votes_count")) {
                        if (!json_reader_read_uint32(reader, &option.votes)) return false;
                    }
                }
                if (json_reader_get_error(reader) != JSON_ERROR_NONE) return false;
                if (parsed.options.size() < MAX_POLL_OPTIONS) parsed.options.push_back(std::move(option));
                else truncated = true;
            }
            if (json_reader_get_error(reader) != JSON_ERROR_NONE) return false;
        } else if (json_key_equals(key, size, "own_votes")) {
            if (json_reader_peek(reader) == JSON_TYPE_NULL) {
                if (!json_reader_read_null(reader)) return false;
                continue;
            }
            if (!json_reader_enter_array(reader)) return false;
            while (json_reader_next_item(reader)) {
                uint32_t index = 0;
                if (!json_reader_read_uint32(reader, &index)) return false;
                if (parsed.ownVotes.size() < MAX_POLL_OPTIONS) parsed.ownVotes.push_back(index);
            }
            if (json_reader_get_error(reader) != JSON_ERROR_NONE) return false;
        }
    }
    if (json_reader_get_error(reader) != JSON_ERROR_NONE || parsed.id.empty()) return false;
    poll = std::move(parsed);
    return true;
}

bool readAccount(JsonReader* reader, Status& status) {
    if (!json_reader_enter_object(reader)) return false;
    const char* key;
    size_t size;
    while (json_reader_next_key(reader, &key, &size)) {
        if (json_key_equals(key, size, "id")) {
            if (!readExactText(reader, status.accountId, 256)) return false;
        } else if (json_key_equals(key, size, "acct")) {
            if (!readExactText(reader, status.account, 256)) return false;
        } else if (json_key_equals(key, size, "display_name")) {
            if (!readText(reader, status.displayName, status.truncated, 256)) return false;
        }
    }
    return json_reader_get_error(reader) == JSON_ERROR_NONE;
}

bool readMentions(JsonReader* reader, Status& status) {
    if (!json_reader_enter_array(reader)) return false;
    while (json_reader_next_item(reader)) {
        if (!json_reader_enter_object(reader)) return false;
        std::string acct;
        const char* key;
        size_t size;
        while (json_reader_next_key(reader, &key, &size)) {
            if (json_key_equals(key, size, "acct") && !readExactText(reader, acct, 256)) return false;
        }
        if (!acct.empty()) {
            if (status.mentions.size() >= MAX_MENTIONS) status.truncated = true;
            else status.mentions.push_back(std::move(acct));
        }
    }
    return json_reader_get_error(reader) == JSON_ERROR_NONE;
}

// Each result is {"filter":{"title":...,"filter_action":"warn"|"hide"|"blur"},...}. Text is never blurred here,
// so "blur" (which is meant for media) shows the status as it is; any other unknown action warns, to be safe.
bool readFilterResult(JsonReader* reader, Status& status, bool& hide) {
    if (!json_reader_enter_object(reader)) return false;
    std::string title, action;
    const char* key;
    size_t size;
    while (json_reader_next_key(reader, &key, &size)) {
        if (!json_key_equals(key, size, "filter")) continue;
        if (!json_reader_enter_object(reader)) return false;
        while (json_reader_next_key(reader, &key, &size)) {
            if (json_key_equals(key, size, "title")) {
                if (!readText(reader, title, status.truncated, 128)) return false;
            } else if (json_key_equals(key, size, "filter_action")) {
                if (!readText(reader, action, status.truncated, 32)) return false;
            }
        }
    }
    if (json_reader_get_error(reader) != JSON_ERROR_NONE) return false;
    if (action == "hide") {
        hide = true;
    } else if (action != "blur") {
        status.filtered = true;
        if (!title.empty() && status.filterTitle.find(title) == std::string::npos && status.filterTitle.size() < 256) {
            if (!status.filterTitle.empty()) status.filterTitle += ", ";
            status.filterTitle += title;
        }
    }
    return true;
}

bool readFilters(JsonReader* reader, Status& status, bool& hide) {
    if (!json_reader_enter_array(reader)) return false;
    while (json_reader_next_item(reader)) {
        if (!readFilterResult(reader, status, hide)) return false;
    }
    return json_reader_get_error(reader) == JSON_ERROR_NONE;
}

bool readPresence(JsonReader* reader, bool& out) {
    if (!json_reader_enter_array(reader)) return false;
    while (json_reader_next_item(reader)) out = true;
    return json_reader_get_error(reader) == JSON_ERROR_NONE;
}

bool readStatus(JsonReader* reader, Status& status, bool& hide, bool nested) {
    if (!json_reader_enter_object(reader)) return false;
    Status reblog;
    bool hasReblog = false;
    const char* key;
    size_t size;
    while (json_reader_next_key(reader, &key, &size)) {
        if (json_key_equals(key, size, "id")) {
            if (!readExactText(reader, status.id, 256)) return false;
        } else if (json_key_equals(key, size, "content")) {
            bool cut = false;
            if (!readText(reader, status.content, cut)) return false;
            if (cut) {
                dropOpenTag(status.content);
                status.truncated = true;
            }
        } else if (json_key_equals(key, size, "spoiler_text")) {
            if (!readText(reader, status.spoiler, status.truncated, 1024)) return false;
        } else if (json_key_equals(key, size, "visibility")) {
            if (!readExactText(reader, status.visibility, 32)) return false;
        } else if (json_key_equals(key, size, "created_at")) {
            if (!readText(reader, status.createdAt, status.truncated, 64)) return false;
        } else if (json_key_equals(key, size, "account")) {
            if (!readAccount(reader, status)) return false;
        } else if (json_key_equals(key, size, "mentions")) {
            if (!readMentions(reader, status)) return false;
        } else if (json_key_equals(key, size, "favourited")) {
            if (!json_reader_read_bool(reader, &status.favourited)) return false;
        } else if (json_key_equals(key, size, "reblogged")) {
            if (!json_reader_read_bool(reader, &status.reblogged)) return false;
        } else if (json_key_equals(key, size, "sensitive")) {
            if (!json_reader_read_bool(reader, &status.sensitive)) return false;
        } else if (json_key_equals(key, size, "filtered")) {
            if (!readFilters(reader, status, hide)) return false;
        } else if (json_key_equals(key, size, "media_attachments")) {
            if (!readPresence(reader, status.hasMedia)) return false;
        } else if (json_key_equals(key, size, "poll")) {
            if (json_reader_peek(reader) == JSON_TYPE_NULL) {
                if (!json_reader_read_null(reader)) return false;
            } else {
                if (!readPoll(reader, status.poll, status.truncated)) return false;
                status.hasPoll = true;
            }
        } else if (json_key_equals(key, size, "pinned")) {
            if (!json_reader_read_bool(reader, &status.pinned)) return false;
        } else if (json_key_equals(key, size, "reblog") && json_reader_peek(reader) != JSON_TYPE_NULL) {
            if (nested || !readStatus(reader, reblog, hide, true)) return false;
            hasReblog = true;
        }
    }
    if (json_reader_get_error(reader) != JSON_ERROR_NONE || status.id.empty() || status.account.empty()) return false;
    status.cursorId = status.id;
    status.content = htmlToText(status.content);
    if (hasReblog) {
        reblog.boostedBy = status.displayName.empty() ? status.account : status.displayName;
        reblog.filtered |= status.filtered;
        reblog.truncated |= status.truncated;
        if (reblog.filterTitle.empty()) reblog.filterTitle = status.filterTitle;
        reblog.cursorId = status.id;
        status = std::move(reblog);
    }
    return true;
}

bool readProfile(JsonReader* reader, Profile& profile) {
    if (!json_reader_enter_object(reader)) return false;
    Profile parsed;
    const char* key;
    size_t size;
    bool truncated = false;
    while (json_reader_next_key(reader, &key, &size)) {
        if (json_key_equals(key, size, "id")) {
            if (!readExactText(reader, parsed.id, 256)) return false;
        } else if (json_key_equals(key, size, "acct")) {
            if (!readExactText(reader, parsed.acct, 256)) return false;
        } else if (json_key_equals(key, size, "display_name")) {
            if (!readText(reader, parsed.displayName, truncated, 256)) return false;
        } else if (json_key_equals(key, size, "note")) {
            std::string html;
            bool cut = false;
            if (!readText(reader, html, cut, 4096)) return false;
            if (cut) dropOpenTag(html);
            parsed.note = htmlToText(html);
        } else if (json_key_equals(key, size, "followers_count")) {
            if (!json_reader_read_uint32(reader, &parsed.followers)) return false;
        } else if (json_key_equals(key, size, "following_count")) {
            if (!json_reader_read_uint32(reader, &parsed.following)) return false;
        } else if (json_key_equals(key, size, "statuses_count")) {
            if (!json_reader_read_uint32(reader, &parsed.statuses)) return false;
        } else if (json_key_equals(key, size, "locked")) {
            if (!json_reader_read_bool(reader, &parsed.locked)) return false;
        }
    }
    if (json_reader_get_error(reader) != JSON_ERROR_NONE || parsed.id.empty() || parsed.acct.empty()) return false;
    profile = std::move(parsed);
    return true;
}

bool readRelationship(JsonReader* reader, Relationship& relationship) {
    if (!json_reader_enter_object(reader)) return false;
    Relationship parsed;
    const char* key;
    size_t size;
    while (json_reader_next_key(reader, &key, &size)) {
        if (json_key_equals(key, size, "following")) {
            if (!readFlag(reader, parsed.following)) return false;
        } else if (json_key_equals(key, size, "requested")) {
            if (!readFlag(reader, parsed.requested)) return false;
        } else if (json_key_equals(key, size, "followed_by")) {
            if (!readFlag(reader, parsed.followedBy)) return false;
        } else if (json_key_equals(key, size, "muting")) {
            if (!readFlag(reader, parsed.muting)) return false;
        } else if (json_key_equals(key, size, "blocking")) {
            if (!readFlag(reader, parsed.blocking)) return false;
        } else if (json_key_equals(key, size, "blocked_by")) {
            if (!readFlag(reader, parsed.blockedBy)) return false;
        }
    }
    if (json_reader_get_error(reader) != JSON_ERROR_NONE) return false;
    relationship = parsed;
    return true;
}

}

bool parseTimeline(const std::string& json, tt::std::vector<Status>& out, std::string& error, size_t& received,
                   std::string& nextCursor) {
    JsonReader reader;
    json_reader_init_memory(&reader, json.data(), json.size());
    tt::std::vector<Status> parsed;
    size_t count = 0;
    std::string lastId;
    if (!json_reader_enter_array(&reader)) {
        error = "Expected a timeline";
        return false;
    }
    while (json_reader_next_item(&reader)) {
        if (count >= MAX_STATUSES) {
            error = "Too many statuses";
            return false;
        }
        Status status;
        bool hide = false;
        if (!readStatus(&reader, status, hide, false)) {
            error = "Invalid status";
            return false;
        }
        count++;
        lastId = status.cursorId;
        if (!hide) parsed.push_back(std::move(status));
    }
    if (!json_reader_finish(&reader)) {
        error = "Invalid timeline JSON";
        return false;
    }
    out = std::move(parsed);
    received = count;
    nextCursor = std::move(lastId);
    error.clear();
    return true;
}

bool parseAccount(const std::string& json, Account& out) {
    JsonReader reader;
    json_reader_init_memory(&reader, json.data(), json.size());
    if (!json_reader_enter_object(&reader)) return false;
    Account account;
    const char* key;
    size_t size;
    while (json_reader_next_key(&reader, &key, &size)) {
        if (json_key_equals(key, size, "id")) {
            if (!readExactText(&reader, account.id, 256)) return false;
        } else if (json_key_equals(key, size, "acct")) {
            if (!readExactText(&reader, account.acct, 256)) return false;
        } else if (json_key_equals(key, size, "source") && json_reader_peek(&reader) == JSON_TYPE_OBJECT) {
            if (!json_reader_enter_object(&reader)) return false;
            while (json_reader_next_key(&reader, &key, &size)) {
                if (json_key_equals(key, size, "privacy") && json_reader_peek(&reader) == JSON_TYPE_STRING &&
                    !readExactText(&reader, account.privacy, 32)) return false;
            }
        }
    }
    if (!json_reader_finish(&reader) || account.acct.empty()) return false;
    out = std::move(account);
    return true;
}

bool parseStatus(const std::string& json, Status& out) {
    JsonReader reader;
    json_reader_init_memory(&reader, json.data(), json.size());
    Status status;
    bool hide = false;
    if (!readStatus(&reader, status, hide, false) || !json_reader_finish(&reader)) return false;
    out = std::move(status);
    return true;
}

bool parsePoll(const std::string& json, Poll& out) {
    JsonReader reader;
    json_reader_init_memory(&reader, json.data(), json.size());
    Poll poll;
    bool truncated = false;
    if (!readPoll(&reader, poll, truncated) || !json_reader_finish(&reader)) return false;
    out = std::move(poll);
    return true;
}

bool parseProfile(const std::string& json, Profile& out) {
    JsonReader reader;
    json_reader_init_memory(&reader, json.data(), json.size());
    Profile profile;
    if (!readProfile(&reader, profile) || !json_reader_finish(&reader)) return false;
    out = std::move(profile);
    return true;
}

bool parseRelationship(const std::string& json, Relationship& out) {
    JsonReader reader;
    json_reader_init_memory(&reader, json.data(), json.size());
    Relationship relationship;
    if (!readRelationship(&reader, relationship) || !json_reader_finish(&reader)) return false;
    out = relationship;
    return true;
}

bool parseRelationships(const std::string& json, tt::std::vector<Relationship>& out) {
    JsonReader reader;
    json_reader_init_memory(&reader, json.data(), json.size());
    if (!json_reader_enter_array(&reader)) return false;
    tt::std::vector<Relationship> parsed;
    while (json_reader_next_item(&reader)) {
        Relationship relationship;
        if (!readRelationship(&reader, relationship)) return false;
        parsed.push_back(relationship);
    }
    if (!json_reader_finish(&reader)) return false;
    out = std::move(parsed);
    return true;
}

bool parseSearch(const std::string& json, SearchResult& out, std::string& error) {
    JsonReader reader;
    json_reader_init_memory(&reader, json.data(), json.size());
    SearchResult parsed;
    if (!json_reader_enter_object(&reader)) {
        error = "Invalid search results";
        return false;
    }
    const char* key;
    size_t size;
    while (json_reader_next_key(&reader, &key, &size)) {
        if (json_key_equals(key, size, "accounts")) {
            if (!json_reader_enter_array(&reader)) {
                error = "Invalid search results";
                return false;
            }
            while (json_reader_next_item(&reader)) {
                Profile profile;
                if (!readProfile(&reader, profile)) {
                    error = "Invalid search results";
                    return false;
                }
                if (parsed.accounts.size() < MAX_SEARCH_RESULTS) parsed.accounts.push_back(std::move(profile));
            }
        } else if (json_key_equals(key, size, "statuses")) {
            if (!json_reader_enter_array(&reader)) {
                error = "Invalid search results";
                return false;
            }
            while (json_reader_next_item(&reader)) {
                Status status;
                bool hide = false;
                if (!readStatus(&reader, status, hide, false)) {
                    error = "Invalid search results";
                    return false;
                }
                if (!hide && parsed.statuses.size() < MAX_SEARCH_RESULTS) parsed.statuses.push_back(std::move(status));
            }
        }
    }
    if (!json_reader_finish(&reader)) {
        error = "Invalid search results";
        return false;
    }
    out = std::move(parsed);
    error.clear();
    return true;
}

bool jsonObjectString(const std::string& json, const char* name, std::string& out) {
    JsonReader reader;
    json_reader_init_memory(&reader, json.data(), json.size());
    if (!json_reader_enter_object(&reader)) return false;
    bool found = false;
    std::string value;
    const char* key;
    size_t size;
    while (json_reader_next_key(&reader, &key, &size)) {
        if (json_key_equals(key, size, name)) {
            if (found || !readExactText(&reader, value, 1024)) return false;
            found = true;
        }
    }
    if (!json_reader_finish(&reader) || !found || value.empty()) return false;
    out = std::move(value);
    return true;
}

}
