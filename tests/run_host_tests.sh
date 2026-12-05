#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build="$(mktemp -d)"
trap 'rm -rf "$build"' EXIT
for test in test_research_thermal test_sensor_registry test_flow_input; do
    "${CXX:-g++}" -std=c++17 -Wall -Wextra -Werror -pedantic -I"$root/src/research" "$root/tests/$test.cpp" -o "$build/$test"
    "$build/$test"
    printf '%s PASS\n' "$test"
done
