# SessionTracker host unit tests

Host-side suite that proves the `foyer/player` per-game writeback contract without Switch hardware.

## What it proves

The tracker singleton `SessionTracker` is specified in `openspec/specs/player-session-writeback/spec.md`. The suite compiles the **real** `player/src/plutonium/session_tracker.cpp` unmodified and checks every measurement invariant with real wall-clock sleeps (±250 ms tolerance at 60 Hz):

| Scenario | What it proves |
|---|---|
| `accumulate` | Uninterrupted play at 60 Hz accumulates honestly within 100 ms (spec: wallclock seconds excluding pause/suspend). |
| `pause` | Intervals where `set_paused(true)` is active are excluded from the final seconds. |
| `clamp` | A single tick delta > 1 s (HOS HOME / sleep) is discarded and does not inflate playtime. |
| `promote` | When general `shader_name` changes during the session and differs from the start per-game baseline, `set_per_game_shader` is called; playtime is additive (pre-seeded 100 s → 100 + session). |
| `no-promote` | No shader change → no `set_per_game_shader` call, while playtime/`last_played` are still written. |
| `promote-suppressed` | Change that lands back on the start per-game value is suppressed (second arm of the conditional). |
| `runahead-wired` | `runahead_frames` change is wired through the same conditional so a future knob lights up automatically. |
| `idempotent` | Second `finalize()` is a no-op — no double-counted playtime or duplicate writes. |

Additional implicit coverage: singleton is bound to `argv[1]` rom_path via `start()`, and `finalize()` is synchronous before chain-launch (the Quit-cell ordering is audited separately in Step 4).

## Link-time fake rationale

`session_tracker.cpp` calls only:

- `foyer::library::config()` (+ reads `shader_name` / `runahead_frames`)
- `foyer::library::per_game_shader` / `per_game_runahead` (reads)
- `foyer::library::add_per_game_playtime` / `mark_per_game_played` / `set_per_game_shader` / `set_per_game_runahead` (writes)
- `foyer::log::write`

All three production headers (`config.hpp`, `per_game.hpp`, `platform/log.hpp`) are host-compilable — no `switch.h`, no `yyjson`, no `foyer_shared` linkage. The single test TU `session_tracker_test.cpp` provides **link-time fakes** for those symbols (in-memory maps + call-recording vectors) and links directly against the real `session_tracker.cpp`. Assertions use `std::this_thread::sleep_for` with documented tolerance, so they exercise the real 60 Hz tick / clamp / pause-gate logic.

The singleton's `m_finalised` flag means one `finalize()` per process, so the test binary dispatches on `argv[1]`; the runner executes each scenario as its own process.

## Why a standalone script, not a CMake target

The host toolchain (native `g++` / `clang++`) is disjoint from the devkitPro Switch toolchain that owns the `player/` CMake graph (`foyer_plutonium` is pinned to `CXX_STANDARD 17`, but the player NROs are built with `aarch64-none-elf-g++`). Adding a host test target would either pollute the Switch graph with host flags or require a second CMake toolchain file. A small `run_session_tracker_tests.sh` keeps the Switch graph Switch-only and lets the test run on any dev machine with a single command without configuring a separate build directory.

## Run

From the `foyer` root or from `player/tests/`:

```sh
bash foyer/player/tests/run_session_tracker_tests.sh
# or
./foyer/player/tests/run_session_tracker_tests.sh
# or from inside the folder
cd foyer/player/tests && ./run_session_tracker_tests.sh
```

Builds once with `g++` (fallback `clang++`), `-std=c++17`, `-I foyer/shared -I foyer/player/include`, then runs the eight scenarios and prints per-scenario PASS/FAIL. Exit code is 0 on 8/8 pass, non-zero otherwise.

## On-hardware verification (operator)

Chain-launch durability, HOS HOME losing the session, and the exact `per_game.jsonc` atomic rewrite are not exercisable host-side. After the host suite passes, the operator runs the hardware handoff checklist in the task `docs` document (play ~2 min, pause, Quit, pull `sdmc:/foyer/data/config/per_game.jsonc` over MTP, etc.).
