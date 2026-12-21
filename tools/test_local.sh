#!/bin/sh
# Builds everything and runs the whole test suite on this machine. Run before every push to main:
# CI runs the macOS tests only weekly and on demand (see .github/workflows/build.yml).
set -e
cd "$(dirname "$0")/.."
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release > /dev/null
cmake --build build
ctest --test-dir build -j 6 --output-on-failure
