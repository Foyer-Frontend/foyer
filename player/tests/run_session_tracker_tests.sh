#!/usr/bin/env bash
# Host unit-test runner for foyer/player SessionTracker writeback.
# Compiles the REAL session_tracker.cpp unmodified against link-time
# fakes and exercises each spec scenario in its own process.
set -u

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
FOYER_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"

CXX=""
if command -v g++ >/dev/null 2>&1; then
  CXX="g++"
elif command -v clang++ >/dev/null 2>&1; then
  CXX="clang++"
else
  echo "No host C++ compiler found (need g++ or clang++)" >&2
  exit 1
fi

BIN="/tmp/foyer-session-tracker-test-$$"
SRC_TEST="$FOYER_ROOT/player/tests/session_tracker_test.cpp"
SRC_REAL="$FOYER_ROOT/player/src/plutonium/session_tracker.cpp"

echo "Building with $CXX ..."
if ! "$CXX" -std=c++17 \
  -I "$FOYER_ROOT/shared" \
  -I "$FOYER_ROOT/player/include" \
  -O2 -pthread \
  -o "$BIN" "$SRC_TEST" "$SRC_REAL"; then
  echo "Build failed" >&2
  exit 1
fi

SCENARIOS=(
  accumulate
  pause
  clamp
  promote
  no-promote
  promote-suppressed
  runahead-wired
  idempotent
)

FAIL=0
PASS=0

for s in "${SCENARIOS[@]}"; do
  echo "--- $s ---"
  if "$BIN" "$s"; then
    echo "PASS $s"
    PASS=$((PASS+1))
  else
    echo "FAIL $s"
    FAIL=$((FAIL+1))
  fi
done

echo ""
echo "Results: $PASS passed, $FAIL failed out of $((PASS+FAIL))"

# Clean up binary
rm -f "$BIN"

if [ "$FAIL" -ne 0 ]; then
  exit 1
fi
exit 0
