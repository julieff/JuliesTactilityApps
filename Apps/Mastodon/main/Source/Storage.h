#pragma once

#include <string>

namespace mastodon {

struct Credentials {
    std::string origin;
    std::string clientId;
    std::string clientSecret;
    std::string token;
};

enum class LoadResult { Missing, Loaded, Error };
LoadResult loadCredentials(Credentials& credentials);
bool saveCredentials(const Credentials& credentials);
bool removeCredentials();

}
