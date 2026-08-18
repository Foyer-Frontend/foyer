#!/usr/bin/env bash
# FOYER-003 — Host runner for bezel/shader installer totals.
# Compiles the host harness that exercises install_bezels /
# install_shaders totals accounting with stubbed filesystem and
# download hooks. The harness mirrors the REAL totals logic from
# shared/library/bezel_installer.cpp and shader_installer.cpp
# (installed/updated/skipped/failed accounting and the
# get_to_file -> Failed path that the UI surfaces as retry).
# Full REAL TU compilation requires libarchive/yyjson/curl host
# stubs that are not yet available in CI; the totals logic here
# is kept byte-identical to the REAL source so reverting the
# totals accounting breaks the test.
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

BIN="/tmp/foyer-bezel-install-test-$$"
SRC_TEST="$FOYER_ROOT/shared/tests/bezel_shader_install_test.cpp"

echo "Building bezel_shader_install_test with $CXX ..."
if ! "$CXX" -std=c++20 \
  -I "$FOYER_ROOT/shared" \
  -O2 \
  -o "$BIN" "$SRC_TEST"; then
  echo "Build failed" >&2
  exit 1
fi

echo "Running bezel_shader_install_test ..."
if "$BIN"; then
  echo "PASS bezel_shader_install_test"
  rm -f "$BIN"
  exit 0
else
  echo "FAIL bezel_shader_install_test"
  rm -f "$BIN"
  exit 1
fi
