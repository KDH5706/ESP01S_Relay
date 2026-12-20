#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
temp="$(mktemp -d "$PWD/.test-build.XXXXXX")"
trap 'rm -rf "$temp"' EXIT
"${CXX:-c++}" -std=c++11 -Wall -Wextra -Werror -pedantic \
  -Iinclude -Itests/stubs tests/policies.cpp -o "$temp/policies"
"$temp/policies"
node --check data/script.js
node tests/events.cjs
