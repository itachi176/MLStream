#!/usr/bin/env bash
# Throughput of N decoded streams batched by mlstreammux.
#
#   tools/bench_mux.sh [streams=8] [WxH=1280x720] [clip] [codec=h264]
#
#   N x (filesrc ! qtdemux ! parse ! mldec ! queue) -> mlstreammux
#     batch-size=N width=W height=H ! fakesink sync=false
#
# Output size equal to the clip size = zero-copy pass-through; any other size
# = hardware scaling (VTPixelTransferSession) of every frame.
#
# TAIL="..." inserts elements between the mux and fakesink, e.g.
#   TAIL="mltiler rows=2 columns=4 width=1920 height=1080" tools/bench_mux.sh 8
set -euo pipefail

STREAMS=${1:-8}
SIZE=${2:-1280x720}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
CLIP=${3:-$ROOT/samples/deepstream/sample_1080p_h264.mp4}
CODEC=${4:-h264}
W=${SIZE%x*}; H=${SIZE#*x}

export GST_PLUGIN_PATH="$ROOT/build/plugins/mlstream${GST_PLUGIN_PATH:+:$GST_PLUGIN_PATH}"
[[ -f "$CLIP" ]] || { echo "missing $CLIP (run tools/fetch_deepstream_samples.sh)" >&2; exit 1; }

desc="mlstreammux name=m batch-size=$STREAMS width=$W height=$H ! ${TAIL:+$TAIL ! }fakesink sync=false"
for i in $(seq 0 $((STREAMS - 1))); do
  desc+=" filesrc location=$CLIP ! qtdemux ! ${CODEC}parse ! mldec ! queue ! m.sink_$i"
done

FRAMES=$(gst-launch-1.0 -v filesrc location="$CLIP" ! qtdemux ! identity silent=false \
  ! fakesink 2>&1 | grep -c chain)

echo "clip=$(basename "$CLIP") streams=$STREAMS out=${W}x${H} frames/stream=$FRAMES${TAIL:+ tail=[$TAIL]}"
start=$(python3 -c 'import time; print(time.time())')
# shellcheck disable=SC2086
gst-launch-1.0 -q $desc
end=$(python3 -c 'import time; print(time.time())')

python3 - "$start" "$end" "$STREAMS" "$FRAMES" <<'PY'
import sys
s, e, n, f = float(sys.argv[1]), float(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4])
t = e - s
print(f"elapsed {t:.2f}s  {f / t:.0f} batches/s  {n * f / t:.0f} frames/s"
      f"  ({f / t / 30:.1f}x realtime @30fps)")
PY
