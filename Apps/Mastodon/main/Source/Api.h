#pragma once

#include "Http.h"
#include "Status.h"
#include "Storage.h"

#include <tactility/std/vector.hpp>

namespace mastodon {

enum class Operation { Register, Exchange, Verify, Public, Home, Post, Favourite, Boost, Revoke };

struct Job {
    Operation operation = Operation::Public;
    Credentials credentials;
    std::string verifier;
    std::string code;
    /** The max_id of the next page, empty for the newest */
    std::string cursor;
    std::string statusId;
    std::string text;
    std::string spoiler;
    /** Empty for the account's default */
    std::string visibility;
    std::string idempotencyKey;
    /**
     * Register: a local callback to allow besides the out-of-band code, or empty for the code only.
     * Exchange: the redirect URI that the authorization used, empty for the out-of-band code.
     */
    std::string redirectUri;
    bool undo = false;
};

struct ApiResult {
    Operation operation = Operation::Public;
    Credentials credentials;
    Account account;
    tt::std::vector<Status> statuses;
    /** Timeline: statuses on the page before filtering, and the max_id of the next older page */
    size_t received = 0;
    std::string nextCursor;
    /** The HTTP status, 0 when no response arrived */
    int httpStatus = 0;
    std::string error;
    /** A post may have been published although it failed */
    bool uncertain = false;
};

constexpr const char* OAUTH_SCOPE = "read:accounts read:statuses write:statuses write:favourites";
constexpr const char* OAUTH_REDIRECT = "urn:ietf:wg:oauth:2.0:oob";
constexpr const char* CLIENT_NAME = "Tactility Mastodon";
constexpr size_t TIMELINE_PAGE = 20;
constexpr size_t MAX_POST_LENGTH = 500;

/** @param redirectUri the local callback, or empty for the out-of-band code */
std::string authorizationUrl(const Credentials& credentials, const std::string& challenge,
                             const std::string& redirectUri, const std::string& state);
ApiResult execute(Http& http, const Job& job);

/** The visibility of a reply: the account's default, but never more public than the post it replies to */
std::string replyVisibility(const std::string& accountDefault, const std::string& source);
/** "@author @mention " for a reply, without the own account and without duplicates */
std::string replyPrefix(const Status& status, const std::string& ownAcct);
/** Favourites are always allowed, boosts only for public and unlisted posts */
bool canBoost(const Status& status);

}
