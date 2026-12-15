// Host test of the requests and of how failures are reported, with a mock of the HTTP client
#include "../main/Source/Api.h"

#include <cassert>
#include <deque>

namespace {

#define SCOPE_ENCODED \
    "read%3Aaccounts%20read%3Astatuses%20read%3Asearch%20read%3Afollows%20write%3Astatuses%20write%3Afavourites" \
    "%20write%3Afollows%20write%3Amutes%20write%3Ablocks%20write%3Aaccounts"

struct Recorded {
    std::string origin, path, method, token, body, idempotencyKey;
};

std::deque<mastodon::HttpResult> responses;
std::vector<Recorded> requests;

mastodon::HttpResult ok(const std::string& body) {
    mastodon::HttpResult result;
    result.status = 200;
    result.body = body;
    return result;
}

mastodon::HttpResult failed(int status, const std::string& error, bool uncertain) {
    mastodon::HttpResult result;
    result.status = status;
    result.error = error;
    result.uncertain = uncertain;
    return result;
}

mastodon::Credentials signedIn() {
    return {"https://social.example", "client", "secret", "token"};
}

}

namespace mastodon {

Http::Http() : client(nullptr) {}
Http::~Http() = default;
void Http::cancel() {}

HttpResult Http::request(const std::string& origin, const std::string& path, const char* method,
                         const std::string& token, const std::string& body, const std::string& idempotencyKey) {
    requests.push_back({origin, path, method, token, body, idempotencyKey});
    assert(!responses.empty());
    HttpResult result = responses.front();
    responses.pop_front();
    return result;
}

}

using namespace mastodon;

