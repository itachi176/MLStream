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

## Layout

```
libs/include/mlstream/   public headers
libs/mlstreammeta/       MLBatchMeta / MLFrameMeta / MLObjectMeta
libs/mlstreammemory/     CVPixelBuffer-backed GstMemory + pool
tests/                   GLib unit tests
DeepStream/              upstream DeepStream sources (reference only)
```
