#!/usr/bin/env bash
# Install this MLStream binary package.
#
#   ./install.sh [--prefix DIR] [--python PY] [--uninstall]
#
# Default prefix ~/.local: the GStreamer plugin lands in
# ~/.local/share/gstreamer-1.0/plugins, which GStreamer scans by itself.
# Requires: brew install gstreamer   (and pygobject3 for Python)
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
PREFIX="$HOME/.local"
PY=/opt/homebrew/bin/python3
UNINSTALL=0
while (( $# )); do
  case "$1" in
    --prefix) PREFIX=$2; shift 2 ;;
    --python) PY=$2; shift 2 ;;
    --uninstall) UNINSTALL=1; shift ;;
    -h|--help) sed -n '2,10p' "$0"; exit 0 ;;
    *) echo "unknown option $1" >&2; exit 2 ;;
  esac
done
mkdir -p "$PREFIX"
PREFIX=$(cd "$PREFIX" && pwd)
MANIFEST="$PREFIX/share/mlstream/MANIFEST"

pth_file() {
  "$PY" -c 'import site; print(site.getusersitepackages())' 2>/dev/null | sed 's|$|/mlstream.pth|'
}

if (( UNINSTALL )); then
  [[ -f "$MANIFEST" ]] || { echo "no MLStream install in $PREFIX" >&2; exit 1; }
  while read -r f; do rm -f "$PREFIX/$f"; done < "$MANIFEST"
  rm -rf "$PREFIX/lib/mlstream" "$PREFIX/share/mlstream" "$PREFIX/include/mlstream"
  [[ -x "$PY" ]] && f=$(pth_file) && rm -f "$f"
  rm -rf "$HOME/.cache/gstreamer-1.0"
  echo "MLStream removed from $PREFIX"
  exit 0
fi

command -v gst-inspect-1.0 >/dev/null || echo "warning: GStreamer not found (brew install gstreamer)" >&2

items=(lib include bin share)
( cd "$HERE" && find "${items[@]}" \( -type f -o -type l \) ) > "$HERE/.manifest"
for d in "${items[@]}"; do
  mkdir -p "$PREFIX/$d"
  ditto "$HERE/$d" "$PREFIX/$d"
done
mkdir -p "$(dirname "$MANIFEST")"
mv "$HERE/.manifest" "$MANIFEST"
# downloaded archives are quarantined; the binaries are ad-hoc signed
xattr -dr com.apple.quarantine "$PREFIX/lib" "$PREFIX/bin" "$PREFIX/share" 2>/dev/null || true
rm -rf "$HOME/.cache/gstreamer-1.0"     # rescan plugins

if [[ -x "$PY" ]] && "$PY" -c 'import gi' 2>/dev/null; then
  f=$(pth_file); mkdir -p "$(dirname "$f")"
  echo "$PREFIX/lib/mlstream/python" > "$f"
  py_msg="import mlstream works with $PY"
else
  py_msg="for Python: brew install pygobject3, then export PYTHONPATH=$PREFIX/lib/mlstream/python"
fi

cat <<MSG
MLStream installed to $PREFIX
  plugin   $PREFIX/share/gstreamer-1.0/plugins/libgstmlstream.dylib
  python   $py_msg
  configs  $PREFIX/share/mlstream/configs
Check:     gst-inspect-1.0 mlstream
MSG
[[ "$PREFIX" == "$HOME/.local" ]] || echo "           (first: export GST_PLUGIN_PATH=$PREFIX/share/gstreamer-1.0/plugins)"
echo "Model:     $PREFIX/share/mlstream/tools/export_yolo.sh yolov8n   (needs uv)"
