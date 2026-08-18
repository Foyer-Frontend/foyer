#!/usr/bin/env bash
# FOYER-003 — Host runner for bezel/shader retry state machine.
# Compiles the REAL tab/install_row_state.hpp unmodified against
# no borealis dependency (FOYER_HOST_TEST) and exercises each
# Step 5 scenario.
set -eu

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

BIN="/tmp/foyer-bezel-retry-test-$$"
SRC_TEST="$FOYER_ROOT/browser/tests/bezel_shader_retry_test.cpp"

echo "Building bezel_shader_retry_test with $CXX ..."
if ! "$CXX" -std=c++20 \
  -DFOYER_HOST_TEST \
  -I "$FOYER_ROOT/browser/include" \
  -O2 \
  -o "$BIN" "$SRC_TEST"; then
  echo "Build failed" >&2
  exit 1
fi

echo "Running bezel_shader_retry_test ..."
if "$BIN"; then
  echo "PASS bezel_shader_retry_test"
  rm -f "$BIN"
  exit 0
else
  echo "FAIL bezel_shader_retry_test"
  rm -f "$BIN"
  exit 1
fi
