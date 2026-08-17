#include "plutonium/session_tracker.hpp"
#include "library/config.hpp"
#include "library/per_game.hpp"
#include "platform/log.hpp"

#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <iostream>
#include <map>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// ---------------------------------------------------------------------------
// Link-time fakes for every foyer symbol session_tracker.cpp references.
// ---------------------------------------------------------------------------

namespace foyer::library {

Config g_fakeConfig;
std::map<std::string, std::uint64_t> g_playtimeStore;
std::map<std::string, std::string> g_shaderStore;
std::map<std::string, int> g_runaheadStore;

std::vector<std::pair<std::string, std::uint64_t>> g_addCalls;
std::vector<std::string> g_markCalls;
std::vector<std::pair<std::string, std::string>> g_setShaderCalls;
std::vector<std::pair<std::string, int>> g_setRunaheadCalls;

const Config& config() {
    return g_fakeConfig;
}

std::string per_game_shader(std::string_view rom_path) {
    auto it = g_shaderStore.find(std::string(rom_path));
    return it != g_shaderStore.end() ? it->second : "";
}

int per_game_runahead(std::string_view rom_path) {
    auto it = g_runaheadStore.find(std::string(rom_path));
    return it != g_runaheadStore.end() ? it->second : -1;
}

void add_per_game_playtime(std::string_view rom_path, std::uint64_t seconds) {
    g_addCalls.emplace_back(std::string(rom_path), seconds);
    g_playtimeStore[std::string(rom_path)] += seconds;
}

void mark_per_game_played(std::string_view rom_path) {
    g_markCalls.emplace_back(std::string(rom_path));
}

void set_per_game_shader(std::string_view rom_path, std::string_view shader_name) {
    g_setShaderCalls.emplace_back(std::string(rom_path), std::string(shader_name));
    g_shaderStore[std::string(rom_path)] = std::string(shader_name);
}

void set_per_game_runahead(std::string_view rom_path, int frames) {
    g_setRunaheadCalls.emplace_back(std::string(rom_path), frames);
    g_runaheadStore[std::string(rom_path)] = frames;
}

} // namespace foyer::library

namespace foyer::log {
void write(const char* fmt, ...) {
    (void)fmt;
}
} // namespace foyer::log

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

using foyer::player::plut::SessionTracker;
using Clock = std::chrono::steady_clock;

static void tick_loop(int iterations, int sleep_ms = 16) {
    for (int i = 0; i < iterations; ++i) {
        SessionTracker::instance().tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(sleep_ms));
    }
}

static bool approx_abs(double a, double b, double tol) {
    return std::fabs(a - b) <= tol;
}

// ---------------------------------------------------------------------------
// Scenarios — each runs in its own process (singleton m_finalised)
// ---------------------------------------------------------------------------

static bool scenario_accumulate() {
    const std::string rom = "rom";
    auto t0 = Clock::now();
    SessionTracker::instance().start(rom);
    tick_loop(125, 16); // ~2.0s wall; recorded == floor(wall), ±0.25 below
    auto t1 = Clock::now();
    SessionTracker::instance().finalize();

    double wall = std::chrono::duration<double>(t1 - t0).count();

    if (foyer::library::g_addCalls.size() != 1) {
        std::cerr << "accumulate: expected 1 add_per_game_playtime call, got "
                  << foyer::library::g_addCalls.size() << "\n";
        return false;
    }
    double recorded = static_cast<double>(foyer::library::g_addCalls[0].second);
    // finalize() floors accumulated micros to whole seconds, so the
    // honest expectation is floor(wall), not wall itself — comparing
    // against raw wall leaves a spurious-fail window whenever host
    // load drifts the loop past the next integer-second boundary.
    if (!approx_abs(recorded, std::floor(wall), 0.25)) {
        std::cerr << "accumulate: recorded " << recorded << " vs floor(wall) "
                  << std::floor(wall) << " (wall " << wall << ")\n";
        return false;
    }
    if (foyer::library::g_markCalls.size() != 1) {
        std::cerr << "accumulate: expected 1 mark_per_game_played, got "
                  << foyer::library::g_markCalls.size() << "\n";
        return false;
    }
    if (!foyer::library::g_setShaderCalls.empty()) {
        std::cerr << "accumulate: unexpected set_per_game_shader call\n";
        return false;
    }
    if (!foyer::library::g_setRunaheadCalls.empty()) {
        std::cerr << "accumulate: unexpected set_per_game_runahead call\n";
        return false;
    }
    std::cout << "accumulate: PASS wall=" << wall << " recorded=" << recorded << "\n";
    return true;
}

