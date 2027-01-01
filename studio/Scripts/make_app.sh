#!/bin/sh
# Make "MLStream Studio.app" in this folder's parent's build/.
# Usage: studio/Scripts/make_app.sh [debug|release]
# The app uses the engine in build/libs, so it runs on this Mac only.
set -eu
studio=$(cd "$(dirname "$0")/.." && pwd)
kind=${1:-release}
[ -e "$studio/../build/libs/libmlstreamflow.dylib" ] || {
  echo "Build the engine first: ninja -C build" >&2
  exit 1
}
swift build --package-path "$studio" -c "$kind" --product MLStreamStudio
app="$studio/../build/MLStream Studio.app"
mkdir -p "$app/Contents/MacOS"
cp "$studio/App/Info.plist" "$app/Contents/Info.plist"
cp "$(swift build --package-path "$studio" -c "$kind" --show-bin-path)/MLStreamStudio" \
  "$app/Contents/MacOS/MLStreamStudio"
# With a certificate the keychain knows the app again after each build, and
# does not ask for every password once more.
name=$(security find-identity -v -p codesigning |
  awk '/"Apple Development:/ { print $2; exit }')
codesign --force --sign "${name:--}" "$app"
echo "$(cd "$app" && pwd)"
