#!/bin/sh
# Make "MLStream Studio.app" in this folder's parent's build/.
# Usage: studio/Scripts/make_app.sh [debug|release]
#
# The engine is copied into the app, so it can be moved to /Applications and
# goes on working while you change the source. It still needs GStreamer of
# Homebrew and macOS 26, and has no models in it: it looks for them in
# ~/Library/Application Support/MLStream/models and in the models/ folder here.
set -eu
studio=$(cd "$(dirname "$0")/.." && pwd)
root=$(cd "$studio/.." && pwd)
kind=${1:-release}
[ -e "$root/build/libs/libmlstreamflow.dylib" ] || {
  echo "Build the engine first: ninja -C build" >&2
  exit 1
}
for product in MLStreamStudio StudioStart; do
  swift build --package-path "$studio" -c "$kind" --product $product
done
built=$(swift build --package-path "$studio" -c "$kind" --show-bin-path)

# With a certificate the keychain knows the app again after each build, and
# does not ask for every password once more.
name=$(security find-identity -v -p codesigning |
  awk '/"Apple Development:/ { print $2; exit }')
sign() { codesign --force --identifier dev.mlstream.studio --sign "${name:--}" "$@" 2>&1 | grep -v 'replacing existing' || true; }

# A program or library finds ours only in the app, and those of Homebrew by
# their full names.
rpath() {    # rpath file folder
  otool -l "$1" | awk '/LC_RPATH/ { getline; getline; print $2 }' | sort -u |
    while read -r old; do install_name_tool -delete_rpath "$old" "$1" 2>/dev/null; done
  install_name_tool -add_rpath "$2" "$1" 2>/dev/null
}

app="$root/build/MLStream Studio.app"
new="$root/build/.studio-app"
rm -rf "$new"
mkdir -p "$new/Contents/MacOS" "$new/Contents/Helpers" "$new/Contents/Frameworks" \
  "$new/Contents/Resources/plugins" "$new/Contents/Resources/configs" "$new/Contents/Resources/tools"
cd "$new/Contents"
cp "$built/MLStreamStudio" "$built/StudioStart" MacOS/
rpath MacOS/MLStreamStudio @executable_path/../Frameworks
cp "$root/build/tools/mlstream-host" Helpers/
rpath Helpers/mlstream-host @executable_path/../Frameworks
for part in flow infer memory meta; do
  cp "$root/build/libs/libmlstream$part.0.dylib" Frameworks/
  rpath "Frameworks/libmlstream$part.0.dylib" @loader_path
done
cp "$root/build/plugins/mlstream/libgstmlstream.dylib" Resources/plugins/
rpath Resources/plugins/libgstmlstream.dylib @loader_path/../../Frameworks
for file in deim_n.ini yolov8n.ini yolov8n_cls.ini plate.ini ppocrv5_det.ini \
  ppocrv5_rec_en.ini text_labels.txt; do
  cp "$root/configs/$file" Resources/configs/
done
cp "$root"/tools/export_* Resources/tools/
cp -R "$studio/App/Examples" "$studio/App/AppIcon.icns" "$root/LICENSE" Resources/
cp "$studio/App/Info.plist" Info.plist
version=$(sed -n "s/^  version : '\(.*\)',$/\1/p" "$root/meson.build")
plutil -replace CFBundleShortVersionString -string "$version" Info.plist
plutil -insert MLStreamModels -string "$root/models" Info.plist

for file in Frameworks/*.dylib Resources/plugins/*.dylib Helpers/* MacOS/MLStreamStudio; do sign "$file"; done
sign "$new"
codesign --verify --deep --strict "$new"
rm -rf "$app"
mv "$new" "$app"
echo "$app"
