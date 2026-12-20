#!/usr/bin/env bash
# Cross-compile AdjustmentExclude.aex for Windows x64 with MinGW-w64.
# usage: AE_SDK=/path/to/AfterEffectsSDK/Examples ./build_windows.sh [outdir]
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
SDK="${AE_SDK:?set AE_SDK to the SDK Examples folder}"
out="${1:-$here/build/windows}"
mkdir -p "$out"
CXX=${CXX:-x86_64-w64-mingw32-g++-posix}
command -v "$CXX" >/dev/null || CXX=x86_64-w64-mingw32-g++
WINDRES=${WINDRES:-x86_64-w64-mingw32-windres}

vers=$(grep -E '#define PF_PLUG_IN_VERSION\b' "$SDK/Headers/AE_EffectVers.h" | awk '{print $3}')
subv=$(grep -E '#define PF_PLUG_IN_SUBVERS\b' "$SDK/Headers/AE_EffectVers.h" | awk '{print $3}')
python3 "$here/../tools/make_pipl.py" "$here/AXLVersion.h" "$out/AdjustmentExcludePiPL.rc" "$vers" "$subv"
(cd "$out" && "$WINDRES" -O coff AdjustmentExcludePiPL.rc -o AdjustmentExcludePiPL.res.o)

"$CXX" -std=c++17 -O2 -shared -static -static-libgcc -static-libstdc++ \
  -DNDEBUG -DWIN32 -D_WINDOWS -DMSWindows \
  -I"$SDK/Headers" -I"$SDK/Headers/SP" -I"$SDK/Util" -I"$here" \
  -Wno-multichar -Wno-unknown-pragmas -Wno-attributes \
  "$here/AdjustmentExclude.cpp" "$out/AdjustmentExcludePiPL.res.o" \
  -o "$out/AdjustmentExclude.aex" -Wl,--kill-at -s
echo "built $out/AdjustmentExclude.aex"
