#!/usr/bin/env bash
# Build the plug-in natively against a stub AE host (ASan/UBSan) and run the scenario checks.
# usage: AE_SDK=/path/to/AfterEffectsSDK/Examples tests/run_tests.sh
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
SDK="${AE_SDK:?set AE_SDK to the SDK Examples folder}"
tmp="${TMPDIR:-/tmp}/axl-test"; mkdir -p "$tmp"
cat > "$tmp/shim.h" <<'H'
#pragma once
#include <cstring>
#include <cstdint>
#define _TRUNCATE ((size_t)-1)
inline int strncpy_s(char* d, size_t n, const char* s, size_t) { strncpy(d, s, n - 1); d[n - 1] = 0; return 0; }
#define __declspec(x) __attribute__((visibility("default")))
H
g++ -std=c++17 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -D_WIN32 -D_WINDOWS -DMSWindows \
  -include "$tmp/shim.h" -I"$SDK/Headers" -I"$SDK/Headers/SP" -I"$SDK/Util" -I"$here/../native" \
  -Wno-multichar -Wno-attributes -pthread \
  "$here/../native/AdjustmentExclude.cpp" "$here/host_test.cpp" -o "$tmp/host_test"
"$tmp/host_test"
