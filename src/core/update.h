// Looks for a newer release on GitHub and installs it.
#pragma once
#include "net.h"
#include "swap.h"

namespace dnx {

struct UpdateConfig {
    std::string repo;                       // "owner/name", empty switches updates off
    std::string root;                       // the SD card
    std::string api_host = "api.github.com", web_host = "github.com";
    u16 port = 443;
    // GitHub sends downloads on to one of these. Any other address is refused.
    std::vector<std::string> file_hosts = {"release-assets.githubusercontent.com", "objects.githubusercontent.com"};
};

struct Release {
    std::string version;                    // "1.0.2"
    std::string tag, asset, sha;            // sha256 as lower case hex
    u64 size = 0;
};

// Reads "1.2.3" or "v1.2.3". False for anything else.
bool parse_version(const std::string& s, int v[3]);
int compare_versions(const std::string& a, const std::string& b);

enum class CheckResult { Newer, Current, Failed };
CheckResult check_release(const UpdateConfig& c, const std::string& mine, Release& r, std::string& why, const std::atomic<bool>* cancel);
// Downloads, checks and installs. On failure the installed files are the old ones.
bool install_release(const UpdateConfig& c, const Release& r, std::string& why, const std::function<void(int percent)>& progress,
                     const std::atomic<bool>* cancel);
// Takes the program files out of a checked package. Used by install_release and the tests.
bool unpack_release(const UpdateConfig& c, const std::string& zip, const std::string& version, SwapSet& set, std::string& why);

} // namespace dnx
