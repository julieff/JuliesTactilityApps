#pragma once

#include <tactility/std/vector.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace mastodon {

struct PollOption {
    std::string title;
    uint32_t votes = 0;
};

struct Poll {
    std::string id;
    bool expired = false;
    bool multiple = false;
    /** Whether the signed-in account has voted: true when the server says so, else false */
    bool voted = false;
    uint32_t votes = 0;
    tt::std::vector<PollOption> options;
    /** The indexes of the options that the signed-in account voted for */
    tt::std::vector<uint32_t> ownVotes;
};

struct Status {
    std::string id;
    /** The id of the timeline entry, which is the boost's own id for a boost: the max_id of the next page */
    std::string cursorId;
    std::string accountId;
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
    Poll poll;
    bool favourited = false;
    bool reblogged = false;
    bool sensitive = false;
    bool filtered = false;
    bool hasMedia = false;
    bool hasPoll = false;
    bool pinned = false;
    bool truncated = false;
};

struct Account {
    std::string id;
    std::string acct;
    /** The default visibility of new posts (source.privacy), empty when the server didn't say */
    std::string privacy;
};

struct Profile {
    std::string id;
    std::string acct;
    std::string displayName;
    /** The bio as plain text */
    std::string note;
    uint32_t followers = 0;
    uint32_t following = 0;
    uint32_t statuses = 0;
    bool locked = false;
};

struct Relationship {
    bool following = false;
    bool requested = false;
    bool followedBy = false;
    bool muting = false;
    bool blocking = false;
    bool blockedBy = false;
};

struct SearchResult {
    tt::std::vector<Profile> accounts;
    tt::std::vector<Status> statuses;
};

/**
 * Parsing is transactional: on failure, the outputs are unchanged.
 * Statuses that a server-side filter with the "hide" action matched are left out of out, but counted in received,
 * and nextCursor is the id of the last status of the page, hidden or not.
 */
bool parseTimeline(const std::string& json, tt::std::vector<Status>& out, std::string& error, size_t& received,
                   std::string& nextCursor);
bool parseAccount(const std::string& json, Account& out);
bool parseProfile(const std::string& json, Profile& out);
bool parseStatus(const std::string& json, Status& out);
bool parsePoll(const std::string& json, Poll& out);
/** A relationship, as the server answers to a change of one: a single object */
bool parseRelationship(const std::string& json, Relationship& out);
/** The relationships of accounts, as the server answers to a lookup: an array with one entry per account */
bool parseRelationships(const std::string& json, tt::std::vector<Relationship>& out);
/** Accounts and posts of a search, at most ten of each */
bool parseSearch(const std::string& json, SearchResult& out, std::string& error);
/** Reads a non-empty string member of a top-level object, which must be present once */
bool jsonObjectString(const std::string& json, const char* name, std::string& out);

}
