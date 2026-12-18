#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
app_name=${1:-"Ath10k Connectivity.app"}
# R41: 只接受 build/ 下的应用名，避免 ../.. 把产物写到 build/ 之外。
case "$app_name" in
    "" | . | .. | */*)
        echo "invalid app bundle name: $app_name" >&2
        exit 1
        ;;
esac
app_dir="$PWD/build/$app_name"
iconset="$PWD/build/Ath10kAppIcon.iconset"
app_version=$(plutil -extract CFBundleShortVersionString raw -o - templates/Ath10kMac.kext/Contents/Info.plist)
# 版本号会原样嵌进 Info.plist 的 XML，必须是 major.minor.patch。
printf '%s' "$app_version" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+$' || {
    echo "invalid CFBundleShortVersionString: $app_version" >&2
    exit 1
}
mkdir -p "$app_dir/Contents/MacOS" "$app_dir/Contents/Resources"
ATH10K_ICONSET="$iconset" swift scripts/generate-app-icon.swift
iconutil --convert icns --output "$app_dir/Contents/Resources/AppIcon.icns" "$iconset"
xcrun clang++ -std=c++17 -fobjc-arc -Wall -Wextra -Werror -Wno-deprecated-declarations \
    -arch x86_64 -mmacosx-version-min=11.0 app/Main.mm \
    -framework Cocoa -framework IOKit -framework Security -framework ServiceManagement -o "$app_dir/Contents/MacOS/Ath10kConnectivity"
cat >"$app_dir/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>com.github.zjr-attention.Ath10kMacApp</string>
<key>CFBundleName</key><string>Ath10k Connectivity</string>
<key>CFBundleDevelopmentRegion</key><string>en</string>
<key>CFBundleExecutable</key><string>Ath10kConnectivity</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleIconFile</key><string>AppIcon.icns</string>
<key>CFBundleShortVersionString</key><string>${app_version}</string>
<key>CFBundleVersion</key><string>${app_version}</string>
<key>NSHighResolutionCapable</key><true/>
<key>LSUIElement</key><true/>
</dict></plist>
PLIST
for lproj in "$PWD"/app/*.lproj; do
    [ -d "$lproj" ] || continue
    ditto "$lproj" "$app_dir/Contents/Resources/$(basename "$lproj")"
done
codesign --force --sign - "$app_dir"
printf 'App criado: %s\nAbra usando ./scripts/run-connectivity.sh\n' "$app_dir"
