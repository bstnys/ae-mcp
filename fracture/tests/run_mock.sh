#!/usr/bin/env bash
# Build the plug-in natively against a stub AE host (ASan/UBSan) and render one frame.
# usage: AE_SDK=/path/to/Examples tests/run_mock.sh in.rgba W H out.rgba bpc [param=value ...]
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
SDK="${AE_SDK:?}"
tmp="${TMPDIR:-/tmp}/fracture-mock"; mkdir -p "$tmp"
cat > "$tmp/shim.h" <<'H'
#pragma once
#include <cstring>
#define _TRUNCATE ((size_t)-1)
inline int strncpy_s(char* d, size_t n, const char* s, size_t) { strncpy(d, s, n - 1); d[n - 1] = 0; return 0; }
#define __declspec(x) __attribute__((visibility("default")))
H
g++ -std=c++17 -g -O1 -fsanitize=address,undefined -D_WIN32 -D_WINDOWS -DMSWindows -DMOCK_DIRECT -include "$tmp/shim.h" \
  -I"$SDK/Headers" -I"$SDK/Headers/SP" -I"$SDK/Util" -I"$here/../native" -Wno-multichar -Wno-attributes -pthread \
  "$here/../native/Fracture.cpp" "$here/mock_host.cpp" -o "$tmp/mock"
"$tmp/mock" x "$@"
