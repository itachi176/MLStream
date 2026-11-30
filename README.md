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
tests/                   GLib unit tests
DeepStream/              upstream DeepStream sources (reference only)
```
