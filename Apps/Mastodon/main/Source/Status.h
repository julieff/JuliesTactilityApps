#pragma once

#include <tactility/std/vector.hpp>

#include <string>
#include <vector>

namespace mastodon {

struct Status {
    std::string id;
    /** The id of the timeline entry, which is the boost's own id for a boost: the max_id of the next page */
    std::string cursorId;
    std::string account;
    std::string displayName;
    std::string content;
    std::string spoiler;
    std::string visibility;
    std::string createdAt;
    std::string boostedBy;
    /** The titles of the server-side filters with the "warn" action that matched */
    std::string filterTitle;
    std::vector<std::string> mentions;
    bool favourited = false;
    bool reblogged = false;
    bool sensitive = false;
    bool filtered = false;
    bool hasMedia = false;
    bool hasPoll = false;
    bool truncated = false;
};

struct Account {
    std::string acct;
    /** The default visibility of new posts (source.privacy), empty when the server didn't say */
    std::string privacy;
};

/**
 * Parsing is transactional: on failure, the outputs are unchanged.
 * Statuses that a server-side filter with the "hide" action matched are left out of out, but counted in received,
 * and nextCursor is the id of the last status of the page, hidden or not.
 */
bool parseTimeline(const std::string& json, tt::std::vector<Status>& out, std::string& error, size_t& received,
                   std::string& nextCursor);
bool parseAccount(const std::string& json, Account& out);
/** Reads a non-empty string member of a top-level object, which must be present once */
bool jsonObjectString(const std::string& json, const char* name, std::string& out);

}
