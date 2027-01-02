#!/usr/bin/env bash
# mlstream-flow: messages and exit codes, rows, a recording, Ctrl+C. What
# flows do is in test_flow.c. Nodes without models only.
#
#   tests/test_mlstream_flow.sh <mlstream-flow>
set -euo pipefail

APP=$1
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
fails=0

ok()   { echo "ok - $1"; }
fail() { echo "not ok - $1"; fails=$((fails + 1)); }
check() { if eval "$2"; then ok "$1"; else fail "$1"; cat "$TMP/err"; fi; }
run() {   # exit code in $code, output in $TMP/out and $TMP/err
  code=0
  "$APP" "$@" > "$TMP/out" 2> "$TMP/err" || code=$?
}

gst-launch-1.0 -q videotestsrc num-buffers=60 ! \
  video/x-raw,width=320,height=240,framerate=30/1 ! \
  vtenc_h264 realtime=false ! h264parse ! \
  mp4mux ! filesink location="$TMP/my clip.mp4"

flow() {   # at the end, more nodes, more wires
  cat <<JSON
{"version": 1, "nodes": [
  {"id": "cam", "type": "source",
   "set": {"v": ["my clip.mp4"], "end": "$1", "size": "720p"}},
  {"id": "any", "type": "if"},
  {"id": "screen", "type": "show"}$2],
 "wires": [["cam", "any"], ["any:yes", "screen"]$3], "ui": {}}
JSON
}
flow stop "" "" > "$TMP/flow.json"
flow loop "" "" > "$TMP/loop.json"
flow stop ', {"id": "t", "type": "track", "set": {"age": -1}}' \
  ', ["cam", "t"]' > "$TMP/bad.json"

run "$TMP/flow.json" --check
check "check" '[[ $code == 0 ]] && grep -qx ok "$TMP/err"'
run "$TMP/bad.json" --check
check "check: setting" \
  '[[ $code == 1 ]] && grep -q "error: t: age: .*\[bad-setting\]" "$TMP/err"'
check "check: needs" 'grep -q "error: t: .*\[needs-things\]" "$TMP/err"'
check "check: warning" 'grep -q "warning: t: .*\[no-effect\]" "$TMP/err"'
run "$TMP/bad.json" --no-window
check "bad flow does not run" '[[ $code == 1 && ! -s "$TMP/out" ]]'
run "$TMP/none.json"
check "no file" '[[ $code == 1 ]] && grep -q none.json "$TMP/err"'
run
check "no argument" '[[ $code == 2 ]]'
run --catalog
check "catalog" '[[ $code == 0 ]] && grep -q "\"type\":\"detect\"" "$TMP/out"'
# every kind of issue is made to happen by some test
codes=$(grep -o '"code":"[a-z-]*"' "$TMP/out" | cut -d'"' -f4)
missing=""
for c in $codes; do
  grep -q "[:\"[]$c[]\" \\]" "${BASH_SOURCE%/*}"/test_flow.c "$0" || missing+=" $c"
done
check "a test for each issue ($(wc -w <<< "$codes") codes)$missing" \
  '[[ -n $codes && -z $missing ]]'

run "$TMP/flow.json" --no-window --rows
check "rows of all nodes" \
  '[[ $code == 0 && $(grep -c "\"node\":\"cam\"" "$TMP/out") == 60 &&
     $(grep -c "\"node\":\"any\".*\"port\":\"yes\"" "$TMP/out") == 60 ]]'
check "done" 'grep -qx done "$TMP/err"'
run "$TMP/flow.json" --rows=any --test 0.5-1
check "test of a part" '[[ $code == 0 && $(wc -l < "$TMP/out") -eq 15 ]]'
flow stop ', {"id": "cut", "type": "crop", "set": {"of": "area",
  "at": {"*": [[0.75, 0.5], [0.25, 0.1]]}}}' ', ["cam", "cut"]' \
  > "$TMP/cut.json"
run "$TMP/cut.json" --rows=cut --test 0-0.1
check "where Crop cuts" 'grep -q "\"cut\":\[\[80,24,160,96\]\]" "$TMP/out"'
run "$TMP/flow.json" --test 5-1
check "bad range" '[[ $code == 2 ]]'
run "$TMP/flow.json" --test 5-6
check "behind the end" \
  '[[ $code == 1 && $(grep -c "ends after 2.0 s" "$TMP/err") == 1 ]]'

run "$TMP/loop.json" --record "$TMP/out.mp4"
check "record" '[[ $code == 0 ]]'
n=$(gst-launch-1.0 -v filesrc location="$TMP/out.mp4" ! qtdemux ! h264parse ! \
  fakesink silent=false 2>/dev/null | grep -c "chain   \*\*\*" || true)
check "recorded once, 60 images ($n)" '[[ $n == 60 ]]'

# the same pipeline without us
run "$TMP/flow.json" --describe --no-window
check "describe" '[[ $code == 0 ]] && eval "$(cat "$TMP/out")" > "$TMP/err" 2>&1'

"$APP" "$TMP/loop.json" --no-window > "$TMP/out" 2> "$TMP/err" & pid=$!
sleep 3
kill -INT $pid
code=0; wait $pid || code=$?
check "Ctrl+C" '[[ $code == 0 ]] && grep -qx stopped "$TMP/err"'

# what was saved is there after Ctrl+C, with a whole last line
flow loop ', {"id": "csv", "type": "save", "set": {"file": "all.csv"}}' \
  ', ["cam", "csv"]' > "$TMP/save.json"
"$APP" "$TMP/save.json" --no-window > "$TMP/out" 2> "$TMP/err" & pid=$!
sleep 3
kill -INT $pid
code=0; wait $pid || code=$?
check "save, Ctrl+C" '[[ $code == 0 && $(wc -l < "$TMP/all.csv") -gt 60 &&
  $(awk -F, "{print NF}" "$TMP/all.csv" | sort -u) == 11 ]]'

# a full disk: a volume of 1 MB, filled up
if hdiutil create -quiet -size 1m -fs HFS+ -volname mlfull "$TMP/full.dmg" \
    2> /dev/null && mkdir "$TMP/full" && hdiutil attach -quiet -nobrowse \
    -mountpoint "$TMP/full" "$TMP/full.dmg" 2> /dev/null; then
  dd if=/dev/zero of="$TMP/full/big" bs=4k > /dev/null 2>&1 || true
  flow loop ', {"id": "csv", "type": "save", "set": {"file": "full/a.csv"}}' \
    ', ["cam", "csv"]' > "$TMP/full.json"
  run "$TMP/full.json" --no-window
  hdiutil detach -quiet -force "$TMP/full"
  check "disk full" \
    '[[ $code == 1 ]] && grep -q "error: csv: .*\[disk-full\]" "$TMP/err"'
else
  echo "skipped: disk full (no small volume)"
fi

flow stop ', {"id": "py", "type": "python"}' ', ["cam", "py"]' > "$TMP/py.json"
MLSTREAM_PYTHON=/no/python run "$TMP/py.json" --check
check "no python" \
  '[[ $code == 1 ]] && grep -q "error: py: .*\[python-missing\]" "$TMP/err"'

if command -v python3 > /dev/null; then
  flow stop ', {"id": "py", "type": "python",
    "set": {"code": "def run(rows, values):\n    return [1]\n"}}' \
    ', ["cam", "py"]' > "$TMP/py.json"
  run "$TMP/py.json" --no-window
  check "python: error" \
    '[[ $code == 1 ]] && grep -q "error: py: .*must return rows" "$TMP/err"'
fi

exit $((fails > 0))
