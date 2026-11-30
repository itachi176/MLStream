#!/usr/bin/env bash
# Measure aggregate decode throughput of N parallel mldec pipelines.
#
#   tools/bench_decode.sh [streams=8] [codec=h264|h265] [decoder=mldec|vtdec]
#                         [frames=600] [WxH=1920x1080]
#
# Generates a test clip once (cached in $TMPDIR/mlstream-bench), then runs N
# independent pipelines  filesrc ! qtdemux ! parse ! <decoder> ! fakesink
# (sync=false, i.e. as fast as possible) and reports total decoded fps.
#
# Use an existing clip instead (codec must match, frames = its frame count):
#   CLIP=samples/deepstream/sample_1080p_h264.mp4 tools/bench_decode.sh 8 h264 mldec 1443
set -euo pipefail

STREAMS=${1:-8}
CODEC=${2:-h264}
DECODER=${3:-mldec}
FRAMES=${4:-600}
SIZE=${5:-1920x1080}
W=${SIZE%x*}; H=${SIZE#*x}

ROOT=$(cd "$(dirname "$0")/.." && pwd)
export GST_PLUGIN_PATH="$ROOT/build/plugins/mlstream${GST_PLUGIN_PATH:+:$GST_PLUGIN_PATH}"

CACHE="${TMPDIR:-/tmp}/mlstream-bench"
mkdir -p "$CACHE"
CLIP="${CLIP:-$CACHE/${CODEC}_${W}x${H}_${FRAMES}.mp4}"

if [[ ! -f "$CLIP" ]]; then
  echo "generating $CLIP ..."
  gst-launch-1.0 -q videotestsrc num-buffers="$FRAMES" pattern=ball \
    ! "video/x-raw,width=$W,height=$H,framerate=30/1" \
    ! "vtenc_$CODEC" allow-frame-reordering=true realtime=false bitrate=8000 \
    ! "${CODEC}parse" ! mp4mux ! filesink location="$CLIP"
fi

echo "clip=$(basename "$CLIP") decoder=$DECODER codec=$CODEC streams=$STREAMS frames/stream=$FRAMES"

start=$(python3 -c 'import time; print(time.time())')
pids=()
for i in $(seq 1 "$STREAMS"); do
  gst-launch-1.0 -q filesrc location="$CLIP" ! qtdemux ! "${CODEC}parse" \
    ! "$DECODER" ! fakesink sync=false &
  pids+=($!)
done
fail=0
for p in "${pids[@]}"; do wait "$p" || fail=1; done
end=$(python3 -c 'import time; print(time.time())')

python3 - "$start" "$end" "$STREAMS" "$FRAMES" <<'PY'
import sys
s, e, n, f = float(sys.argv[1]), float(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4])
t = e - s
total = n * f
print(f"elapsed {t:.2f}s  total {total / t:.0f} fps  per-stream {f / t:.0f} fps"
      f"  ({'OK' if f / t >= 30 else 'BELOW'} realtime 30fps)")
PY
exit $fail
