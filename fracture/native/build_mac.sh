#!/usr/bin/env bash
# Build Fracture.plugin (universal arm64 + x86_64) on macOS.
# usage: AE_SDK=/path/to/AfterEffectsSDK/Examples ./build_mac.sh [outdir]
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
SDK="${AE_SDK:?set AE_SDK to the Mac SDK Examples folder (contains Headers, Resources, Util)}"
out="${1:-$here/build/mac}"
bundle="$out/Fracture.plugin"
rm -rf "$bundle"
mkdir -p "$bundle/Contents/MacOS" "$bundle/Contents/Resources"

xcrun clang++ -std=c++17 -O2 -arch arm64 -arch x86_64 -mmacosx-version-min=11.0 \
  -bundle -fvisibility=hidden -DNDEBUG \
  -I"$SDK/Headers" -I"$SDK/Headers/SP" -I"$SDK/Util" -I"$here" \
  -Wno-multichar -Wno-deprecated-declarations \
  "$here/Fracture.cpp" -o "$bundle/Contents/MacOS/Fracture" \
  -framework CoreFoundation

xcrun Rez -o "$bundle/Contents/Resources/Fracture.rsrc" -useDF \
  -d AE_OS_MAC -d __MACH__ \
  -i "$SDK/Headers" -i "$SDK/Headers/SP" -i "$SDK/Resources" -i "$here" \
  "$here/FracturePiPL.r"

cat > "$bundle/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleDevelopmentRegion</key><string>English</string>
  <key>CFBundleExecutable</key><string>Fracture</string>
  <key>CFBundleIdentifier</key><string>local.bstnys.fracture</string>
  <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
  <key>CFBundleName</key><string>Fracture</string>
  <key>CFBundlePackageType</key><string>eFKT</string>
  <key>CFBundleSignature</key><string>FXTC</string>
  <key>CFBundleShortVersionString</key><string>1.1.0</string>
  <key>CFBundleVersion</key><string>1.1.0</string>
  <key>LSMinimumSystemVersion</key><string>11.0</string>
</dict>
</plist>
PLIST
printf 'eFKTFXTC' > "$bundle/Contents/PkgInfo"
codesign --force --deep -s - "$bundle"
echo "built $bundle"
