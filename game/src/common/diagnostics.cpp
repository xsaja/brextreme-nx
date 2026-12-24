// What the log needs to place a report: the stage, the fighters and the movies as the game opens their files, and a
// mark the player sets with L3 + R3 (both stick clicks) when something shows too fast to photograph. On the Switch
// those buttons open the menu, which writes the mark itself (switch/menu.cpp).
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>

#include "app/app.h"
#include "core/input.h"
#include "core/log.h"

namespace brextreme {

void ScriptPad(int port, input::Pad& pad);  // pad_script.cpp

namespace {

using Clock = std::chrono::steady_clock;

std::mutex g_mutex;
std::string g_stage;
Clock::time_point g_stage_at;
std::unordered_map<std::string, Clock::time_point> g_fighters;

const char* StageName(const std::string& n) {
    if (n == "001") return " (temple)";
    if (n == "002") return " (dojo)";
    if (n == "004") return " (jet)";
    if (n == "005") return " (yqm city)";
    if (n == "006") return " (train)";
    if (n == "007") return " (cathedral)";
    return "";
}

const char* FighterName(const std::string& c) {
    static const std::pair<const char*, const char*> kNames[] = {
        {"ali", "Alice"}, {"bak", "Bakuryu"}, {"bus", "Busuzima"}, {"gad", "Gado"},   {"gan", "Ganesha"},
        {"jen", "Jenny"}, {"koh", "Kohryu"},  {"lon", "Long"},     {"she", "Shina"},  {"stu", "Stun"},
        {"uli", "Uriko"}, {"ura", "Uranus"},  {"xio", "Xion"},     {"yug", "Yugo"},
    };
    for (auto& [code, name] : kNames)
        if (c == code) return name;
    return "";
}

}  // namespace

// GameInfo::opened: every file the game opens, its Xbox path
void Opened(const char* path) {
    std::string p(path);
    for (char& ch : p) ch = ch == '/' ? '\\' : char(std::tolower(static_cast<unsigned char>(ch)));
    const auto now = Clock::now();
    std::lock_guard lock(g_mutex);
    if (size_t i = p.find("\\fpack\\stg\\"); i != std::string::npos && p.size() >= i + 14) {
        std::string n = p.substr(i + 11, 3);  // 0040000.fpk: stage 004
        // each round opens it again: a new line only for another stage or a new fight
        if (n != g_stage || now - g_stage_at > std::chrono::seconds(30)) LOGR("stage: %s%s", n.c_str(), StageName(n));
        g_stage = n;
        g_stage_at = now;
    } else if (size_t i = p.find("\\fpack\\chr\\"); i != std::string::npos && p.size() >= i + 14) {
        std::string c = p.substr(i + 11, 3);  // ali0000.fpk: Alice
        if (c == "chr" || c == "cmn") return;  // shared by all
        auto& last = g_fighters[c];
        // a fighter's four packs come together: one line each load
        if (now - last > std::chrono::seconds(30)) {
            const char* name = FighterName(c);
            LOGR("fighter: %s%s%s%s", c.c_str(), *name ? " (" : "", name, *name ? ")" : "");
        }
        last = now;
    } else if (size_t i = p.find("\\movie\\"); i != std::string::npos) {
        LOGR("movie: %s", p.c_str() + i + 7);
    }
}

// GameInfo::pad: the scripted presses, then L3 + R3 pressed together on any pad writes a numbered mark
void Pad(int port, input::Pad& pad) {
    ScriptPad(port, pad);
#ifndef __SWITCH__
    static std::atomic<uint32_t> held{0}, marks{0};
    const bool both = (pad.buttons & 0xC0) == 0xC0;  // left thumb 0x40, right thumb 0x80
    const uint32_t bit = 1u << (port & 31);
    if (both && !(held.fetch_or(bit) & bit)) LOGR("MARK %u (player %d)", marks.fetch_add(1) + 1, port + 1);
    if (!both) held.fetch_and(~bit);
#endif
}

}  // namespace brextreme
