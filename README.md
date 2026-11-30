# MLStream

DeepStream-style video analytics SDK for macOS: GStreamer + VideoToolbox +
Core ML. See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## Build

```sh
brew install gstreamer meson ninja
meson setup build
ninja -C build
meson test -C build --print-errorlogs
```

## Try it

```sh
export GST_PLUGIN_PATH=$PWD/build/plugins/mlstream
gst-inspect-1.0 mlstream

# DeepStream's own sample videos -> samples/deepstream/ (~600 MB, git-ignored)
tools/fetch_deepstream_samples.sh

# decode (zero-copy) and view through the debug download element
gst-launch-1.0 filesrc location=samples/deepstream/sample_1080p_h264.mp4 \
  ! qtdemux ! h264parse ! mldec ! mldownload ! videoconvert ! osxvideosink

# 4 different clips -> one 1280x720 batch of 4 per buffer
S=samples/deepstream
gst-launch-1.0 mlstreammux name=m batch-size=4 width=1280 height=720 ! fakesink \
  filesrc location=$S/sample_1080p_h264.mp4 ! qtdemux ! h264parse ! mldec ! queue ! m.sink_0 \
  filesrc location=$S/sample_720p.mp4      ! qtdemux ! h264parse ! mldec ! queue ! m.sink_1 \
  filesrc location=$S/sample_ride_bike.mov ! qtdemux ! h264parse ! mldec ! queue ! m.sink_2 \
  filesrc location=$S/sample_1080p_h265.mp4 ! qtdemux ! h265parse ! mldec ! queue ! m.sink_3

# DeepStream-style demo: 8 clips -> YOLOv8n -> 2x4 grid with boxes + per-stream FPS
tools/show_grid.sh                             # 1280x720 window, fits a MacBook screen
tools/show_grid.sh 1920x1080 2 4 glimagesink   # bigger, resizable window
NOAI=1 tools/show_grid.sh                      # grid only, no inference
SNAPSHOT_DIR=/tmp/grid tools/show_grid.sh      # one PNG per second instead of a window

# any URI (file://, rtsp://, http://) with RTSP auto-reconnect
gst-launch-1.0 mlstreammux name=m width=1280 height=720 ! fakesink \
  mlurisrcbin uri=rtsp://camera-1/stream ! m.sink_0 \
  mlurisrcbin uri=file://$PWD/samples/deepstream/sample_720p.mp4 ! m.sink_1

# fake RTSP cameras (test pattern and/or files) + the demo on 8 RTSP streams
build/tools/rtsp-test-server --port 8554 test samples/deepstream/sample_720p.mp4
tools/rtsp_demo.sh
URIS="rtsp://cam1/x rtsp://cam2/y" tools/show_grid.sh 1280x720 1 2   # your cameras

# camera / any raw source: upload into MLPixelBuffer memory first
gst-launch-1.0 mlstreammux name=m width=1280 height=720 ! fakesink \
  avfvideosrc ! videoconvert ! video/x-raw,format=NV12 ! mlupload ! m.sink_0

# end-to-end throughput: N streams through mux -> mlinfer -> tiler -> osd
tools/bench_pipeline.sh 8          # ~570 fps total on M5 (71 fps/stream)
tools/bench_pipeline.sh 16 1280x720  # ~730 fps total (46 fps/stream)

# batching throughput: 8 streams, scaled to 720p
tools/bench_mux.sh 8 1280x720

# decode throughput: 8 parallel 1080p streams
CLIP=samples/deepstream/sample_1080p_h264.mp4 tools/bench_decode.sh 8 h264 mldec 1443
tools/bench_decode.sh 8 h264 mldec      # synthetic clip, generated on first run
```

### Sample videos

`tools/fetch_deepstream_samples.sh` pulls only the SDK layer of
`nvcr.io/nvidia/deepstream:9.1-samples-multiarch` (anonymous, no Docker) and
keeps `samples/streams/`. These are NVIDIA's files under the NGC container
license: local development only, do not redistribute or commit them.

