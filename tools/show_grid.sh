#!/usr/bin/env bash
# 8 DeepStream sample clips -> batch -> (YOLO) -> 2x4 grid -> boxes -> screen.
# The MLStream equivalent of DeepStream's multi-stream demo.
#
#   tools/show_grid.sh [WxH=1280x720] [rows=2] [columns=4] [sink=osxvideosink]
#
# One stream per tile (rows x columns, max 16). The 9 sample clips are used
# first; extra tiles get random clips, e.g. 4x4 = 9 clips + 7 random repeats.
#
# Environment:
#   URIS="rtsp://a rtsp://b ..." use these sources (cameras, files, ...)
#                                instead of the sample clips
#   SHUFFLE=1                    random order for all tiles
#   SEED=n                       reproducible random choice
#   INTERVAL=n                   run the model on 1 batch out of n+1 (16
#                                streams need ~480 fps; INTERVAL=1 halves it)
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
    # queues: mux / inference / tiler+osd+display run in separate threads
    AI=(! queue max-size-buffers=4
        ! mlinfer config-file="$CONFIG" ${INTERVAL:+interval=$INTERVAL}
        ! queue max-size-buffers=4)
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

POOL=(sample_1080p_h264.mp4:h264 sample_720p.mp4:h264 sample_ride_bike.mov:h264
      sample_1080p_h265.mp4:h265 sample_walk.mov:h264 sample_qHD.mp4:h264
      sample_run.mov:h264 sample_office.mp4:h264 fisheye_dist.mp4:h264)

N=$((ROWS * COLS))
if (( N > 16 )); then
  echo "max 16 streams per batch; using 16 of the ${ROWS}x${COLS} tiles" >&2
  N=16
fi

uris=()
if [[ -n "${URIS:-}" ]]; then
  read -r -a uris <<< "$URIS"
  (( ${#uris[@]} < N )) && N=${#uris[@]}
else
  [[ -n "${SEED:-}" ]] && RANDOM=$SEED
  if [[ -n "${SHUFFLE:-}" ]]; then
    for ((i = ${#POOL[@]} - 1; i > 0; i--)); do
      j=$((RANDOM % (i + 1))); t=${POOL[i]}; POOL[i]=${POOL[j]}; POOL[j]=$t
    done
  fi
  for ((i = 0; i < N; i++)); do
    if (( i < ${#POOL[@]} )); then c=${POOL[i]}; else c=${POOL[RANDOM % ${#POOL[@]}]}; fi
    uris+=("file://$S/${c%%:*}")
  done
fi
for ((i = 0; i < N; i++)); do
  printf 'src %-2d -> %s\n' "$i" "${uris[i]}" >&2
done

args=(mlstreammux name=m batch-size=$N width=1280 height=720
      "${AI[@]}"
      ! mltiler rows="$ROWS" columns="$COLS" width="$W" height="$H"
      "${OSD[@]}"
      ! mldownload ! videoconvert ! "${OUT[@]}")
for ((i = 0; i < N; i++)); do
  # mlurisrcbin: any URI -> decoded frames; RTSP reconnects by itself
  args+=(mlurisrcbin uri="${uris[i]}" ! queue ! "m.sink_$i")
done

exec gst-launch-1.0 "${args[@]}"