static bool scenario_pause() {
    const std::string rom = "rom";
    auto total_t0 = Clock::now();
    SessionTracker::instance().start(rom);
    tick_loop(65, 16); // ~1.04s
    SessionTracker::instance().set_paused(true);
    tick_loop(37, 16); // ~0.6s while paused — should be excluded
    SessionTracker::instance().set_paused(false);
    tick_loop(65, 16); // ~1.04s -> ~2.08s counted -> 2s truncated

    auto total_t1 = Clock::now();
    SessionTracker::instance().finalize();
    auto total_wall = std::chrono::duration<double>(total_t1 - total_t0).count();

    if (foyer::library::g_addCalls.empty()) {
        std::cerr << "pause: no add_per_game_playtime recorded\n";
        return false;
    }
    double recorded = static_cast<double>(foyer::library::g_addCalls[0].second);
    // Expected ~2.0s (1+1), paused window excluded
    if (!approx_abs(recorded, 2.0, 0.35)) {
        std::cerr << "pause: recorded " << recorded << " not approx 2.0 (±0.35)\n";
        return false;
    }
    if (!(recorded < total_wall - 0.3)) {
        std::cerr << "pause: recorded " << recorded << " not < total_wall-0.3 ("
                  << total_wall << ")\n";
        return false;
    }
    std::cout << "pause: PASS recorded=" << recorded << " total_wall=" << total_wall << "\n";
    return true;
}

static bool scenario_clamp() {
    const std::string rom = "rom";
    SessionTracker::instance().start(rom);
    tick_loop(60, 16); // ~1s
    // 1.5s gap with no ticks — should be discarded by kSuspendClamp (1s)
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    tick_loop(60, 16); // ~1s
    SessionTracker::instance().finalize();

    if (foyer::library::g_addCalls.empty()) {
        std::cerr << "clamp: no add_per_game_playtime recorded\n";
        return false;
    }
    double recorded = static_cast<double>(foyer::library::g_addCalls[0].second);
    if (recorded > 2.3) {
        std::cerr << "clamp: recorded " << recorded << " > 2.3 (suspend not clamped)\n";
        return false;
    }
    std::cout << "clamp: PASS recorded=" << recorded << "\n";
    return true;
}

static bool scenario_promote() {
    const std::string rom = "rom";
    // Pre-seed store: playtime 100s, shader empty
    foyer::library::g_playtimeStore[rom] = 100;
    foyer::library::g_shaderStore[rom] = "";
    foyer::library::g_fakeConfig.shader_name = "crt-mattias";
    foyer::library::g_fakeConfig.runahead_frames = 0;

    SessionTracker::instance().start(rom);
    tick_loop(18, 16); // ~0.3s
    // Simulate pause-menu picker changing general shader
    foyer::library::g_fakeConfig.shader_name = "crt-easymode";
    tick_loop(5, 16);
    SessionTracker::instance().finalize();

    if (foyer::library::g_setShaderCalls.size() != 1) {
        std::cerr << "promote: expected 1 set_per_game_shader, got "
                  << foyer::library::g_setShaderCalls.size() << "\n";
        return false;
    }
    if (foyer::library::g_setShaderCalls[0].second != "crt-easymode") {
        std::cerr << "promote: shader value mismatch: "
                  << foyer::library::g_setShaderCalls[0].second << "\n";
        return false;
    }
    if (foyer::library::g_addCalls.empty()) {
        std::cerr << "promote: no playtime recorded\n";
        return false;
    }
    auto it = foyer::library::g_playtimeStore.find(rom);
    std::uint64_t total = it != foyer::library::g_playtimeStore.end() ? it->second : 0;
    if (total < 100 || total > 101) {
        std::cerr << "promote: total playtime " << total << " not in [100,101]\n";
        return false;
    }
    if (!foyer::library::g_setRunaheadCalls.empty()) {
        std::cerr << "promote: unexpected runahead promotion\n";
        return false;
    }
    std::cout << "promote: PASS shader=" << foyer::library::g_setShaderCalls[0].second
              << " total=" << total << "\n";
    return true;
}

