#include "../main/Source/Status.h"

#include <cassert>

int main() {
    const std::string single =
        R"({"id":"1234567890123456789","content":"<p>Hello &amp; welcome</p>","spoiler_text":"CW","visibility":"private","account":{"acct":"alice@example.com","display_name":"Alice"},"mentions":[{"acct":"bob"}],"media_attachments":[{}],"poll":null,"favourited":true,"reblogged":false,"sensitive":true})";
    std::vector<mastodon::Status> statuses;
    std::string error;
    assert(mastodon::parseTimeline("[" + single + "]", statuses, error));
    assert(statuses.size() == 1);
    assert(statuses[0].id == "1234567890123456789" && statuses[0].cursorId == statuses[0].id);
    assert(statuses[0].content == "Hello & welcome");
    assert(statuses[0].spoiler == "CW" && statuses[0].visibility == "private");
    assert(statuses[0].favourited && statuses[0].sensitive && statuses[0].hasMedia && !statuses[0].hasPoll);
    assert(statuses[0].mentions.size() == 1 && statuses[0].mentions[0] == "bob");

    // A boost shows the boosted post, and pages on with the boost's own id
    assert(mastodon::parseTimeline(
        R"([{"id":"wrapper","account":{"acct":"booster","display_name":"Booster"},"reblog":)" + single + "}]", statuses, error));
    assert(statuses[0].boostedBy == "Booster" && statuses[0].account == "alice@example.com");
    assert(statuses[0].id == "1234567890123456789" && statuses[0].cursorId == "wrapper");

    // Failures leave the previous list
    assert(!mastodon::parseTimeline("[{\"id\":\"incomplete\"}]", statuses, error));
    assert(statuses[0].boostedBy == "Booster" && !error.empty());
    assert(!mastodon::parseTimeline("[", statuses, error));
    assert(!mastodon::parseTimeline("[{\"id\":\"" + std::string(257, 'a') +
                                    "\",\"account\":{\"acct\":\"alice\"}}]", statuses, error));
    // A boost of a boost isn't valid
    assert(!mastodon::parseTimeline(
        R"([{"id":"1","account":{"acct":"a"},"reblog":{"id":"2","account":{"acct":"b"},"reblog":)" + single + "}}]",
        statuses, error));
    // Too many statuses
    std::string many = "[";
    for (int i = 0; i < 41; i++) many += std::string(i ? "," : "") + R"({"id":"1","account":{"acct":"a"}})";
    assert(!mastodon::parseTimeline(many + "]", statuses, error));

    // Server-side filters: "hide" leaves the post out, "warn" hides it behind its title, "blur" is for media
    const std::string filtered = R"([
        {"id":"1","account":{"acct":"a"},"content":"x","filtered":[{"filter":{"id":"f","title":"Spoilers","filter_action":"warn"},"keyword_matches":["x"]}]},
        {"id":"2","account":{"acct":"a"},"content":"y","filtered":[{"filter":{"title":"Hidden","filter_action":"hide"}}]},
        {"id":"3","account":{"acct":"a"},"content":"z","filtered":[{"filter":{"title":"Blurred","filter_action":"blur"}}]},
        {"id":"4","account":{"acct":"a"},"content":"w","filtered":[{"filter":{"title":"New","filter_action":"future"}}]},
        {"id":"5","account":{"acct":"b"},"filtered":[{"filter":{"title":"Boost","filter_action":"warn"}}],
         "reblog":{"id":"6","account":{"acct":"c"},"content":"v"}}
    ])";
    assert(mastodon::parseTimeline(filtered, statuses, error));
    assert(statuses.size() == 4);
    assert(statuses[0].id == "1" && statuses[0].filtered && statuses[0].filterTitle == "Spoilers");
    assert(statuses[1].id == "3" && !statuses[1].filtered);
    assert(statuses[2].id == "4" && statuses[2].filtered && statuses[2].filterTitle == "New");
    assert(statuses[3].id == "6" && statuses[3].filtered && statuses[3].filterTitle == "Boost");

    // A post that is too long is kept, but marked as truncated
    assert(mastodon::parseTimeline(R"([{"id":"1","account":{"acct":"a"},"content":")" + std::string(5000, 'x') + "\"}]",
                                   statuses, error));
    assert(statuses[0].truncated && statuses[0].content.size() == 4096);
    assert(mastodon::parseTimeline(R"([{"id":"1","account":{"acct":"a"},"poll":{"id":"p"}}])", statuses, error));
    assert(statuses[0].hasPoll);

    // Accounts
    mastodon::Account account;
    assert(mastodon::parseAccount(R"({"acct":"me","source":{"privacy":"private"}})", account));
    assert(account.acct == "me" && account.privacy == "private");
    assert(mastodon::parseAccount(R"({"acct":"other","source":{"privacy":null}})", account));
    assert(account.acct == "other" && account.privacy.empty());
    assert(!mastodon::parseAccount(R"({"source":{}})", account));
    assert(!mastodon::parseAccount("[]", account) && account.acct == "other");

    // Single strings of an object
    std::string value;
    assert(mastodon::jsonObjectString(R"({"a":1,"error":"Bad"})", "error", value) && value == "Bad");
    assert(!mastodon::jsonObjectString(R"({"error":"a","error":"b"})", "error", value));
    assert(!mastodon::jsonObjectString(R"({"error":""})", "error", value));
    assert(!mastodon::jsonObjectString(R"({"error":"a"} x)", "error", value));
}
