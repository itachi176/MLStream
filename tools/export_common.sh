# For the other export scripts: where things are, and Python with the packages
# that all of them need. Not to be run on its own.
#
# In this repository models go to models/ and the Python tools to .venv-export/
# (both git-ignored). Inside of an app nothing may change, or macOS does not
# start it any more: then both go to ~/Library/Application Support/MLStream,
# where flows look for models too (MLSTREAM_MODEL_PATH).
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
case $ROOT in
  *.app/Contents/Resources) PLACE="$HOME/Library/Application Support/MLStream" ;;
  *) PLACE=$ROOT ;;
esac
VENV="$PLACE/.venv-export"
OUT="$PLACE/models"
mkdir -p "$OUT"
command -v uv >/dev/null || {
  echo "uv is needed, it brings the right Python: brew install uv" >&2
  exit 1
}
if [[ ! -x "$VENV/bin/python" ]]; then    # --clear: it was stopped half way
  uv venv --clear --python 3.12 "$VENV"
fi
packages() {    # uv takes "a b.txt" for two files, so: no folder in its name
  (cd "$ROOT/tools" && uv pip install --python "$VENV/bin/python" -q \
    --constraints export_versions.txt "$@")
}
packages ultralytics coremltools
