#!/usr/bin/env bash
# End-to-end throughput of the full analytics pipeline on N copies of a clip:
#
#   N x (filesrc ! demux ! parse ! mldec ! queue) -> mlstreammux WxH
#     -> mlinfer -> mltiler (grid) -> mlosd -> fakesink (sync=false)
#
#   tools/bench_pipeline.sh [streams=8] [mux WxH=1920x1080] [clip] [codec]
#
# Environment: CONFIG (model config), QUEUES=0 to run all stages in one
# thread (no queue between mux / infer / tiler+osd), MUXSCALE for reference.
set -euo pipefail

STREAMS=${1:-8}
SIZE=${2:-1920x1080}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
CLIP=${3:-$ROOT/samples/deepstream/sample_ride_bike.mov}
CODEC=${4:-h264}
CONFIG=${CONFIG:-$ROOT/configs/yolov8n.ini}
W=${SIZE%x*}; H=${SIZE#*x}
Q="! queue max-size-buffers=4"
[[ "${QUEUES:-1}" == 0 ]] && Q=""

export GST_PLUGIN_PATH="$ROOT/build/plugins/mlstream${GST_PLUGIN_PATH:+:$GST_PLUGIN_PATH}"
ROWS=$(( (STREAMS + 3) / 4 ))
desc="mlstreammux name=m batch-size=$STREAMS width=$W height=$H $Q
  ! mlinfer config-file=$CONFIG $Q
  ! mltiler rows=$ROWS columns=4 width=1920 height=1080 ! mlosd display-fps=true
  ! fakesink sync=false"
for i in $(seq 0 $((STREAMS - 1))); do
  desc+=" filesrc location=$CLIP ! qtdemux ! ${CODEC}parse ! mldec ! queue ! m.sink_$i"
done
FRAMES=$(gst-launch-1.0 -v filesrc location="$CLIP" ! qtdemux ! identity silent=false \
  ! fakesink 2>&1 | grep -c chain)

start=$(python3 -c 'import time; print(time.time())')
# shellcheck disable=SC2086
gst-launch-1.0 -q $desc
end=$(python3 -c 'import time; print(time.time())')
python3 - "$start" "$end" "$STREAMS" "$FRAMES" "$SIZE" "${QUEUES:-1}" <<'PY'
import sys
s, e, n, f, size, q = float(sys.argv[1]), float(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4]), sys.argv[5], sys.argv[6]
t = e - s
print(f"streams={n} mux={size} queues={q}: {n * f / t:.0f} frames/s total, "
      f"{f / t:.1f} fps/stream ({t:.2f}s)")
PY
