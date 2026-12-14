#include "Api.h"
#include "Text.h"

#include <algorithm>

namespace mastodon {
namespace {

std::string field(const char* key, const std::string& value) {
    return std::string(key) + "=" + formEncode(value);
}

bool needsToken(Operation operation) {
    switch (operation) {
        case Operation::Verify:
        case Operation::Home:
        case Operation::Post:
        case Operation::Favourite:
        case Operation::Boost:
        case Operation::Revoke:
        case Operation::Search:
        case Operation::Relationship:
        case Operation::Follow:
        case Operation::Unfollow:
        case Operation::Mute:
        case Operation::Unmute:
        case Operation::Block:
        case Operation::Unblock:
        case Operation::Vote:
        case Operation::Pin:
        case Operation::Unpin:
            return true;
        default:
            return false;
    }
}

/** Operations that need a scope which tokens signed in before the search and account features don't have */
bool needsNewScope(Operation operation) {
    switch (operation) {
        case Operation::Search:
        case Operation::Relationship:
        case Operation::Follow:
        case Operation::Unfollow:
        case Operation::Mute:
        case Operation::Unmute:
        case Operation::Block:
        case Operation::Unblock:
        case Operation::Pin:
        case Operation::Unpin:
            return true;
        default:
            return false;
    }
}

/** The path segment of the account action, which the server names like this */
const char* accountAction(Operation operation) {
    switch (operation) {
        case Operation::Follow: return "follow";
        case Operation::Unfollow: return "unfollow";
        case Operation::Mute: return "mute";
        case Operation::Unmute: return "unmute";
        case Operation::Block: return "block";
        case Operation::Unblock: return "unblock";
        default: return "";
    }
}

// From most to least public
int visibilityRank(const std::string& visibility) {
    if (visibility == "public") return 0;
    if (visibility == "unlisted") return 1;
    if (visibility == "private") return 2;
    if (visibility == "direct") return 3;
    return -1;
}

bool validStatusId(const std::string& id) {
    if (id.empty() || id.size() > 64) return false;
    return std::all_of(id.begin(), id.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_';
    });
}

}

std::string authorizationUrl(const Credentials& credentials, const std::string& challenge,
                             const std::string& redirectUri, const std::string& state) {
    std::string url = credentials.origin + "/oauth/authorize?response_type=code&" +
                      field("client_id", credentials.clientId) + "&" +
                      field("redirect_uri", redirectUri.empty() ? OAUTH_REDIRECT : redirectUri.c_str()) + "&" +
                      field("scope", OAUTH_SCOPE) + "&" + field("code_challenge", challenge) +
                      "&code_challenge_method=S256";
    if (!state.empty()) url += "&" + field("state", state);
    return url;
}

