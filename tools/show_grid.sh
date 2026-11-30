#!/usr/bin/env bash
# Show the 8 DeepStream sample clips in a grid on screen (skeleton demo).
#
#   tools/show_grid.sh [WxH=1280x720] [rows=2] [columns=4] [sink=osxvideosink]
#
# osxvideosink opens a window of exactly WxH points; on a MacBook (Retina,
# ~1280x832 or 1470x956 points) 1920x1080 does not fit, hence the default.
# Use sink=glimagesink for a window you can resize freely.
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

clips=(sample_1080p_h264.mp4:h264 sample_720p.mp4:h264 sample_ride_bike.mov:h264
       sample_1080p_h265.mp4:h265 sample_walk.mov:h264 sample_qHD.mp4:h264
       sample_run.mov:h264 sample_office.mp4:h264)

args=(mlstreammux name=m batch-size=8 width=1280 height=720
      ! mltiler rows="$ROWS" columns="$COLS" width="$W" height="$H"
      ! mldownload ! videoconvert ! "$SINK")
i=0
for c in "${clips[@]}"; do
  args+=(filesrc location="$S/${c%%:*}" ! qtdemux ! "${c##*:}parse" ! mldec
         ! queue ! "m.sink_$i")
  i=$((i + 1))
done

exec gst-launch-1.0 "${args[@]}"
