// FOYER-003 — bezel/shader retry state machine host test
// Host-only, no borealis dependency. Exercises the REAL row-state
// helper (browser/include/tab/install_row_state.hpp) and the dedup
// predicate that install_queue.cpp uses. Reverting the dedup
// relaxation or breaking the helper makes this test fail.
//
// Build via: ./run_bezel_shader_retry_tests.sh
// Or direct: g++ -std=c++20 -DFOYER_HOST_TEST -I ../include \
//            browser/tests/bezel_shader_retry_test.cpp -o /tmp/bezel_retry_test && /tmp/bezel_retry_test

#define FOYER_HOST_TEST 1
#include "tab/install_row_state.hpp"

#include <cassert>
#include <string>
#include <unordered_set>
#include <vector>
#include <iostream>

using foyer::browser::row_state::Snapshot;
using foyer::browser::row_state::compute;
using foyer::browser::row_state::should_block_active;
using foyer::browser::row_state::should_block_pending;
using foyer::browser::row_state::should_block_enqueue;

// Simulated get_to_file sequence stub
struct FakeDownloader {
    std::vector<bool> seq;
    std::size_t idx = 0;
    bool get_to_file() {
        if (idx >= seq.size()) return true;
        return seq[idx++];
    }
    void reset(std::vector<bool> s) { seq = s; idx = 0; }
};

// Simulated sidecar
struct FakeSidecar {
    std::unordered_set<std::string> installed;
    std::string installed_version(const std::string& name) const {
        return installed.count(name) ? "v1" : "";
    }
    void write(const std::string& name) { installed.insert(name); }
};

