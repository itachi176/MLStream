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
plugins/mlstream/        GStreamer plugin: mldec, mldownload
tools/                   benchmarks, sample download
samples/                 test videos (git-ignored)
tests/                   GLib unit tests
DeepStream/              upstream DeepStream sources (reference only)
```
