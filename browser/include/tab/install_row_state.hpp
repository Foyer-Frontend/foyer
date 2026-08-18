#pragma once

#include <string>
#include <vector>

#ifndef FOYER_HOST_TEST
#include "install_queue.hpp"
#endif

namespace foyer::browser::row_state {

// Pure, host-testable display logic for bezel/shader install rows.
// Maps (tag, snapshot, failed flag, idle label) -> detail text +
// spinner visibility. Mirrors what settings_tab.cpp renders via
// add_refresher and what wizard_activity.cpp renders via
// pollWizardWorkers. Extracted so host tests compile the REAL logic
// instead of reimplementing it.

struct RowDisplay {
    std::string detail;
    bool spinner_visible = false;
    bool is_active = false;
    bool is_pending = false;
    bool is_failed = false;
};

#ifdef FOYER_HOST_TEST
struct Snapshot {
    std::string active_tag;
    std::string last_status;
    std::vector<std::string> pending_tags;
};
#endif

#ifdef FOYER_HOST_TEST
inline RowDisplay compute(const std::string& tag,
                          const Snapshot& snap,
                          bool failed,
                          const std::string& idle_label) {
#else
inline RowDisplay compute(const std::string& tag,
                          const install_queue::Snapshot& snap,
                          bool failed,
                          const std::string& idle_label) {
#endif
    RowDisplay out;
    // Active — spinner + hint
    if (snap.active_tag == tag) {
        out.is_active = true;
        out.spinner_visible = true;
        out.detail = snap.last_status.empty() ? "Installing..." : snap.last_status;
        return out;
    }
    // Pending queued
    for (std::size_t i = 0; i < snap.pending_tags.size(); ++i) {
        if (snap.pending_tags[i] == tag) {
            out.is_pending = true;
            out.spinner_visible = false;
            out.detail = "Queued \xE2\x80\x94 " + std::to_string(i + 1) + " ahead";
            return out;
        }
    }
    // Failed
    if (failed) {
        out.is_failed = true;
        out.spinner_visible = false;
        out.detail = "Install failed \xE2\x80\x94 Tap to retry";
        return out;
    }
    // Idle
    out.detail = idle_label;
    out.spinner_visible = false;
    return out;
}

// Dedup helpers — mirrors install_queue::enqueue active/pending checks.
// Used by production code and host tests so reverting the relaxation
// makes tests fail.
inline bool should_block_active(const std::string& active_tag,
                                const std::string& tag,
                                bool worker_done) {
    if (active_tag.empty() || active_tag != tag) return false;
    return !worker_done;
}

inline bool should_block_pending(const std::vector<std::string>& pending_tags,
                                 const std::string& tag) {
    for (auto& p : pending_tags) if (p == tag) return true;
    return false;
}

inline bool should_block_enqueue(const std::string& active_tag,
                                 bool worker_done,
                                 const std::vector<std::string>& pending_tags,
                                 const std::string& tag) {
    if (should_block_active(active_tag, tag, worker_done)) return true;
    if (should_block_pending(pending_tags, tag)) return true;
    return false;
}

}  // namespace foyer::browser::row_state