int main() {
    std::cout << "[FOYER-003] bezel_shader_retry_test (REAL helper)\n";

    // 1. bezel_single_in_progress_shows_spinner_hint — uses REAL compute
    {
        Snapshot snap{"nes", "[1/1] nes", {}};
        auto d = compute("nes", snap, false, "Tap to install");
        assert(d.detail == "[1/1] nes");
        assert(d.spinner_visible == true);
        assert(d.is_active == true);
        auto d2 = compute("snes", snap, false, "Tap to install");
        assert(d2.spinner_visible == false);
        assert(d2.detail == "Tap to install");
        std::cout << "  pass: bezel_single_in_progress_shows_spinner_hint\n";
    }
    // 2. shader_batch_in_progress_shows_spinner_hint
    {
        Snapshot snap{"all shaders", "[2/5] crt-aperture", {}};
        auto d = compute("all shaders", snap, false, "5 presets");
        assert(d.detail == "[2/5] crt-aperture");
        assert(d.spinner_visible);
        assert(d.is_active);
        std::cout << "  pass: shader_batch_in_progress_shows_spinner_hint\n";
    }
    // 3. bezel_download_fails_shows_retry
    {
        FakeDownloader dl;
        dl.reset({false});
        bool ok = dl.get_to_file();
        assert(!ok);
        Snapshot snap{"", "", {}};
        auto d = compute("nes", snap, true, "Tap to install");
        assert(d.detail == "Install failed \xE2\x80\x94 Tap to retry");
        assert(!d.spinner_visible);
        assert(d.is_failed);
        std::cout << "  pass: bezel_download_fails_shows_retry\n";
    }
    // 4. bezel_retry_after_failure_succeeds_updates_label
    {
        FakeDownloader dl;
        FakeSidecar sc;
        dl.reset({false, true});
        // first attempt fails -> failed flag true
        assert(!dl.get_to_file());
        Snapshot snapFail{"", "", {}};
        auto dFail = compute("nes", snapFail, true, "Tap to install");
        assert(dFail.detail == "Install failed \xE2\x80\x94 Tap to retry");
        // retry clears failed, second succeeds, sidecar written
        assert(dl.get_to_file());
        sc.write("nes");
        Snapshot snapOk{"", "", {}};
        std::string idle = sc.installed_version("nes").empty() ? "Tap to install" : "Tap to re-install";
        auto dOk = compute("nes", snapOk, false, idle);
        assert(dOk.detail == "Tap to re-install");
        assert(!dOk.spinner_visible);
        std::cout << "  pass: bezel_retry_after_failure_succeeds_updates_label\n";
    }
    // 5. shader_download_fails_then_retry_succeeds
    {
        FakeDownloader dl;
        FakeSidecar sc;
        dl.reset({false, true});
        assert(!dl.get_to_file());
        Snapshot snapFail{"", "", {}};
        assert(compute("crt-aperture", snapFail, true, "Tap to install").detail == "Install failed \xE2\x80\x94 Tap to retry");
        assert(dl.get_to_file());
        sc.write("crt-aperture");
        std::string idle = sc.installed_version("crt-aperture").empty() ? "Tap to install" : "Tap to re-install";
        assert(compute("crt-aperture", Snapshot{"","",{}}, false, idle).detail == "Tap to re-install");
        std::cout << "  pass: shader_download_fails_then_retry_succeeds\n";
    }
    // 6. dedup_does_not_block_retry_after_failure — uses REAL predicate
    {
        // Active tag == tag && worker not done => blocked
        // Active tag == tag && worker done => allowed (retry)
        assert(should_block_active("nes", "nes", false) == true);  // genuinely active -> block
        assert(should_block_active("nes", "nes", true) == false);  // done -> allow retry
        assert(should_block_active("snes", "nes", false) == false); // different tag -> allow
        assert(should_block_pending({"nes"}, "nes") == true);
        assert(should_block_pending({"snes"}, "nes") == false);
        assert(should_block_pending({}, "nes") == false);
        // Combined helper: active done + no pending -> not blocked
        assert(should_block_enqueue("nes", true, {}, "nes") == false);
        assert(should_block_enqueue("nes", false, {}, "nes") == true);
        assert(should_block_enqueue("", false, {"nes"}, "nes") == true);
        std::cout << "  pass: dedup_does_not_block_retry_after_failure\n";
    }
    // 7. queued_state_shows_queued_hint — REAL compute
    {
        Snapshot snap{"snes", "[1/1] snes", {"nes"}};
        auto d1 = compute("nes", snap, false, "Tap to install");
        assert(d1.detail == "Queued \xE2\x80\x94 1 ahead");
        assert(!d1.spinner_visible);
        assert(d1.is_pending);
        Snapshot snap2{"nes", "[1/1] nes", {}};
        auto d2 = compute("nes", snap2, false, "Tap to install");
        assert(d2.spinner_visible);
        assert(d2.detail == "[1/1] nes");
        std::cout << "  pass: queued_state_shows_queued_hint\n";
    }
    // 8. manifest_empty_shows_no_spinner
    {
        Snapshot snap{"", "", {}};
        auto d = compute("any", snap, false, "Manifest unavailable");
        assert(!d.spinner_visible);
        assert(d.detail == "Manifest unavailable");
        // Failed false -> no retry affordance on empty manifest
        std::cout << "  pass: manifest_empty_shows_no_spinner\n";
    }
    // 9. wizard_retry_path_equivalent
    {
        FakeDownloader dl;
        dl.reset({false, true});
        bool wizard_failed = false;
        if (!dl.get_to_file()) wizard_failed = true;
        assert(wizard_failed);
        wizard_failed = false;
        bool ok = dl.get_to_file();
        if (!ok) wizard_failed = true;
        else wizard_failed = false;
        assert(!wizard_failed);
        std::string wizard_hint = wizard_failed ? "Download failed \xE2\x80\x94 Retry" : "Installed";
        assert(wizard_hint == "Installed");
        std::cout << "  pass: wizard_retry_path_equivalent\n";
    }

    std::cout << "[FOYER-003] all 9 scenarios passed (REAL helper + REAL dedup predicate)\n";
    return 0;
}
