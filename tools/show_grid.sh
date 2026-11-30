#!/usr/bin/env bash
# 8 DeepStream sample clips -> batch -> (YOLO) -> 2x4 grid -> boxes -> screen.
# The MLStream equivalent of DeepStream's multi-stream demo.
#
#   tools/show_grid.sh [WxH=1280x720] [rows=2] [columns=4] [sink=osxvideosink]
#
# Environment:
#   CONFIG=configs/yolov8n.ini   model config (AI is on when the model exists)
#   NOAI=1                       grid only, no inference/OSD
#   SNAPSHOT_DIR=dir             write one PNG per second instead of a window
#                                (played in real time, so FPS reads ~30)
#
# osxvideosink opens a window of exactly WxH points; on a MacBook (Retina,
# ~1280x832 or 1470x956 points) 1920x1080 does not fit, hence the default.
# Use sink=glimagesink for a window you can resize freely. The sink may carry
# properties; "osxvideosink sync=false" runs as fast as possible instead of
# at the clips' frame rate (the FPS overlay then shows real throughput).
set -euo pipefail

SIZE=${1:-1280x720}
ROWS=${2:-2}
COLS=${3:-4}
SINK=${4:-osxvideosink}
W=${SIZE%x*}; H=${SIZE#*x}

ROOT=$(cd "$(dirname "$0")/.." && pwd)
export GST_PLUGIN_PATH="$ROOT/build/plugins/mlstream${GST_PLUGIN_PATH:+:$GST_PLUGIN_PATH}"
S="$ROOT/samples/deepstream"
[[ -f "$S/sample_1080p_h264.mp4" ]] || {
  echo "missing samples (run tools/fetch_deepstream_samples.sh)" >&2; exit 1; }

CONFIG=${CONFIG:-$ROOT/configs/yolov8n.ini}
AI=()
if [[ -z "${NOAI:-}" ]]; then
  if [[ -d "$ROOT/models/yolov8n.mlpackage" || "$CONFIG" != "$ROOT/configs/yolov8n.ini" ]]; then
    AI=(! mlinfer config-file="$CONFIG")
  else
    echo "no model (run tools/export_yolo.sh) -> grid only" >&2
  fi
fi

# Boxes (when AI is on) + per-source FPS in each tile's top-left corner.
OSD=(! mlosd display-fps=true)

if [[ -n "${SNAPSHOT_DIR:-}" ]]; then
  mkdir -p "$SNAPSHOT_DIR"
  OUT=(videorate drop-only=true max-rate=1 ! pngenc
       ! multifilesink sync=true location="$SNAPSHOT_DIR/grid_%03d.png")
else
  # the sink may carry properties: "osxvideosink sync=false"
  read -r -a OUT <<< "$SINK"
fi

clips=(sample_1080p_h264.mp4:h264 sample_720p.mp4:h264 sample_ride_bike.mov:h264
       sample_1080p_h265.mp4:h265 sample_walk.mov:h264 sample_qHD.mp4:h264
       sample_run.mov:h264 sample_office.mp4:h264)

args=(mlstreammux name=m batch-size=8 width=1280 height=720
      "${AI[@]}"
      ! mltiler rows="$ROWS" columns="$COLS" width="$W" height="$H"
      "${OSD[@]}"
      ! mldownload ! videoconvert ! "${OUT[@]}")
i=0
for c in "${clips[@]}"; do
  args+=(filesrc location="$S/${c%%:*}" ! qtdemux ! "${c##*:}parse" ! mldec
         ! queue ! "m.sink_$i")
  i=$((i + 1))
done

exec gst-launch-1.0 "${args[@]}"