ApiResult execute(Http& http, const Job& job) {
    ApiResult result;
    result.operation = job.operation;
    result.credentials = job.credentials;
    result.accountId = job.accountId;
    result.query = job.query;
    result.pinnedOnly = job.pinnedOnly;
    std::string origin;
    if (!serverOrigin(job.credentials.origin, origin) || origin != job.credentials.origin) {
        result.error = "Invalid HTTPS server origin";
        return result;
    }
    if (needsToken(job.operation) && job.credentials.token.empty()) {
        result.error = "Sign in first";
        return result;
    }

    std::string path, body;
    const char* method = "GET";
    std::string token;
    switch (job.operation) {
        case Operation::Register:
            method = "POST";
            path = "/api/v1/apps";
            // Several redirect URIs are separated by a newline: both ways to sign in stay possible
            body = field("client_name", CLIENT_NAME) + "&" +
                   field("redirect_uris", job.redirectUri.empty() ? std::string(OAUTH_REDIRECT)
                                                                  : job.redirectUri + "\n" + OAUTH_REDIRECT) +
                   "&" + field("scopes", OAUTH_SCOPE);
            break;
        case Operation::Exchange:
            if (job.code.empty() || job.verifier.empty() || job.credentials.clientId.empty()) {
                result.error = "Enter the authorization code";
                return result;
            }
            method = "POST";
            path = "/oauth/token";
            body = "grant_type=authorization_code&" + field("client_id", job.credentials.clientId) + "&" +
                   field("client_secret", job.credentials.clientSecret) + "&" +
                   field("redirect_uri", job.redirectUri.empty() ? OAUTH_REDIRECT : job.redirectUri.c_str()) +
                   "&" + field("code", job.code) + "&" + field("code_verifier", job.verifier) + "&" +
                   field("scope", OAUTH_SCOPE);
            break;
        case Operation::Verify:
            path = "/api/v1/accounts/verify_credentials";
            token = job.credentials.token;
            break;
        case Operation::Public:
        case Operation::Home:
            path = job.operation == Operation::Public ? "/api/v1/timelines/public?limit=" :
                                                        "/api/v1/timelines/home?limit=";
            path += std::to_string(TIMELINE_PAGE);
            if (!job.cursor.empty()) {
                if (!validStatusId(job.cursor)) {
                    result.error = "Invalid timeline position";
                    return result;
                }
                path += "&" + field("max_id", job.cursor);
            }
            // The public timeline also works without an account, where the server allows it
            token = job.credentials.token;
            break;
        case Operation::Post:
            if (job.text.empty()) {
                result.error = "Write something first";
                return result;
            }
            if (!job.statusId.empty() && !validStatusId(job.statusId)) {
                result.error = "Invalid post";
                return result;
            }
            method = "POST";
            path = "/api/v1/statuses";
            token = job.credentials.token;
            body = field("status", job.text);
            if (!job.spoiler.empty()) body += "&" + field("spoiler_text", job.spoiler);
            if (!job.statusId.empty()) body += "&" + field("in_reply_to_id", job.statusId);
            if (!job.visibility.empty()) {
                if (visibilityRank(job.visibility) < 0) {
                    result.error = "Invalid visibility";
                    return result;
                }
                body += "&" + field("visibility", job.visibility);
            }
            break;
        case Operation::Favourite:
        case Operation::Boost:
            if (!validStatusId(job.statusId)) {
                result.error = "Invalid post";
                return result;
            }
            method = "POST";
            path = "/api/v1/statuses/" + job.statusId;
            path += job.operation == Operation::Favourite ? (job.undo ? "/unfavourite" : "/favourite") :
                                                          (job.undo ? "/unreblog" : "/reblog");
            token = job.credentials.token;
            break;
        case Operation::Search:
            if (job.query.find_first_not_of(" \t") == std::string::npos || job.query.size() > MAX_SEARCH_QUERY) {
                result.error = "Enter what to search for, up to 256 characters";
                return result;
            }
            path = "/api/v2/search?" + field("q", job.query) + "&limit=10&resolve=true";
            token = job.credentials.token;
            break;
        case Operation::Profile:
            if (!validStatusId(job.accountId)) {
                result.error = "Invalid account";
                return result;
            }
            path = "/api/v1/accounts/" + job.accountId;
            token = job.credentials.token;
            break;
        case Operation::ProfileStatuses:
            if (!validStatusId(job.accountId)) {
                result.error = "Invalid account";
                return result;
            }
            path = "/api/v1/accounts/" + job.accountId + "/statuses?limit=" + std::to_string(TIMELINE_PAGE);
            if (job.pinnedOnly) {
                path += "&pinned=true";
            } else if (!job.cursor.empty()) {
                if (!validStatusId(job.cursor)) {
                    result.error = "Invalid timeline position";
                    return result;
                }
                path += "&" + field("max_id", job.cursor);
            }
            token = job.credentials.token;
            break;
        case Operation::Relationship:
            if (!validStatusId(job.accountId)) {
                result.error = "Invalid account";
                return result;
            }
            path = "/api/v1/accounts/relationships?" + field("id[]", job.accountId);
            token = job.credentials.token;
            break;
        case Operation::Follow:
        case Operation::Unfollow:
        case Operation::Mute:
        case Operation::Unmute:
        case Operation::Block:
        case Operation::Unblock:
            if (!validStatusId(job.accountId)) {
                result.error = "Invalid account";
                return result;
            }
            method = "POST";
            path = "/api/v1/accounts/" + job.accountId + "/" + accountAction(job.operation);
            token = job.credentials.token;
            break;
        case Operation::Vote:
            // The poll's id is in statusId
            if (!validStatusId(job.statusId)) {
                result.error = "Invalid poll";
                return result;
            }
            if (job.choices.empty()) {
                result.error = "Choose an option first";
                return result;
            }
            method = "POST";
            path = "/api/v1/polls/" + job.statusId + "/votes";
            for (size_t i = 0; i < job.choices.size(); i++) {
                body += (i == 0 ? "" : "&") + field("choices[]", std::to_string(job.choices[i]));
            }
            token = job.credentials.token;
            break;
        case Operation::Pin:
        case Operation::Unpin:
            if (!validStatusId(job.statusId)) {
                result.error = "Invalid post";
                return result;
            }
            method = "POST";
            path = "/api/v1/statuses/" + job.statusId + (job.operation == Operation::Pin ? "/pin" : "/unpin");
            token = job.credentials.token;
            break;
        case Operation::Revoke:
            method = "POST";
            path = "/oauth/revoke";
            body = field("client_id", job.credentials.clientId) + "&" +
                   field("client_secret", job.credentials.clientSecret) + "&" + field("token", job.credentials.token);
            break;
    }

    HttpResult response = http.request(origin, path, method, token, body, job.idempotencyKey);
    result.httpStatus = response.status;
    result.uncertain = response.uncertain;
    if (!response.error.empty()) {
        result.error = response.error;
        // Only a request without a token can be refused because the server wants a signed-in user
        if (job.operation == Operation::Public && token.empty() && (response.status == 401 || response.status == 422)) {
            result.error = "This server only shows its public timeline to signed-in users";
        }
        // A token from before a feature was added can't use it: the user signs in again to grant the scope
        if (response.status == 403 && needsNewScope(job.operation)) {
            result.error += ". Sign out and sign in again to allow this";
        }
        return result;
    }
    switch (job.operation) {
        case Operation::Register:
            if (!jsonObjectString(response.body, "client_id", result.credentials.clientId) ||
                !jsonObjectString(response.body, "client_secret", result.credentials.clientSecret)) {
                result.error = "Invalid app registration response";
            }
            break;
        case Operation::Exchange:
            if (!jsonObjectString(response.body, "access_token", result.credentials.token)) {
                result.error = "Invalid token response";
            }
            break;
        case Operation::Verify:
            if (!parseAccount(response.body, result.account)) result.error = "Invalid account response";
            break;
        case Operation::Public:
        case Operation::Home:
        case Operation::ProfileStatuses:
            parseTimeline(response.body, result.statuses, result.error, result.received, result.nextCursor);
            break;
        case Operation::Search:
            parseSearch(response.body, result.search, result.error);
            break;
        case Operation::Profile:
            if (!parseProfile(response.body, result.profile)) result.error = "Invalid account response";
            break;
        case Operation::Relationship:
            if (!parseRelationships(response.body, result.relationships) || result.relationships.empty()) {
                result.error = "Invalid relationship response";
            }
            break;
        case Operation::Follow:
        case Operation::Unfollow:
        case Operation::Mute:
        case Operation::Unmute:
        case Operation::Block:
        case Operation::Unblock:
            if (!parseRelationship(response.body, result.relationship)) result.error = "Invalid relationship response";
            break;
        case Operation::Vote:
            if (!parsePoll(response.body, result.poll)) result.error = "Invalid poll response";
            break;
        case Operation::Pin:
        case Operation::Unpin:
            if (!parseStatus(response.body, result.status)) result.error = "Invalid post response";
            break;
        case Operation::Post: {
            std::string id;
            if (!jsonObjectString(response.body, "id", id)) {
                result.error = "The server's answer to the post was invalid";
                result.uncertain = true;
            }
            break;
        }
        case Operation::Favourite:
        case Operation::Boost:
        case Operation::Revoke:
            break;
    }
    return result;
}

std::string replyVisibility(const std::string& accountDefault, const std::string& source) {
    const int sourceRank = visibilityRank(source);
    // A post of unknown visibility gets the most private reply that still reaches its mentions
    if (sourceRank < 0) return "direct";
    const int defaultRank = visibilityRank(accountDefault);
    return defaultRank > sourceRank ? accountDefault : source;
}

std::string replyPrefix(const Status& status, const std::string& ownAcct) {
    std::vector<std::string> accounts;
    auto add = [&](const std::string& acct) {
        if (acct.empty() || acct == ownAcct) return;
        if (std::find(accounts.begin(), accounts.end(), acct) == accounts.end()) accounts.push_back(acct);
    };
    add(status.account);
    for (const auto& mention : status.mentions) add(mention);
    std::string prefix;
    for (const auto& acct : accounts) prefix += "@" + acct + " ";
    return prefix;
}

bool canBoost(const Status& status) {
    return status.visibility == "public" || status.visibility == "unlisted";
}

}