static bool scenario_no_promote() {
    const std::string rom = "rom";
    foyer::library::g_fakeConfig.shader_name = "crt-mattias";
    SessionTracker::instance().start(rom);
    tick_loop(20, 16);
    SessionTracker::instance().finalize();

    if (!foyer::library::g_setShaderCalls.empty()) {
        std::cerr << "no-promote: unexpected shader promotion\n";
        return false;
    }
    if (foyer::library::g_addCalls.size() != 1) {
        std::cerr << "no-promote: expected 1 add_per_game_playtime\n";
        return false;
    }
    if (foyer::library::g_markCalls.size() != 1) {
        std::cerr << "no-promote: expected 1 mark_per_game_played\n";
        return false;
    }
    std::cout << "no-promote: PASS\n";
    return true;
}

static bool scenario_promote_suppressed() {
    const std::string rom = "rom";
    foyer::library::g_shaderStore[rom] = "crt-easymode"; // baseline per-game
    foyer::library::g_fakeConfig.shader_name = "crt-mattias"; // general at start differs
    SessionTracker::instance().start(rom);
    tick_loop(18, 16);
    foyer::library::g_fakeConfig.shader_name = "crt-easymode"; // end equals per-game baseline
    tick_loop(5, 16);
    SessionTracker::instance().finalize();

    if (!foyer::library::g_setShaderCalls.empty()) {
        std::cerr << "promote-suppressed: unexpected shader promotion (should be suppressed when end == start_per_game)\n";
        return false;
    }
    std::cout << "promote-suppressed: PASS\n";
    return true;
}

static bool scenario_runahead_wired() {
    const std::string rom = "rom";
    foyer::library::g_fakeConfig.runahead_frames = 0;
    foyer::library::g_runaheadStore[rom] = -1; // no per-game override
    SessionTracker::instance().start(rom);
    tick_loop(18, 16);
    foyer::library::g_fakeConfig.runahead_frames = 2;
    tick_loop(5, 16);
    SessionTracker::instance().finalize();

    if (foyer::library::g_setRunaheadCalls.size() != 1) {
        std::cerr << "runahead-wired: expected 1 set_per_game_runahead, got "
                  << foyer::library::g_setRunaheadCalls.size() << "\n";
        return false;
    }
    if (foyer::library::g_setRunaheadCalls[0].second != 2) {
        std::cerr << "runahead-wired: value mismatch " << foyer::library::g_setRunaheadCalls[0].second << "\n";
        return false;
    }
    std::cout << "runahead-wired: PASS\n";
    return true;
}

static bool scenario_idempotent() {
    const std::string rom = "rom";
    SessionTracker::instance().start(rom);
    tick_loop(20, 16);
    SessionTracker::instance().finalize();
    std::size_t first_add = foyer::library::g_addCalls.size();
    std::uint64_t first_total = foyer::library::g_playtimeStore[rom];
    SessionTracker::instance().finalize(); // second call must be no-op
    std::size_t second_add = foyer::library::g_addCalls.size();
    std::uint64_t second_total = foyer::library::g_playtimeStore[rom];

    if (first_add != 1) {
        std::cerr << "idempotent: first finalize should produce 1 add call, got " << first_add << "\n";
        return false;
    }
    if (second_add != 1) {
        std::cerr << "idempotent: second finalize produced extra call (size " << second_add << ")\n";
        return false;
    }
    if (first_total != second_total) {
        std::cerr << "idempotent: total changed on second finalize " << first_total << " -> " << second_total << "\n";
        return false;
    }
    std::cout << "idempotent: PASS\n";
    return true;
}

// ---------------------------------------------------------------------------
// Dispatch
// ---------------------------------------------------------------------------

int main(int argc, char* argv[]) {
    if (argc < 2) {
        std::cerr << "usage: " << argv[0] << " <scenario>\n"
                  << "  scenarios: accumulate pause clamp promote no-promote promote-suppressed runahead-wired idempotent\n";
        return 2;
    }
    std::string scen = argv[1];
    bool ok = false;
    if (scen == "accumulate") ok = scenario_accumulate();
    else if (scen == "pause") ok = scenario_pause();
    else if (scen == "clamp") ok = scenario_clamp();
    else if (scen == "promote") ok = scenario_promote();
    else if (scen == "no-promote") ok = scenario_no_promote();
    else if (scen == "promote-suppressed") ok = scenario_promote_suppressed();
    else if (scen == "runahead-wired") ok = scenario_runahead_wired();
    else if (scen == "idempotent") ok = scenario_idempotent();
    else {
        std::cerr << "unknown scenario: " << scen << "\n";
        return 2;
    }
    return ok ? 0 : 1;
}