int main() {
    Http http;

    // Registration: no token, form-encoded scopes
    Job job;
    job.operation = Operation::Register;
    job.credentials.origin = "https://social.example";
    responses.push_back(ok(R"({"id":"1","client_id":"cid","client_secret":"csecret","name":"x"})"));
    ApiResult result = execute(http, job);
    assert(result.error.empty());
    assert(result.credentials.clientId == "cid" && result.credentials.clientSecret == "csecret");
    assert(requests.back().path == "/api/v1/apps" && requests.back().method == "POST" && requests.back().token.empty());
    assert(requests.back().body == "client_name=Tactility%20Mastodon&redirect_uris=urn%3Aietf%3Awg%3Aoauth%3A2.0%3Aoob"
                                   "&scopes=" SCOPE_ENCODED);

    // A registration without a secret is refused
    responses.push_back(ok(R"({"client_id":"cid"})"));
    assert(!execute(http, job).error.empty());

    // The authorization URL carries the PKCE challenge
    std::string url = authorizationUrl(result.credentials, "CHALLENGE", "", "");
    assert(url == "https://social.example/oauth/authorize?response_type=code&client_id=cid&redirect_uri="
                  "urn%3Aietf%3Awg%3Aoauth%3A2.0%3Aoob&scope=" SCOPE_ENCODED
                  "&code_challenge=CHALLENGE&code_challenge_method=S256");
    // With the local callback, and the state that ties the redirect to this sign-in
    url = authorizationUrl(result.credentials, "CHALLENGE", "http://192.168.1.23:4321/callback", "abc123");
    assert(url == "https://social.example/oauth/authorize?response_type=code&client_id=cid&redirect_uri="
                  "http%3A%2F%2F192.168.1.23%3A4321%2Fcallback&scope=" SCOPE_ENCODED
                  "&code_challenge=CHALLENGE&code_challenge_method=S256"
                  "&state=abc123");

    // Registration with the local callback keeps the typed code possible too
    job.redirectUri = "http://192.168.1.23:4321/callback";
    responses.push_back(ok(R"({"client_id":"cid","client_secret":"csecret"})"));
    assert(execute(http, job).error.empty());
    assert(requests.back().body.find("&redirect_uris=http%3A%2F%2F192.168.1.23%3A4321%2Fcallback%0A"
                                     "urn%3Aietf%3Awg%3Aoauth%3A2.0%3Aoob&") != std::string::npos);
    // A server that refuses it says so with its status
    responses.push_back(failed(422, "The server rejected the request (HTTP 422)", false));
    assert(execute(http, job).httpStatus == 422);

    // Token exchange sends the verifier, and the code is form-encoded
    job = {};
    job.operation = Operation::Exchange;
    job.credentials = {"https://social.example", "cid", "csecret", ""};
    job.code = "a+b&c";
    job.verifier = "verifier";
    responses.push_back(ok(R"({"access_token":"tok","token_type":"Bearer"})"));
    result = execute(http, job);
    assert(result.error.empty() && result.credentials.token == "tok");
    assert(requests.back().body.find("&redirect_uri=urn%3Aietf%3Awg%3Aoauth%3A2.0%3Aoob&code=a%2Bb%26c"
                                     "&code_verifier=verifier") != std::string::npos);
    // After the local callback, the exchange names the same redirect URI
    job.redirectUri = "http://192.168.1.23:4321/callback";
    responses.push_back(ok(R"({"access_token":"tok"})"));
    assert(execute(http, job).error.empty());
    assert(requests.back().body.find("&redirect_uri=http%3A%2F%2F192.168.1.23%3A4321%2Fcallback&code=")
           != std::string::npos);
    job.redirectUri.clear();
    job.code.clear();
    const size_t before = requests.size();
    assert(!execute(http, job).error.empty() && requests.size() == before);

    // Requests that need an account aren't sent without one
    for (const Operation operation : {Operation::Verify, Operation::Home, Operation::Post, Operation::Favourite,
                                      Operation::Boost, Operation::Revoke}) {
        job = {};
        job.operation = operation;
        job.credentials.origin = "https://social.example";
        job.text = "x";
        job.statusId = "1";
        assert(execute(http, job).error == "Sign in first");
    }
    assert(requests.size() == before);

    // Only an exact HTTPS origin is used
    job = {};
    job.operation = Operation::Public;
    job.credentials.origin = "https://social.example/";
    assert(execute(http, job).error == "Invalid HTTPS server origin");
    job.credentials.origin = "http://social.example";
    assert(execute(http, job).error == "Invalid HTTPS server origin");
    assert(requests.size() == before);

    // Verify reads the account and its default visibility
    job = {};
    job.operation = Operation::Verify;
    job.credentials = signedIn();
    responses.push_back(ok(R"({"id":"9","acct":"me","source":{"privacy":"unlisted","note":""}})"));
    result = execute(http, job);
    assert(result.error.empty() && result.account.acct == "me" && result.account.privacy == "unlisted");
    assert(requests.back().token == "token" && requests.back().method == std::string("GET"));

    // Pagination uses max_id, and a cursor that isn't an id isn't sent
    job = {};
    job.operation = Operation::Home;
    job.credentials = signedIn();
    job.cursor = "109876543210";
    responses.push_back(ok("[]"));
    result = execute(http, job);
    assert(result.error.empty() && result.statuses.empty());
    assert(requests.back().path == "/api/v1/timelines/home?limit=20&max_id=109876543210");
    job.cursor = "1&limit=999";
    assert(!execute(http, job).error.empty());

    // A 401 on the public timeline asks for a sign-in only when no token was sent
    job = {};
    job.operation = Operation::Public;
    job.credentials = {"https://social.example", "", "", ""};
    responses.push_back(failed(401, "HTTP 401", false));
    assert(execute(http, job).error == "This server only shows its public timeline to signed-in users");
    job.credentials.token = "token";
    responses.push_back(failed(401, "HTTP 401", false));
    assert(execute(http, job).error == "HTTP 401");

    // The public timeline works without an account, and explains when the server requires one
    job = {};
    job.operation = Operation::Public;
    job.credentials.origin = "https://social.example";
    responses.push_back(failed(401, "Not authorized: sign in again (HTTP 401)", false));
    result = execute(http, job);
    assert(result.error == "This server only shows its public timeline to signed-in users");
    assert(requests.back().token.empty() && requests.back().path == "/api/v1/timelines/public?limit=20");

    // A timeline that isn't a list is an error
    responses.push_back(ok(R"({"error":"x"})"));
    assert(!execute(http, job).error.empty());

    // Posting: the idempotency key and the reply's visibility are sent
    job = {};
    job.operation = Operation::Post;
    job.credentials = signedIn();
    job.text = "@alice hi & bye";
    job.spoiler = "cw";
    job.statusId = "123";
    job.visibility = "private";
    job.idempotencyKey = "key";
    responses.push_back(ok(R"({"id":"456","content":"x"})"));
    result = execute(http, job);
    assert(result.error.empty() && !result.uncertain);
    assert(requests.back().body ==
           "status=%40alice%20hi%20%26%20bye&spoiler_text=cw&in_reply_to_id=123&visibility=private");
    assert(requests.back().idempotencyKey == "key");

    // A new post uses the account's default visibility
    job.statusId.clear();
    job.visibility.clear();
    job.spoiler.clear();
    responses.push_back(ok(R"({"id":"457"})"));
    execute(http, job);
    assert(requests.back().body == "status=%40alice%20hi%20%26%20bye");

    // A post whose answer is lost or invalid may have been published
    responses.push_back(failed(0, "Server timed out", true));
    result = execute(http, job);
    assert(!result.error.empty() && result.uncertain);
    responses.push_back(ok("<html>"));
    result = execute(http, job);
    assert(!result.error.empty() && result.uncertain);
    // A refused post was not published
    responses.push_back(failed(422, "The server rejected the request (HTTP 422)", false));
    result = execute(http, job);
    assert(!result.error.empty() && !result.uncertain && result.httpStatus == 422);
    job.visibility = "everyone";
    assert(execute(http, job).error == "Invalid visibility");
    job.visibility.clear();
    job.text.clear();
    assert(!execute(http, job).error.empty());

    // Interactions
    job = {};
    job.operation = Operation::Favourite;
    job.credentials = signedIn();
    job.statusId = "77";
    responses.push_back(ok("{}"));
    assert(execute(http, job).error.empty() && requests.back().path == "/api/v1/statuses/77/favourite");
    job.undo = true;
    responses.push_back(ok("{}"));
    execute(http, job);
    assert(requests.back().path == "/api/v1/statuses/77/unfavourite");
    job.operation = Operation::Boost;
    responses.push_back(ok("{}"));
    execute(http, job);
    assert(requests.back().path == "/api/v1/statuses/77/unreblog");
    job.statusId = "../../apps";
    assert(execute(http, job).error == "Invalid post");

    // Revocation sends the token in the body, not as a header
    job = {};
    job.operation = Operation::Revoke;
    job.credentials = signedIn();
    responses.push_back(failed(503, "Server error (HTTP 503)", true));
    result = execute(http, job);
    assert(result.error == "Server error (HTTP 503)");
    assert(requests.back().path == "/oauth/revoke" && requests.back().token.empty());
    assert(requests.back().body == "client_id=client&client_secret=secret&token=token");

    // Replies never widen the audience of the post they reply to
    assert(replyVisibility("public", "public") == "public");
    assert(replyVisibility("public", "private") == "private");
    assert(replyVisibility("private", "public") == "private");
    assert(replyVisibility("unlisted", "direct") == "direct");
    assert(replyVisibility("", "unlisted") == "unlisted");
    assert(replyVisibility("public", "unknown") == "direct");

    Status status;
    status.account = "alice@remote.example";
    status.mentions = {"me", "bob", "alice@remote.example", "carol@x.example"};
    assert(replyPrefix(status, "me") == "@alice@remote.example @bob @carol@x.example ");
    status.account = "me";
    status.mentions = {};
    assert(replyPrefix(status, "me").empty());

    status.visibility = "public";
    assert(canBoost(status));
    status.visibility = "private";
    assert(!canBoost(status));

    // Search: the query is form-encoded, and an empty one isn't sent
    job = {};
    job.operation = Operation::Search;
    job.credentials = signedIn();
    job.query = "a&b c";
    responses.push_back(ok(R"({"accounts":[],"statuses":[]})"));
    result = execute(http, job);
    assert(result.error.empty() && requests.back().method == "GET" && requests.back().token == "token");
    assert(requests.back().path == "/api/v2/search?q=a%26b%20c&limit=10&resolve=true");
    job.query = "  ";
    const size_t beforeSearch = requests.size();
    assert(!execute(http, job).error.empty() && requests.size() == beforeSearch);

    // A token from before the search scope was added: the message says how to get the scope
    job.query = "x";
    responses.push_back(failed(403, "Not allowed by the server (HTTP 403)", false));
    assert(execute(http, job).error == "Not allowed by the server (HTTP 403). Sign out and sign in again to allow this");
    // Profile statuses: pinned posts, or a page of older posts
    job = {};
    job.operation = Operation::ProfileStatuses;
    job.credentials.origin = "https://social.example";
    job.accountId = "109";
    job.pinnedOnly = true;
    responses.push_back(ok("[]"));
    result = execute(http, job);
    assert(result.error.empty() && result.statuses.empty());
    assert(requests.back().path == "/api/v1/accounts/109/statuses?limit=20&pinned=true" && requests.back().token.empty());
    job.pinnedOnly = false;
    job.cursor = "500";
    responses.push_back(ok("[]"));
    assert(execute(http, job).error.empty());
    assert(requests.back().path == "/api/v1/accounts/109/statuses?limit=20&max_id=500");
    // Profile: no token needed, and a malformed id isn't sent
    job = {};
    job.operation = Operation::Profile;
    job.credentials.origin = "https://social.example";
    job.accountId = "109";
    responses.push_back(ok(R"({"id":"109","acct":"carol","display_name":"Carol","note":"","followers_count":1})"));
    result = execute(http, job);
    assert(result.error.empty() && result.profile.acct == "carol" && result.accountId == "109");
    assert(requests.back().path == "/api/v1/accounts/109" && requests.back().token.empty());
    job.accountId = "../1";
    const size_t beforeProfile = requests.size();
    assert(!execute(http, job).error.empty() && requests.size() == beforeProfile);

    // Relationships: a lookup is an array, a change answers with the new relationship
    job = {};
    job.operation = Operation::Relationship;
    job.credentials = signedIn();
    job.accountId = "109";
    responses.push_back(ok(R"([{"id":"109","following":true,"muting":false,"blocking":false,"followed_by":false}])"));
    result = execute(http, job);
    assert(result.error.empty() && result.relationships.size() == 1 && result.relationships[0].following);
    assert(requests.back().method == "GET" && requests.back().path == "/api/v1/accounts/relationships?id[]=109");
    responses.push_back(ok("[]"));
    assert(!execute(http, job).error.empty());

    job = {};
    job.operation = Operation::Block;
    job.credentials = signedIn();
    job.accountId = "109";
    responses.push_back(ok(R"({"id":"109","blocking":true,"following":false})"));
    result = execute(http, job);
    assert(result.error.empty() && result.relationship.blocking && !result.relationship.following);
    assert(requests.back().method == "POST" && requests.back().path == "/api/v1/accounts/109/block");
    assert(requests.back().token == "token");
    job.operation = Operation::Unfollow;
    responses.push_back(ok(R"({"id":"109","following":false})"));
    assert(execute(http, job).error.empty() && requests.back().path == "/api/v1/accounts/109/unfollow");
    job.credentials = {"https://social.example", "client", "secret", ""};
    assert(execute(http, job).error == "Sign in first");

    // Votes: the chosen options are sent, and an empty choice isn't
    job = {};
    job.operation = Operation::Vote;
    job.credentials = signedIn();
    job.statusId = "p1";
    job.choices = {0, 2};
    responses.push_back(ok(R"({"id":"p1","voted":true,"votes_count":2,"options":[],"own_votes":[0,2]})"));
    result = execute(http, job);
    assert(result.error.empty() && result.poll.voted && result.poll.ownVotes.size() == 2);
    assert(requests.back().method == "POST" && requests.back().path == "/api/v1/polls/p1/votes");
    assert(requests.back().body == "choices[]=0&choices[]=2");
    job.choices.clear();
    const size_t beforeVote = requests.size();
    assert(!execute(http, job).error.empty() && requests.size() == beforeVote);

    // Pinning a post answers with the post
    job = {};
    job.operation = Operation::Pin;
    job.credentials = signedIn();
    job.statusId = "5";
    responses.push_back(ok(R"({"id":"5","pinned":true,"account":{"id":"109","acct":"me"},"content":"x"})"));
    result = execute(http, job);
    assert(result.error.empty() && result.status.pinned);
    assert(requests.back().method == "POST" && requests.back().path == "/api/v1/statuses/5/pin");
    responses.push_back(failed(403, "Not allowed by the server (HTTP 403)", false));
    assert(execute(http, job).error.find("Sign out and sign in again") != std::string::npos);
    assert(responses.empty());
}
