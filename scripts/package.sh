#!/usr/bin/env bash
# Build the release artifacts into dist/:
#
#   mlstream-<ver>-macos-arm64.tar.gz   relocatable binary package
#   mlstream-<ver>-py3-none-any.whl     Python bindings
#   SHA256SUMS
#
#   scripts/package.sh
#
# The binary package is a prefix tree that works wherever it is extracted:
# MLStream libraries are referenced through @rpath (plugin: @loader_path,
# tools: @executable_path), GStreamer/GLib through Homebrew's stable
# /opt/homebrew/opt paths, and no build or Cellar path is left in any
# binary. Everything is ad-hoc re-signed after editing.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
VERSION=$(sed -n "s/^  version : '\(.*\)',$/\1/p" "$ROOT/meson.build")
NAME="mlstream-$VERSION-macos-arm64"
DIST="$ROOT/dist"
BUILD="$ROOT/build-package"
STAGE_PREFIX=/mlstream-stage            # placeholder prefix, rewritten below
DESTDIR="$DIST/destdir"
PKG="$DIST/$NAME"

PYVERSION=$(sed -n 's/^__version__ = "\(.*\)"$/\1/p' "$ROOT/bindings/python/mlstream/__init__.py")
[[ "$PYVERSION" == "$VERSION" ]] || {
  echo "version $VERSION in meson.build, $PYVERSION in bindings/python/mlstream/__init__.py" >&2; exit 1; }
[[ $(uname -m) == arm64 ]] || { echo "build on Apple Silicon" >&2; exit 1; }
rm -rf "$DESTDIR" "$PKG" "$DIST/$NAME.tar.gz"
mkdir -p "$DIST"

echo "==> build $VERSION (release)"
if [[ -d "$BUILD" ]]; then
  meson setup --reconfigure "$BUILD" --buildtype=release --prefix=$STAGE_PREFIX \
    -Dplugindir=$STAGE_PREFIX/share/gstreamer-1.0/plugins -Dtests=false >/dev/null
else
  meson setup "$BUILD" --buildtype=release --prefix=$STAGE_PREFIX \
    -Dplugindir=$STAGE_PREFIX/share/gstreamer-1.0/plugins -Dtests=false >/dev/null
fi
ninja -C "$BUILD" >/dev/null
DESTDIR="$DESTDIR" ninja -C "$BUILD" install >/dev/null
mv "$DESTDIR$STAGE_PREFIX" "$PKG"
rm -rf "$DESTDIR"

echo "==> make binaries relocatable"
fix_binary() {   # file, rpath...
  local f=$1; shift
  chmod u+w "$f"
  # our libraries: absolute staging path -> @rpath/<name>
  otool -L "$f" | awk 'NR>1 {print $1}' | { grep "^$STAGE_PREFIX/" || true; } | while read -r dep; do
    install_name_tool -change "$dep" "@rpath/$(basename "$dep")" "$f"
  done
  # drop every existing rpath (staging prefix, versioned Homebrew Cellar)
  otool -l "$f" | awk '/LC_RPATH/ {getline; getline; print $2}' | while read -r rp; do
    install_name_tool -delete_rpath "$rp" "$f"
  done
  for rp in "$@"; do install_name_tool -add_rpath "$rp" "$f"; done
  codesign --force --sign - "$f" 2>/dev/null
}

for lib in "$PKG"/lib/libmlstream*.0.dylib; do
  install_name_tool -id "@rpath/$(basename "$lib")" "$lib"
  fix_binary "$lib" @loader_path /opt/homebrew/lib
done
# plugin in <prefix>/share/gstreamer-1.0/plugins -> libraries in <prefix>/lib
install_name_tool -id libgstmlstream.dylib \
  "$PKG/share/gstreamer-1.0/plugins/libgstmlstream.dylib"
fix_binary "$PKG/share/gstreamer-1.0/plugins/libgstmlstream.dylib" \
  @loader_path/../../../lib /opt/homebrew/lib
for tool in "$PKG"/bin/*; do
  fix_binary "$tool" @executable_path/../lib /opt/homebrew/lib
done

# pkg-config: prefix relative to the .pc file
sed -i '' "s|^prefix=.*|prefix=\${pcfiledir}/../..|" "$PKG"/lib/pkgconfig/*.pc

# nothing may still point at the staging prefix or a versioned Cellar
# (collect first: grep -q in a pipeline + pipefail would hide a match)
refs=$(find "$PKG" -type f \( -name '*.dylib' -o -path '*/bin/*' \) -print0 |
  xargs -0 -n1 sh -c 'otool -L "$0"; otool -l "$0" | grep -A2 LC_RPATH' 2>/dev/null)
texts=$(grep -rIl "$STAGE_PREFIX" "$PKG" 2>/dev/null || true)
if grep -E "$STAGE_PREFIX|/Cellar/" <<< "$refs" >/dev/null || [[ -n "$texts" ]]; then
  grep -E "$STAGE_PREFIX|/Cellar/" <<< "$refs" >&2 || true
  echo "$texts" >&2
  echo "leftover absolute paths in the package" >&2; exit 1
fi

echo "==> Python package, configs, examples"
mkdir -p "$PKG/lib/mlstream/python" "$PKG/share/mlstream"
cp -R "$ROOT/bindings/python/mlstream" "$PKG/lib/mlstream/python/"
find "$PKG" -name __pycache__ -prune -exec rm -rf {} +
cp -R "$ROOT/configs" "$PKG/share/mlstream/"
mkdir -p "$PKG/share/mlstream/examples"
cp "$ROOT/examples/python/detect.py" "$PKG/share/mlstream/examples/"
cp "$ROOT/LICENSE" "$ROOT/packaging/binary/README.txt" "$PKG/"
cp "$ROOT/packaging/binary/install.sh" "$PKG/"
chmod +x "$PKG/install.sh"

echo "==> archive"
tar -C "$DIST" -czf "$DIST/$NAME.tar.gz" "$NAME"
rm -rf "$PKG"

echo "==> Python wheel"
rm -f "$DIST"/mlstream-*.whl
uv build --wheel --out-dir "$DIST" "$ROOT/bindings/python" >/dev/null 2>&1
rm -rf "$ROOT/bindings/python/build" "$ROOT"/bindings/python/*.egg-info

(cd "$DIST" && shasum -a 256 ./*.tar.gz ./*.whl | sed 's|\./||' > SHA256SUMS)
echo
ls -lh "$DIST"/*.tar.gz "$DIST"/*.whl
cat "$DIST/SHA256SUMS"
