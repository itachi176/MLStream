#!/usr/bin/env bash
# Build MLStream in release mode and install it.
#
#   scripts/install.sh [--prefix DIR] [--python PY] [--no-python] [--uninstall]
#
# Default prefix: ~/.local (no sudo). There the GStreamer plugin goes to
# ~/.local/share/gstreamer-1.0/plugins, which GStreamer scans by itself, so
# no GST_PLUGIN_PATH is needed. With another prefix the plugin goes to
# <prefix>/lib/gstreamer-1.0 (add it to GST_PLUGIN_PATH; the Python package
# does that on its own).
#
# Installs:
#   <prefix>/lib/libmlstream{meta,memory,infer,flow}.dylib, headers, pkg-config
#   the plugin (see above)
#   <prefix>/bin/mlstream-app, mlstream-flow, mlstream-dump, rtsp-test-server
#   <prefix>/share/mlstream/configs  (settings of the models flows can name)
#   <prefix>/lib/mlstream/python/mlstream   (Python package)
#   a .pth file in PY's user site-packages, so `import mlstream` works
#   (skip with --no-python)
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
PREFIX="$HOME/.local"
PY=/opt/homebrew/bin/python3
WITH_PYTHON=1
UNINSTALL=0

while (( $# )); do
  case "$1" in
    --prefix) PREFIX=$2; shift 2 ;;
    --python) PY=$2; shift 2 ;;
    --no-python) WITH_PYTHON=0; shift ;;
    --uninstall) UNINSTALL=1; shift ;;
    -h|--help) sed -n '2,21p' "$0"; exit 0 ;;
    *) echo "unknown option $1" >&2; exit 2 ;;
  esac
done

PREFIX=$(mkdir -p "$PREFIX" && cd "$PREFIX" && pwd)
BUILD="$ROOT/build-release"
PYDIR="$PREFIX/lib/mlstream/python"
PLUGINDIR="$PREFIX/lib/gstreamer-1.0"
[[ "$PREFIX" == "$HOME/.local" ]] && PLUGINDIR="$HOME/.local/share/gstreamer-1.0/plugins"

pth_file() {
  local site
  site=$("$PY" -c 'import site; print(site.getusersitepackages())' 2>/dev/null) || return 1
  echo "$site/mlstream.pth"
}

if (( UNINSTALL )); then
  if [[ -d "$BUILD" ]]; then
    ninja -C "$BUILD" uninstall
  else
    echo "no $BUILD: nothing to uninstall with ninja" >&2
  fi
  rm -rf "$PREFIX/lib/mlstream"
  if [[ -x "$PY" ]] && f=$(pth_file) && [[ -f "$f" ]]; then rm -f "$f"; echo "removed $f"; fi
  echo "uninstalled from $PREFIX"
  exit 0
fi

echo "==> configure ($BUILD, prefix $PREFIX)"
if [[ -d "$BUILD" ]]; then
  meson setup --reconfigure "$BUILD" --buildtype=release --prefix="$PREFIX" \
    -Dplugindir="$PLUGINDIR" -Dtests=false >/dev/null
else
  meson setup "$BUILD" --buildtype=release --prefix="$PREFIX" \
    -Dplugindir="$PLUGINDIR" -Dtests=false >/dev/null
fi

echo "==> build + install"
ninja -C "$BUILD" install | grep -E "^Installing" | sed "s|$PREFIX|<prefix>|" || true

if (( WITH_PYTHON )); then
  echo "==> Python package -> $PYDIR"
  rm -rf "$PYDIR"
  mkdir -p "$PYDIR"
  cp -R "$ROOT/bindings/python/mlstream" "$PYDIR/"
  find "$PYDIR" -name __pycache__ -prune -exec rm -rf {} +
  if [[ -x "$PY" ]] && "$PY" -c 'import gi' 2>/dev/null && f=$(pth_file); then
    mkdir -p "$(dirname "$f")"
    echo "$PYDIR" > "$f"
    echo "    $PY: import mlstream enabled via $f"
  else
    echo "    $PY has no PyGObject (brew install pygobject3);"
    echo "    use: export PYTHONPATH=$PYDIR"
  fi
fi

cat <<EOF

Installed to $PREFIX
  plugin   $PLUGINDIR/libgstmlstream.dylib
  tools    $PREFIX/bin/mlstream-app, $PREFIX/bin/mlstream-flow, $PREFIX/bin/mlstream-dump, $PREFIX/bin/rtsp-test-server
Check:     gst-inspect-1.0 mlstream
EOF
if [[ "$PLUGINDIR" != "$HOME/.local/share/gstreamer-1.0/plugins" ]]; then
  echo "           (first: export GST_PLUGIN_PATH=$PLUGINDIR)"
fi
case ":$PATH:" in *":$PREFIX/bin:"*) ;; *) echo "Add to PATH: export PATH=$PREFIX/bin:\$PATH" ;; esac
