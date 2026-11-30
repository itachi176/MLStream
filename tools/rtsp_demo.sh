#!/usr/bin/env bash
# 8 fake RTSP cameras (the DeepStream sample clips served by
# rtsp-test-server) -> the full demo grid (YOLOv8n + boxes + FPS).
#
#   tools/rtsp_demo.sh [WxH=1280x720] [rows=2] [columns=4] [sink]
#
# Clips end after 5-48 s; mlurisrcbin then reconnects and the camera
# "restarts" -- this exercises reconnection continuously.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
S="$ROOT/samples/deepstream"
PORT=${PORT:-8554}
clips=(sample_1080p_h264.mp4 sample_720p.mp4 sample_ride_bike.mov
       sample_1080p_h265.mp4 sample_walk.mov sample_qHD.mp4 sample_run.mov
       sample_office.mp4)

files=()
for c in "${clips[@]}"; do files+=("$S/$c"); done
"$ROOT/build/tools/rtsp-test-server" --port "$PORT" "${files[@]}" &
SERVER=$!
trap 'kill $SERVER 2>/dev/null' EXIT
sleep 1.5

uris=""
for i in "${!clips[@]}"; do uris+="rtsp://127.0.0.1:$PORT/cam$i "; done
URIS="$uris" "$ROOT/tools/show_grid.sh" "$@"
