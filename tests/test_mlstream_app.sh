#!/usr/bin/env bash
# mlstream-app: config parsing, errors, and real runs (fakesink, file sink,
# Ctrl+C on a recording). Inference is used when the model exists.
#
#   tests/test_mlstream_app.sh <mlstream-app>
set -euo pipefail

APP=$1
ROOT=${MLSTREAM_ROOT:?}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
fails=0

ok()   { echo "ok - $1"; }
fail() { echo "not ok - $1"; fails=$((fails + 1)); }
expect_fail() {   # name, expected message, config text
  printf '%s\n' "$3" > "$TMP/bad.ini"
  if out=$("$APP" -c "$TMP/bad.ini" --dry-run 2>&1); then
    fail "$1 (should fail)"
  elif grep -q -- "$2" <<< "$out"; then ok "$1"
  else fail "$1: got '$out'"; fi
}

# 2 s test clip (H.264, B-frames)
gst-launch-1.0 -q videotestsrc num-buffers=60 ! \
  video/x-raw,width=320,height=240,framerate=30/1 ! \
  vtenc_h264 realtime=false allow-frame-reordering=true ! h264parse ! \
  mp4mux ! filesink location="$TMP/clip.mp4"

GIE=""
if [[ -d "$ROOT/models/yolov8n.mlpackage" ]]; then
  GIE="[primary-gie]
config-file=$ROOT/configs/yolov8n.ini"
fi

# ---- errors -----------------------------------------------------------------
expect_fail "no source" "no enabled \[sourceN\]" "[sink0]
type=fakesink"
expect_fail "no sink" "no enabled \[sinkN\]" "[source0]
uri=clip.mp4"
expect_fail "bad sink type" "type=hdmi" "[source0]
uri=clip.mp4
[sink0]
type=hdmi"
expect_fail "file sink without output" "needs output-file" "[source0]
uri=clip.mp4
[sink0]
type=file"
expect_fail "too many sources" "at most 16" "[source0]
uri=clip.mp4
num-sources=17
[sink0]
type=fakesink"
expect_fail "display without tiler" "needs \[tiled-display\]" "[source0]
uri=clip.mp4
[tiled-display]
enable=0
[sink0]
type=display"
expect_fail "missing gie config" "not found" "[source0]
uri=clip.mp4
[primary-gie]
config-file=nope.ini
[sink0]
type=fakesink"

# ---- dry run: paths, num-sources, defaults, disabled groups, warnings -------
cat > "$TMP/dry.ini" <<EOF
[source0]
uri=clip.mp4
num-sources=3
reconnect-interval=2
gpu-id=0
[source1]
enable=0
uri=rtsp://nowhere/x
[streammux]
width=640
[sink0]
type=fakesink
EOF
out=$("$APP" -c "$TMP/dry.ini" --dry-run 2>&1)
if grep -q "batch-size=3" <<< "$out" &&
   grep -q "mux.sink_2" <<< "$out" && ! grep -q "mux.sink_3" <<< "$out" &&
   grep -q "uri=\"file://$TMP/clip.mp4\"" <<< "$out" &&
   grep -q 'width="640" height=1080' <<< "$out" &&
   grep -q "warning: \[source0\] gpu-id" <<< "$out" &&
   ! grep -q nowhere <<< "$out"; then ok "dry run"
else fail "dry run: $out"; fi

# ---- [tracker] goes after inference, keys become properties --------------
cat > "$TMP/trk.ini" <<EOF
[source0]
uri=clip.mp4
[tracker]
algorithm=sort
max-age=45
class-agnostic=1
[sink0]
type=fakesink
EOF
out=$("$APP" -c "$TMP/trk.ini" --dry-run 2>&1)
if grep -q 'mltracker name=tracker algorithm="sort" max-age="45" class-agnostic="1"' <<< "$out" &&
   grep -q "warning: \[tracker\] without \[primary-gie\]" <<< "$out"; then
  ok "tracker group"
else fail "tracker group: $out"; fi
sed -i '' 's/algorithm=sort/algorithm=deepsort/' "$TMP/trk.ini"
if out=$("$APP" -c "$TMP/trk.ini" --dry-run 2>&1); then
  fail "bad tracker algorithm accepted"
elif grep -q "algorithm=deepsort: expected bytetrack, sort or iou" <<< "$out"; then
  ok "bad tracker algorithm"
else fail "bad tracker algorithm: $out"; fi

