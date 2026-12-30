#!/usr/bin/env bash
# mlstream-app: config parsing, errors, and real runs (fakesink, file sink,
# Ctrl+C on a recording). Inference is used when the model exists.
#
#   tests/test_mlstream_app.sh <mlstream-app>
set -euo pipefail

APP=$1
ROOT=${MLSTREAM_ROOT:?}
: "${RTSP_TEST_SERVER:?}"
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

# ---- values that cannot be read: an error, not 0 or the default --------------
bad_value() {   # name, expected message, group, key=value
  local app="[application]" src="[source0]" sink="[sink0]"
  case $3 in
    application) app+=$'\n'$4 ;;
    source0) src+=$'\n'$4 ;;
    sink0) sink+=$'\n'$4 ;;
  esac
  expect_fail "$1" "$2" "$app
$src
uri=clip.mp4
$sink
type=file
output-file=$TMP/never.mp4"
}
bad_value "bad number" "\[sink0\] bitrate=4M: expected a whole number" \
  sink0 "bitrate=4M"
bad_value "comment after a number" \
  "num-sources=2 ; two: expected a whole number (a comment needs a line" \
  source0 "num-sources=2 ; two"
bad_value "spaces in a number" "bitrate=4 000 000: expected a whole number" \
  sink0 "bitrate=4 000 000"
bad_value "bad flag" "\[sink0\] sync=ture: expected 0 or 1" sink0 "sync=ture"
bad_value "bad enable" "\[source0\] enable=on: expected 0 or 1" \
  source0 "enable=on"
bad_value "bad application value" \
  "perf-measurement-interval-sec=5s: expected a whole number" \
  application "perf-measurement-interval-sec=5s"

# flags: 0, 1, deepstream-app's 2, true, false, yes, no
for v in 0:0 1:1 2:1 true:1 FALSE:0 yes:1 no:0; do
  printf '%s\n' "[source0]" uri=clip.mp4 "[sink0]" type=fakesink \
    "sync=${v%:*}" > "$TMP/flag.ini"
  want=$([[ ${v#*:} == 1 ]] && echo true || echo false)
  out=$("$APP" -c "$TMP/flag.ini" --dry-run 2>&1) || true
  grep -q "fakesink sync=$want " <<< "$out" || fail "sync=${v%:*}: $out"
done
ok "flags"

# ones that go straight to an element: it refuses them
printf '%s\n' "[source0]" uri=clip.mp4 "latency=200 ; ms" "[sink0]" \
  type=fakesink > "$TMP/prop.ini"
if out=$("$APP" -c "$TMP/prop.ini" 2>&1); then fail "latency=200 ; ms accepted"
elif grep -q 'could not set property "latency"' <<< "$out"; then
  ok "bad element property"
else fail "bad element property: $out"; fi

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

# ---- passwords in the addresses are not printed ------------------------------
PORT=$((20000 + RANDOM % 20000))
"$RTSP_TEST_SERVER" --port $PORT --login admin:S3cr3tPw test \
  > "$TMP/srv.log" 2>&1 &
srv=$!
for _ in $(seq 100); do grep -q ready "$TMP/srv.log" && break; sleep 0.1; done
cat > "$TMP/pw.ini" <<EOF
[source0]
uri=rtsp://admin:S3cr3tPw@127.0.0.1:$PORT/cam0
reconnect-interval=1
reconnect-attempts=1
data-timeout=2
[application]
perf-measurement-interval-sec=1
[sink0]
type=fakesink
EOF
GST_DEBUG=3 "$APP" -c "$TMP/pw.ini" > "$TMP/pw.log" 2>&1 &
pid=$!
for _ in $(seq 100); do
  grep -q "PERF:.*[1-9].* fps" "$TMP/pw.log" && break; sleep 0.1
done
kill -KILL $srv
wait $srv 2>/dev/null || true
if wait "$pid"; then fail "the camera is gone for good, but no error"; fi
shown="rtsp://admin:\*\*\*@127.0.0.1:$PORT/cam0"
if grep -q "src0  $shown" "$TMP/pw.log" &&
   grep -q "reconnecting (attempt 1): $shown" "$TMP/pw.log" &&
   grep -q "$shown: giving up" "$TMP/pw.log" &&
   ! grep -q S3cr3tPw "$TMP/pw.log"; then
  ok "passwords hidden"
else fail "passwords hidden: $(cat "$TMP/pw.log")"; fi
# --dry-run prints a command to run: complete, with a note
if "$APP" -c "$TMP/pw.ini" --dry-run > "$TMP/dry.out" 2> "$TMP/dry.err" &&
   grep -q S3cr3tPw "$TMP/dry.out" &&
   grep -q "contains passwords" "$TMP/dry.err"; then
  ok "dry run with a password"
else fail "dry run with a password: $(cat "$TMP/dry.out" "$TMP/dry.err")"; fi
# a line that is no key=value is quoted in the error
echo "rtsp://admin:S3cr3tPw@10.0.0.5/ch1" > "$TMP/line.ini"
if out=$("$APP" -c "$TMP/line.ini" 2>&1); then fail "bad line accepted"
elif grep -q S3cr3tPw <<< "$out"; then fail "password in: $out"
else ok "password in a bad line"; fi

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
