#pragma once
// The two pieces of text handling the in-game menu and the updater need, with no console calls so
// tools/menu_test checks them on the PC: the settings file edited in place, and GitHub's answer about a release.
#include <cstdint>
#include <map>
#include <string>

namespace settings_file {

// `text` (a toml of top-level keys) with each key's value replaced by its new literal ("true", "50", "\"fxaa\""):
// everything else stays as the player has it, comments and unknown keys too. A key not there goes at the end.
std::string WithValues(const std::string& text, const std::map<std::string, std::string>& values);

}  // namespace settings_file

namespace release {

struct Info {
    std::string version;  // the tag without its "v"
    std::string url, sha256;
    uint64_t bytes = 0;
};

// GitHub's releases/latest JSON; false when it is not one or has no `asset` with a size and a sha256 digest
bool Parse(const std::string& json, const char* asset, Info& out);
// true when a is later than b ("1.10.0" > "1.9.2"); false for anything that is not a version
bool Later(const std::string& a, const std::string& b);

}  // namespace release