| File | Codec | Size | Notes |
|---|---|---|---|
| `sample_1080p_h264.mp4` | H.264 High | 1920x1080 30fps, 48 s | the clip most DeepStream examples use |
| `sample_1080p_h265.mp4` | HEVC Main | 1920x1080 30fps, 48 s | |
| `sample_720p.mp4` / `.h264` | H.264 High | 1280x720 30fps, 48 s | `.h264` = raw Annex-B |
| `sample_qHD.mp4` / `.h264` | H.264 High | 960x540 25fps | |
| `sample_ride_bike/run/walk/push.mov` | H.264 Main | 1920x1080 29.97fps | people, short |
| `sample_cam6.mp4` | H.264 High | 1472x1384 2fps | |
| `sample_office.mp4` | H.264 Main | 1728x1080 30fps | |
| `fisheye_dist.mp4` | H.264 Baseline | 1280x720 30fps | fisheye |
| `yoga.mp4` | H.264 High | 3680x2428 10fps | high resolution |
| `sample_720p_mjpeg.mp4` | MJPEG | 1280x720 25fps | not supported by mldec |

## Models

```sh
tools/export_yolo.sh yolov8n          # -> models/yolov8n.mlpackage (fp16) + models/coco.txt
```

Each model has a config file (`configs/yolov8n.ini`): model path, compute
units, preprocessing, parser, thresholds. Ultralytics models are
**AGPL-3.0**; check the license before shipping a product with them.
`models/` and the export venv (`.venv-export/`) are git-ignored.

```sh
# detections of one clip as JSON lines (+ per-label summary on stderr)
build/tools/mlstream-dump "filesrc location=samples/deepstream/sample_720p.mp4 \
  ! qtdemux ! h264parse ! mldec ! m.sink_0 \
  mlstreammux name=m width=1280 height=720 \
  ! mlinfer config-file=configs/yolov8n.ini ! appsink name=sink"
```

## Elements

| Element | DeepStream equivalent | What it does |
|---|---|---|
| `mlurisrcbin` | `nvurisrcbin` | any URI → decoded frames, RTSP reconnect (`reconnect-interval`, `data-timeout`, `rtsp-protocols`) |
| `mldec` | `nvv4l2decoder` | H.264/HEVC → zero-copy CVPixelBuffer (VideoToolbox) |
| `mlstreammux` | `nvstreammux` | N streams → batches + `MLBatchMeta`, HW scaling, `sync-inputs` for mixed frame rates |
| `mlinfer` | `nvinfer` | Core ML model on each frame of the batch → `MLObjectMeta` (config file + parser) |
| `mlosd` | `nvdsosd` | draws boxes + labels from meta (CoreGraphics/CoreText) |
| `mltiler` | `nvmultistreamtiler` | batch → one grid frame (Metal), meta mapped to tiles |
| `mlupload` | `nvvideoconvert` (upload) | system memory → MLPixelBuffer (copies) |
| `mldownload` | `nvvideoconvert` (download) | MLPixelBuffer → system memory, frame 0 (debug) |

## Troubleshooting

**`ninja: error: '/opt/homebrew/Cellar/gstreamer/<old-version>/lib/...' missing`**

Homebrew upgraded GStreamer (often as a side effect of another
`brew install`/`brew upgrade`) and removed the old keg, but `build/` still
points at the old absolute paths. Reconfigure:

```sh
meson setup --wipe build && ninja -C build
```

To stop GStreamer from upgrading unexpectedly: `brew pin gstreamer`
(`brew unpin gstreamer` to allow upgrades again).

## Layout

```
libs/include/mlstream/   public headers
libs/mlstreammeta/       MLBatchMeta / MLFrameMeta / MLObjectMeta
libs/mlstreammemory/     CVPixelBuffer-backed GstMemory + pool
libs/mlstreaminfer/      tensors, parsers (yolo), NMS: ABI for custom parsers
plugins/mlstream/        GStreamer plugin: mlurisrcbin, mldec, mlstreammux, mlinfer, mltiler, mlosd, mlupload, mldownload
configs/                 model configs for mlinfer
models/                  exported models (git-ignored)
tools/                   demos, benchmarks, sample download, rtsp-test-server, mlstream-dump
samples/                 test videos (git-ignored)
tests/                   GLib unit tests
DeepStream/              upstream DeepStream sources (reference only)
```
