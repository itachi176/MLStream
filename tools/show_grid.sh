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
#   RECORD=demo.mp4|demo.gif     record the grid instead of a window, in real
#   DURATION=12                  time, for DURATION seconds; .gif: 10 fps,
#   GIF_WIDTH=960                GIF_WIDTH px wide, from GIF_START s (FPS
#   GIF_START=2 GIF_LENGTH=      overlay needs ~1 s) for GIF_LENGTH s
#   SYNC=0                       record as fast as possible: the FPS overlay
#                                shows real throughput (times are content time)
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

if [[ -n "${RECORD:-}" ]]; then
  MP4="$RECORD"
  [[ "$RECORD" == *.gif ]] && MP4="${RECORD%.gif}.tmp.mp4"
  OUT=(videoconvert ! video/x-raw,format=NV12
       ! vtenc_h264 realtime=true allow-frame-reordering=false bitrate=12000
       ! h264parse ! mp4mux ! filesink sync="$([[ "${SYNC:-1}" == 0 ]] && echo false || echo true)"
       location="$MP4")
elif [[ -n "${SNAPSHOT_DIR:-}" ]]; then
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
for ((i = 0; i < N; i++)); do   # without the password: rtsp://user:***@...
  printf 'src %-2d -> %s\n' "$i" "$(sed -E -e 's#(://[^/@:]*):[^/]*@#\1:***@#' \
    -e 's#([?&;_](pass(word|wd)?|pwd|psw|token)=)[^&;?]*#\1***#g' \
    <<< "${uris[i]}")" >&2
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

if [[ -z "${RECORD:-}" ]]; then
  exec gst-launch-1.0 "${args[@]}"
fi

# Record for DURATION seconds, then EOS (-e) so the MP4 is finalised.
gst-launch-1.0 -e "${args[@]}" >/dev/null &
PID=$!
sleep "${DURATION:-12}"
kill -INT "$PID" 2>/dev/null || true
wait "$PID" || true
if [[ "$RECORD" == *.gif ]]; then
  W=${GIF_WIDTH:-960}
  ffmpeg -loglevel error -y -ss "${GIF_START:-2}" ${GIF_LENGTH:+-t "$GIF_LENGTH"} -i "$MP4" -vf \
    "fps=10,scale=$W:-1:flags=lanczos,split[a][b];[a]palettegen=max_colors=128:stats_mode=diff[p];[b][p]paletteuse=dither=bayer:bayer_scale=4:diff_mode=rectangle" \
    "$RECORD"
  rm -f "$MP4"
fi
echo "recorded $RECORD ($(du -h "$RECORD" | cut -f1))"