# ---- [secondary-gieN] after the tracker, in order -----------------------------
touch "$TMP/p.ini" "$TMP/s1.ini" "$TMP/s0.ini"
cat > "$TMP/sgie.ini" <<EOF
[source0]
uri=clip.mp4
[primary-gie]
config-file=p.ini
[tracker]
[secondary-gie1]
config-file=s1.ini
[secondary-gie0]
config-file=s0.ini
operate-on-gie-id=1
[sink0]
type=fakesink
EOF
out=$("$APP" -c "$TMP/sgie.ini" --dry-run 2>&1)
if grep -q 'mltracker name=tracker ! mlinfer name=sgie0 config-file="[^"]*/s0.ini" ! mlinfer name=sgie1 config-file="[^"]*/s1.ini" ! queue' <<< "$out" &&
   grep -q "\[secondary-gie0\] operate-on-gie-id: unknown key" <<< "$out"; then
  ok "secondary-gie groups"
else fail "secondary-gie groups: $out"; fi
sed -i '' 's/^config-file=s1.ini$//' "$TMP/sgie.ini"
if out=$("$APP" -c "$TMP/sgie.ini" --dry-run 2>&1); then
  fail "secondary-gie without config-file accepted"
elif grep -q "\[secondary-gie1\] needs config-file" <<< "$out"; then
  ok "secondary-gie without config-file"
else fail "secondary-gie without config-file: $out"; fi

# ---- run to EOS: 2 sources, fakesink + file through a tee -------------------
cat > "$TMP/run.ini" <<EOF
[application]
perf-measurement-interval-sec=1
[source0]
uri=clip.mp4
num-sources=2
$GIE
[osd]
display-fps=1
[sink0]
type=fakesink
[sink1]
type=file
output-file=$TMP/out.mp4
EOF
if out=$("$APP" -c "$TMP/run.ini" 2>&1) && grep -q "end of stream" <<< "$out" &&
   grep -q "^\*\*PERF (total):" <<< "$out" && [[ -s "$TMP/out.mp4" ]]; then
  ok "run to EOS (fakesink + file)"
else fail "run to EOS: $out"; fi

# ---- Ctrl+C finalises the recording -----------------------------------------
cat > "$TMP/live.ini" <<EOF
[source0]
uri=clip.mp4
[sink0]
type=file
sync=1
output-file=$TMP/live.mp4
EOF
"$APP" -c "$TMP/live.ini" > "$TMP/live.log" 2>&1 &
pid=$!
# the file appears once the pipeline is starting (Ctrl+C handler installed)
for _ in $(seq 100); do [[ -e "$TMP/live.mp4" ]] && break; sleep 0.1; done
sleep 0.5
kill -INT "$pid"
# (no "| grep -q": with pipefail the writer's SIGPIPE would fail the test)
if wait "$pid" && info=$(gst-discoverer-1.0 "$TMP/live.mp4" 2>/dev/null) &&
   grep -q Duration <<< "$info"; then
  ok "Ctrl+C finalises the file"
else fail "Ctrl+C: $(cat "$TMP/live.log")"; fi

# ---- type=rtsp: a client receives the encoded result ------------------------
PORT=$((20000 + RANDOM % 20000))
cat > "$TMP/rtsp.ini" <<EOF
[source0]
uri=clip.mp4
num-sources=2
[sink0]
type=rtsp
rtsp-port=$PORT
udp-port=$((PORT + 1))
rtsp-path=out
EOF
"$APP" -c "$TMP/rtsp.ini" > "$TMP/rtsp.log" 2>&1 &
pid=$!
for _ in $(seq 50); do grep -q "RTSP output" "$TMP/rtsp.log" && break; sleep 0.1; done
info=$(gst-discoverer-1.0 -t 10 "rtsp://127.0.0.1:$PORT/out" 2>&1 || true)
kill -INT "$pid" 2>/dev/null || true
wait "$pid" || true
if grep -q "H.264" <<< "$info" && grep -q "Width: 1280" <<< "$info" &&
   grep -q "rtsp://127.0.0.1:$PORT/out" "$TMP/rtsp.log"; then
  ok "rtsp output"
else fail "rtsp output: $info $(cat "$TMP/rtsp.log")"; fi

expect_fail "two rtsp sinks on one udp port" "already used" "[source0]
uri=clip.mp4
[sink0]
type=rtsp
udp-port=6000
[sink1]
type=rtsp
rtsp-path=b
udp-port=6000"

[[ $fails == 0 ]] || { echo "$fails failed"; exit 1; }
