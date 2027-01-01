<h1 align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/logo-dark.svg">
    <img alt="MLStream" src="docs/assets/logo-light.svg" width="520">
  </picture>
</h1>

<p align="center">
  <a href="LICENSE"><img alt="License: LGPL-2.1-or-later" src="https://img.shields.io/badge/license-LGPL--2.1--or--later-blue.svg"></a>
  <img alt="Platform: macOS on Apple Silicon" src="https://img.shields.io/badge/platform-macOS%20%7C%20Apple%20Silicon-lightgrey.svg">
  <img alt="GStreamer 1.22+" src="https://img.shields.io/badge/GStreamer-1.22%2B-green.svg">
</p>

Multi-stream video analytics SDK for macOS, modelled on NVIDIA DeepStream.
DeepStream is GStreamer plus TensorRT on NVIDIA GPUs; MLStream is GStreamer
plus Apple's own stack: VideoToolbox for decoding, Core ML on the Neural
Engine for inference, Metal for image work, all on zero-copy IOSurface
frames.

```
mlurisrcbin x N -> mlstreammux -> mlinfer -> mltiler -> mlosd -> display
(file / RTSP)     (batch)        (Core ML)   (grid)     (boxes)
```

On an Apple M5 MacBook Air, YOLOv8n on 8 x 1080p streams runs at about 570
frames/s in total (71 fps per stream), 16 streams at about 730 frames/s.

<p align="center">
  <img src="docs/assets/demo-4x2.gif" width="100%"
       alt="8 video streams in a 4x2 grid, each with YOLOv8n detection boxes, labels and a per-stream FPS counter">
</p>
<p align="center"><sub>8 streams decoded, batched and run through YOLOv8n on the Neural Engine
of an M5 MacBook Air, as fast as the machine goes: about 100 fps per stream
(top left), 3.4x real time. Recorded with
<code>SYNC=0 RECORD=demo.gif tools/show_grid.sh 1920x540 2 4</code>.</sub></p>

Status: early (0.1.0). Detection models, multi-stream batching, RTSP with
reconnection, display and Python bindings work. Tracking, secondary
classifiers and result outputs (MQTT, recording) are not there yet; see
[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for the design and roadmap.

## Contents

- [Requirements](#requirements)
- [Quick start](#quick-start)
- [Install](#install)
- [Config files: mlstream-app](#config-files-mlstream-app)
- [Flows: mlstream-flow](#flows-mlstream-flow)
- [Python](#python)
- [GStreamer pipelines](#gstreamer-pipelines)
- [Elements](#elements)
- [Models and config files](#models-and-config-files)
- [Tools](#tools)
- [Camera passwords](#camera-passwords)
- [Performance](#performance)
- [Troubleshooting](#troubleshooting)
- [Project layout](#project-layout)
- [Licenses](#licenses)

## Requirements

- Apple Silicon Mac, macOS 13 or later (developed on macOS 26, M5)
- Xcode command line tools (`xcode-select --install`)
- [Homebrew](https://brew.sh) packages:

```sh
brew install gstreamer meson ninja pygobject3
```

- For exporting YOLO models only: [uv](https://docs.astral.sh/uv/)
  (`brew install uv`). It creates a private Python environment; nothing is
  installed system wide.

`pygobject3` provides the Python GStreamer bindings for Homebrew's Python
(`/opt/homebrew/bin/python3`), which is the interpreter MLStream's Python
package is used with.

## Quick start

All commands run from the repository root.

**1. Build and test**

```sh
meson setup build
ninja -C build
meson test -C build --print-errorlogs
```

Tests that need the model or the sample videos skip themselves until steps
2 and 3 are done. `--suite core` runs only those that neither decode video
nor use the GPU, in a second.

**2. Get the sample videos** (DeepStream's own clips, about 600 MB, into
`samples/deepstream/`)

```sh
tools/fetch_deepstream_samples.sh
```

**3. Export a detection model** (YOLOv8n to Core ML, into `models/`)

```sh
tools/export_yolo.sh yolov8n
```

**4. Run the demo**: 8 clips, YOLOv8n, a 2x4 grid with boxes and per-stream
FPS in a window

```sh
tools/show_grid.sh
```

Other ways to run it:

```sh
tools/show_grid.sh 1280x720 4 4                            # 16 tiles (clips repeated at random)
tools/show_grid.sh 1920x1080 2 4 glimagesink               # bigger, resizable window
tools/show_grid.sh 1280x720 2 4 "osxvideosink sync=false"  # as fast as possible: FPS = throughput
tools/rtsp_demo.sh                                         # same demo over 8 local RTSP streams
URIS="rtsp://cam1/stream rtsp://cam2/stream" tools/show_grid.sh 1280x720 1 2   # your cameras
```

Or describe the pipeline in a config file, like `deepstream-app -c`
(see [Config files](#config-files-mlstream-app)):

```sh
build/tools/mlstream-app -c configs/app_samples.ini
```

**5. Use it from Python**

```sh
/opt/homebrew/bin/python3 examples/python/detect.py samples/deepstream/sample_720p.mp4 --display
/opt/homebrew/bin/python3 examples/python/detect.py samples/deepstream/sample_720p.mp4 --track   # + object ids
```

See [Python](#python) for writing your own scripts.

Without installing, GStreamer finds the plugin through
`GST_PLUGIN_PATH`. The Python package sets it on its own; for `gst-launch-1.0`
and `gst-inspect-1.0` set it yourself:

```sh
export GST_PLUGIN_PATH=$PWD/build/plugins/mlstream
gst-inspect-1.0 mlstream
```

## Install

Three ways, all for Apple Silicon with `brew install gstreamer` done.

**Prebuilt package** (from the [Releases](https://github.com/itachi176/MLStream/releases) page):

```sh
tar xzf mlstream-0.1.0-macos-arm64.tar.gz
cd mlstream-0.1.0-macos-arm64 && ./install.sh     # ~/.local, no sudo
gst-inspect-1.0 mlstream
```

**Homebrew**:

```sh
brew install itachi176/mlstream/mlstream
export GST_PLUGIN_PATH=$(brew --prefix mlstream)/lib/gstreamer-1.0
```

**From source** (this repository):

```sh
scripts/install.sh                     # into ~/.local, no sudo
scripts/install.sh --prefix /opt/mls   # elsewhere
scripts/install.sh --uninstall         # remove (same --prefix as for install)
```

What goes where with the default prefix `~/.local`:

| What | Where |
|---|---|
| GStreamer plugin | `~/.local/share/gstreamer-1.0/plugins` (scanned by GStreamer, no `GST_PLUGIN_PATH` needed) |
| Libraries, headers, pkg-config | `~/.local/lib`, `~/.local/include/mlstream`, `~/.local/lib/pkgconfig` |
| Tools | `~/.local/bin/mlstream-app`, `~/.local/bin/mlstream-flow`, `~/.local/bin/mlstream-dump`, `~/.local/bin/rtsp-test-server` |
| Python package | `~/.local/lib/mlstream/python`, made importable for Homebrew's Python through a `.pth` file in its user site-packages |

With another prefix the plugin is installed to `<prefix>/lib/gstreamer-1.0`:
add that directory to `GST_PLUGIN_PATH` for `gst-launch-1.0` (the Python
package finds it by itself).

Check the installation:

```sh
gst-inspect-1.0 mlstream
/opt/homebrew/bin/python3 -c "import mlstream; print(mlstream.__version__)"
```

The model, the config files and the demo scripts stay in the repository;
config files refer to models with paths relative to themselves.

Building against the libraries (custom parsers, own elements):

```sh
export PKG_CONFIG_PATH=$HOME/.local/lib/pkgconfig
pkg-config --cflags --libs mlstreammeta mlstreaminfer mlstreammemory
```

## Config files: mlstream-app

`mlstream-app` runs a complete pipeline described in an INI file: the
sources, the model, the grid, the overlay and where the result goes. It is
MLStream's `deepstream-app -c`, with the same group and key names where they
exist, so DeepStream configs need little editing.

```sh
build/tools/mlstream-app -c configs/app_samples.ini     # 4 clips, YOLOv8n, window
build/tools/mlstream-app -c configs/app_bench.ini       # 8 streams, no display, FPS only
build/tools/mlstream-app -c configs/app_rtsp.ini        # IP cameras (edit the URIs)
build/tools/mlstream-app -c my.ini --dry-run            # print the pipeline, don't run
```

(`mlstream-app` once installed.) Every few seconds it prints the frame rate
of each stream, then the average over the run:

```
**PERF:  93.40 (92.03)  93.40 (92.03)  ...   | 747.2 fps total
```

Ctrl+C stops the sources and lets the pipeline drain, so a recording is
finalised; press it twice to quit at once. A camera that drops out is
reconnected while the others keep running.

A config with two cameras, detection, a grid on screen and a recording:

```ini
[application]
enable-perf-measurement=1
perf-measurement-interval-sec=5

[source0]
uri=rtsp://user:pass@192.168.1.10/stream1
rtsp-protocols=tcp

[source1]
uri=rtsp://user:pass@192.168.1.11/stream1

[streammux]
width=1920
height=1080
batched-push-timeout=40000

[primary-gie]
config-file=yolov8n.ini

[tiled-display]
width=1280
height=720

[osd]
display-fps=1

[sink0]
type=display

[sink1]
type=file
output-file=cameras.mp4
```

| Group | Keys | Notes |
|---|---|---|
| `[application]` | `enable-perf-measurement`, `perf-measurement-interval-sec` | FPS printing, on by default every 5 s |
| `[sourceN]` | `uri`, `num-sources`, `reconnect-interval`, `reconnect-attempts`, `data-timeout`, `latency`, `rtsp-protocols` | one group per source (`num-sources=8` repeats it); `uri` is any URI or a file path |
| `[streammux]` | `width`, `height`, `batched-push-timeout`, `enable-padding`, `sync-inputs` | batch size is the number of sources (at most 16) |
| `[primary-gie]` | `config-file`, `interval` | the model config ([Models and config files](#models-and-config-files)) |
| `[secondary-gieN]` | `config-file`, `interval` | models run on the objects after the tracker, in N order (what they run on is in their config file, see [Secondary models](#secondary-models-classifiers-on-objects)) |
| `[tracker]` | `algorithm` (`bytetrack`, `sort`, `iou`), `max-age`, `min-hits`, `match-iou`, `track-high-thresh`, `track-low-thresh`, `new-track-thresh`, `class-agnostic` | persistent object ids ([mltracker](#elements)) |
| `[tiled-display]` | `rows`, `columns`, `width`, `height` | on by default; rows and columns are automatic |
| `[osd]` | `display-fps`, `display-bbox`, `display-text`, `border-width`, `text-size` | |
| `[sinkN]` | `type`, `sync`, `output-file`, `bitrate`, `codec`, `rtsp-port`, `rtsp-path`, `udp-port` | `type`: `fakesink` (1), `display` (2), `file` (3), `rtsp` (4); several sinks are fed through a `tee` |

Sink types:

| `type` | Output | Keys |
|---|---|---|
| `fakesink` (1) | nothing: benchmarking, or when only the metadata matters | `sync` (default 0) |
| `display` (2) | a window | `sync` (default 1: real time; 0: as fast as possible) |
| `file` (3) | H.264/H.265 in MP4 (or MOV by extension), hardware encoded | `output-file`, `codec`, `bitrate` (bit/s, default 8M), `sync` (default 0) |
| `rtsp` (4) | the result served over RTSP to any number of viewers (VLC, ffplay, an NVR) | `rtsp-port` (8554), `rtsp-path` (`mlstream`), `codec`, `bitrate` (default 4M), `udp-port` (5400, internal), `sync` (default 1) |

`codec` is `h264` (1, default) or `h265` (2). With `type=rtsp` the app prints
the addresses to open, e.g. `rtsp://192.168.1.20:8554/mlstream`. As in
deepstream-app, the encoder sends RTP to a local UDP port (`udp-port`) that
the built-in RTSP server reads; sinks need distinct `udp-port`s (the default
counts up) and distinct `rtsp-port` + `rtsp-path`. The stream has no
B-frames and a keyframe every second, so viewers join quickly.

Every group but `[application]` and `[streammux]` takes `enable=0` to switch
it off. Input paths (`uri` without a scheme, `config-file`) are relative to
the config file; `output-file` is relative to the current directory. Keys
MLStream does not know (`gpu-id`, `cudadec-memtype`...) are reported and
ignored. A value that cannot be read is an error at start: `bitrate=4M`,
`sync=ture`, and also `num-sources=2 ; two`, as comments need a line of their
own. Without `[tiled-display]` only `fakesink` can take the batches.

Passwords in `uri` are not printed (see [Camera passwords](#camera-passwords)),
except by `--dry-run`: its output is a command to run.

## Flows: mlstream-flow

A flow is a pipeline drawn as nodes and wires, kept in a JSON file. It can
do what the INI file cannot: branches, tests on what was found, a model that
looks inside the boxes of another one. This one finds cars, gives them ids
and reads what is written on the near ones (`configs/flow_plates.json`):

```
Source -> Detect cars -> Track -> Filter width >= 120 -> Crop -> Detect text -> Read text -> Show
```

```sh
build/tools/mlstream-flow configs/flow_plates.json              # run it, in a window
build/tools/mlstream-flow configs/flow_plates.json --check      # what is wrong with it?
build/tools/mlstream-flow configs/flow_plates.json --test 5-7 --rows=read   # two seconds, what "read" gets and gives
build/tools/mlstream-flow configs/flow_plates.json --record out.mp4
build/tools/mlstream-flow configs/flow_plates.json --describe   # the same for gst-launch-1.0
build/tools/mlstream-flow --catalog                             # all nodes and settings, as JSON
```

```json
{"version": 1,
 "nodes": [
   {"id": "cam",   "type": "source", "set": {"v": ["street.mp4"], "end": "stop"}},
   {"id": "car",   "type": "detect", "set": {"m": "deim", "look": ["car"]}},
   {"id": "big",   "type": "filter", "set": {"if": [{"f": "width", "op": ">=", "v": 100}]}},
   {"id": "screen","type": "show"}],
 "wires": [["cam", "car"], ["car", "big"], ["big", "screen"]]}
```

| Node | Does | Main settings |
|---|---|---|
| `source` | up to 16 videos or cameras | `from` `file` or `rtsp`; `v` files, `url` addresses; `end` `loop` or `stop`; `size` |
| `detect` | finds things | `m` `deim`, `yolo`, `plate`, `text` or `{"file": "my.mlpackage", "kind": "yolo"}` (`detr` for RT-DETR, D-FINE, DEIM); `s` score; `look` names; `n` runs on one image of n |
| `classify` | says what kind | `m` `yolo` or `{"file": ...}`; `name` of the value it makes (`label`) |
| `readtext` | reads text | `rows` `1`, `2`, `auto`; makes the value `text` |
| `track` | gives ids | `how` `ByteTrack`, `SORT`, `IOU`; `age`; `hits` |
| `crop` | the next model looks inside each thing, or at an area | `of` `each` or `area`; `pad` |
| `filter` | keeps things that pass tests | `if`, a list of `{"f", "op", "v"}` |
| `if` | sends whole images to `yes` or `no` | the same, on numbers like `things` or `car` |
| `zone` | is it in this area? | `at` corners; `spot` `feet` or `mid`; `name` |
| `line` | does it cross this line? | `at` two ends; `dir` `both`, `in`, `out`; `name` |
| `count` | how many | `how` `things` or `turn` (how often a value changes); `over` `now`, `min`, `hour`; `by` |
| `best` | one result for each id | `keep` `most`, `score`, `big`; `when` `gone`, `line`, `time`; `min` |
| `python` | your own code | `code`, `gives`, `fail` `stop` or `skip` |
| `show` | draws and shows | `draw`, `thick`, `fps` |
| `save` | a line for each result | `file` `.csv` or `.jsonl`; `when` `all` or `change`; `pictures` `none`, `thing`, `whole` |
| `send` | the same line to a web address (HTTP POST) | `to`, `when`, `tries`, `rest` |

A wire from an `if` starts at one of its outputs: `["any:yes", "screen"]`.
`"off": true` in a node switches it off: what comes in goes out.
Paths are relative to the file. More nodes are planned; `--catalog` marks
them `"ready": false`.

With `--rows` every line is one image at one node (boxes: x, y, width, height
in pixels of the video; the parent gets its `id` when Track is sure of it):

```json
{"node": "read", "source": 0, "image": 0, "video_time": 5, "ran": true, "values": {},
 "in":  [{"name": "text", "box": [950, 515, 13, 11], "score": 0.7238, "parent": {"name": "car"}}, ...],
 "out": [{"name": "text", "box": [950, 515, 13, 11], "score": 0.7238, "text": "J", "text score": 0.8096, "parent": {"name": "car"}}, ...]}
```

### Count, save, send

Count cars at a line and save one line for each car with the text that was read
most often, and its picture:

```json
{"id": "gate", "type": "line",  "set": {"at": {"*": [[0.1, 0.6], [0.9, 0.6]]}, "name": "Gate"}},
{"id": "best", "type": "best",  "set": {"when": "line", "min": 3}},
{"id": "csv",  "type": "save",  "set": {"file": "cars.csv", "pictures": "thing"}}
```

`configs/flow_cars_plates.json` does all of it, with a model for number plates
(`tools/export_plate.sh`, see [below](#exporting-models)): put your video into `v`.
What it needs, measured on drawn plates of 240 vehicles in four videos (234
got exactly one right line, none got a wrong one or two):

- the plate at least 60 pixels wide and in sight for 1/3 s: it is looked for
  on one image of 5, and `best` wants to read the same text twice. All 6
  vehicles without a line showed their plate for 8 images or less;
- a `filter` for the form of your plates, `"like": "##@#####"` (`#` digit, `@`
  letter): the model also finds other signs, like that of a taxi;
- plates that you may record: they are personal data in many countries.

- Places are 0..1 of the video's own picture, `"*"` for all sources, `"2"` for
  source 2 only. Seen from the first end of a line to the second one, from left
  to right is `in`. A thing has crossed when it is on the other side for three
  images in a row.
- `line`, `best` and `count` over time need a `track` before them.
- `save` goes on with a file that is there. If it is a `.csv` with other
  columns, the new file is `cars_2.csv`. No line is lost: when the disk is too
  slow the flow waits, when it is full the flow stops with an error.
- `send` never holds up the flow. It tries again after 1, 2, 4 ... seconds, keeps
  1000 messages, then drops the oldest ones and says how many.
- `--test` saves and sends nothing.

`python` runs in a program of its own, so code that fails or hangs cannot take
the flow with it: after 5 seconds without an answer the flow stops, or goes on
without this image (`"fail": "skip"`). New values must be listed in `gives`, so that
the nodes after it know them:

```json
{"id": "size", "type": "python", "set": {
  "code": "def run(rows, values):\n    for r in rows:\n        r['big'] = r['box'][2] * r['box'][3]\n    return rows\n",
  "gives": [{"name": "big", "type": "number"}]}}
```

It uses `python3` from `PATH`, or `MLSTREAM_PYTHON`. **A flow with a `python`
node runs that code on your Mac: read it before you run a flow from somebody
else.**

Do not write camera passwords into the file: with `rtsp://me@192.168.1.20/...`
the password comes from `MLSTREAM_PASSWORD_192_168_1_20`, or
`MLSTREAM_PASSWORD` for all cameras. In a program: `ml_flow_set_password()`, for
a camera or for one name at a camera (`me@192.168.1.20`).

Every message has a code (`[camera-password]`, `[disk-full]`, ...).
`--catalog` lists them all under `"issues"`, each with a title and what to do.

In a program: `mlstream/mlflow.h` (`ml_flow_new_from_file()`,
`ml_flow_check()`, `ml_flow_start()`, callbacks for rows and pictures). An
issue also has a repair that a program can make (`fix`), and
`ml_flow_about()` says which values and names a node can choose from. To keep
your program alive when a flow crashes, run the flow in `mlstream-host`: JSON
lines in and out, pictures over `mlstream/mlpictureport.h` without a copy (the
commands are at the top of `tools/mlstream-host.c`). Your own node is a subclass of `MLFlowNode` (`mlstream/mlflownode.h`). The config
files of the named models are looked for next to the library, or in
`MLSTREAM_CONFIG_DIR`.

### With the mouse: MLStream Studio

`studio/` is a Mac app that builds these files: drag nodes, connect them, draw
lines and areas on a picture of your video, repair what is wrong with one click,
test some seconds of it to see what goes into and comes out of each node, and run
it with a live picture while you change settings. It begins with a video, a camera
or one of five sample flows. How to build and start it: [studio/README.md](studio/README.md).

## Python

### Running Python code

Use Homebrew's Python, the one that has the GStreamer bindings
(`brew install pygobject3`):

```sh
/opt/homebrew/bin/python3 my_app.py
```

`import mlstream` must find the package. Pick one:

| Situation | What to do |
|---|---|
| Installed with `scripts/install.sh` | nothing, `import mlstream` works anywhere |
| Source tree, not installed | `export PYTHONPATH=/path/to/MLStream/bindings/python` (after `ninja -C build`) |
| Examples in `examples/python/` | nothing, they add the source tree themselves |

The package locates the native libraries and the GStreamer plugin by
itself (source tree `build/`, or the install prefix). Override with
`MLSTREAM_LIB_DIR` and `GST_PLUGIN_PATH` if they live elsewhere.

Examples:

```sh
# detections per frame; --display opens the grid window
/opt/homebrew/bin/python3 examples/python/detect.py samples/deepstream/sample_720p.mp4
/opt/homebrew/bin/python3 examples/python/detect.py \
  samples/deepstream/sample_720p.mp4 rtsp://127.0.0.1:8554/cam0 --display
MLSTREAM_CONFIG=configs/my_model.ini /opt/homebrew/bin/python3 examples/python/detect.py video.mp4
```

Ctrl+C stops a running pipeline. Python tests: `meson test -C build test_python`.

### Using the package

`import mlstream` initialises GStreamer with the MLStream plugin loaded.

### High level: `mlstream.Pipeline`

```python
import mlstream

p = mlstream.Pipeline(
    ["rtsp://camera-1/stream", "samples/deepstream/sample_720p.mp4"],
    config="configs/yolov8n.ini",   # None: no inference
    display=True,                   # grid window with boxes and FPS
)

@p.on_frame
def on_frame(frame):                # one call per frame, from a streaming thread
    labels = [o["label"] for o in frame["objects"]]
    print(frame["source_id"], frame["frame_num"], labels)

@p.on_reconnect
def on_reconnect(uri, attempt):     # rtsp://user:***@... if it has a password
    print("reconnecting", uri, attempt)

p.run()                             # until EOS, error, Ctrl+C; run(duration=10) to stop earlier
```

A frame passed to `on_frame` is a plain dict, safe to keep:

```python
{"source_id": 0, "frame_num": 42, "pts": 1400000000, "width": 1280, "height": 720,
 "infer_done": True, "uri": "file:///...",
 "objects": [{"class_id": 2, "label": "car", "confidence": 0.91,
              "object_id": None, "box": [412.0, 300.5, 96.0, 70.0]}]}
```

`box` is `[left, top, width, height]` in pixels of the mux output
(`width` x `height`, 1280x720 by default). `uri` is without its password,
so that frames can be printed or sent; `p.uris[frame["source_id"]]` is the
complete one.

An exception in a callback stops the pipeline, and `p.run()` raises it.

Main `Pipeline` options: `width`, `height` (mux output), `display`,
`tiler=(rows, columns)`, `display_size`, `sink` (`"glimagesink"` for a
resizable window), `sync` (play at the sources' pace; default on with
display), `interval` (run the model on 1 batch out of `interval + 1`),
`reconnect` (seconds between RTSP reconnects, 0 = never), `tracker`
(`True`, or a dict of `mltracker` properties such as `{"max-age": 60}`:
objects get an `object_id`), `secondary` (model configs run on the
objects after the tracker; their results are in `object["classifications"]`).
`p.describe()` returns the equivalent `gst-launch-1.0` description.

On macOS a video window needs the Cocoa event loop on the main thread;
`run()` takes care of that when `display=True` (as `gst-launch-1.0` does).

### Metadata on buffers: `mlstream.meta`

The equivalent of DeepStream's `pyds`, for your own pipelines and pad
probes. Views are only valid inside the probe or callback.

```python
from mlstream import Gst, meta

def probe(pad, info):
    batch = meta.batch_meta(info.get_buffer())
    for frame in batch.frames:
        for obj in frame.objects:
            print(frame.source_id, obj.label, obj.confidence, obj.box)
        # results of your own model, drawn by mlosd like any other object
        frame.add_object("plate", (100, 200, 80, 30), confidence=0.9, class_id=100)
    return Gst.PadProbeReturn.OK

pipeline = Gst.parse_launch("... mlinfer name=infer ... ")
pipeline.get_by_name("infer").get_static_pad("src").add_probe(
    Gst.PadProbeType.BUFFER, probe)
```

`Pipeline.on_batch(fn)` gives the same live `BatchMeta` view without writing
a probe: `fn(batch, buffer)`.

## GStreamer pipelines

The elements compose like DeepStream's. With `GST_PLUGIN_PATH` set as in
the quick start (or after installing):

```sh
S=$PWD/samples/deepstream

# two sources, YOLOv8n, detections as JSON lines
build/tools/mlstream-dump "mlurisrcbin uri=file://$S/sample_720p.mp4 ! m.sink_0 \
  mlurisrcbin uri=file://$S/sample_1080p_h265.mp4 ! m.sink_1 \
  mlstreammux name=m width=1280 height=720 \
  ! mlinfer config-file=configs/yolov8n.ini ! appsink name=sink"

# full display pipeline (what tools/show_grid.sh builds); the second source
# needs a camera: start `build/tools/rtsp-test-server test` in another terminal
gst-launch-1.0 mlstreammux name=m batch-size=2 width=1280 height=720 ! queue \
  ! mlinfer config-file=configs/yolov8n.ini ! queue \
  ! mltiler rows=1 columns=2 width=1280 height=360 ! mlosd display-fps=true \
  ! mldownload ! videoconvert ! osxvideosink \
  mlurisrcbin uri=file://$S/sample_720p.mp4 ! queue ! m.sink_0 \
  mlurisrcbin uri=rtsp://127.0.0.1:8554/cam0 ! queue ! m.sink_1

# camera or any raw video: upload into MLStream frames first
gst-launch-1.0 mlstreammux name=m width=1280 height=720 ! fakesink \
  avfvideosrc ! videoconvert ! video/x-raw,format=NV12 ! mlupload ! m.sink_0
```

## Elements

| Element | DeepStream equivalent | Role |
|---|---|---|
| `mlurisrcbin` | `nvurisrcbin` | Any URI (file, RTSP, HTTP) to decoded frames; RTSP reconnects by itself |
| `mldec` | `nvv4l2decoder` | H.264/HEVC hardware decode (VideoToolbox) to zero-copy frames |
| `mlstreammux` | `nvstreammux` | N streams to batches with `MLBatchMeta`; hardware scaling |
| `mlinfer` | `nvinfer` | a model on every frame of a batch (primary) or on its objects (secondary); detector, classifier or registered task |
| `mltracker` | `nvtracker` | Persistent object ids across frames (ByteTrack, SORT or IOU); fills the frames `interval` skips |
| `mltiler` | `nvmultistreamtiler` | Batch to one grid frame (Metal); object boxes mapped to tiles |
| `mlosd` | `nvdsosd` | Draws boxes, labels and per-stream FPS |
| `mlupload` | `nvvideoconvert` | System-memory video into MLStream frames (copies) |
| `mldownload` | `nvvideoconvert` | MLStream frames to system memory, e.g. for `osxvideosink` |

Main properties (`gst-inspect-1.0 <element>` lists all of them):

| Element | Property | Default | Meaning |
|---|---|---|---|
| `mlurisrcbin` | `uri` | | source |
| | `reconnect-interval` | 5 | seconds before reconnecting a live source, 0 = never |
| | `reconnect-attempts` | -1 | consecutive failures before an error, -1 = forever |
| | `data-timeout` | 5 | reconnect after this many seconds without frames |
| | `latency` | 200 | RTSP jitterbuffer, ms |
| | `rtsp-protocols` | `tcp+udp-mcast+udp` | e.g. `tcp` for cameras behind NAT |
| `mlstreammux` | `batch-size` | 0 | frames per batch, 0 = number of inputs (max 16) |
| | `width`, `height` | 1920x1080 | every frame is scaled to this |
| | `enable-padding` | false | keep aspect ratio (letterbox) |
| | `batched-push-timeout` | 40000 | live sources: µs to wait for missing streams |
| | `sync-inputs` | true | keep each source's frame rate when they differ |
| `mlinfer` | `config-file` | | model config, see below |
| | `interval` | -1 | batches to skip between inferences, -1 = from config |
| | `overrides` | | keys that replace those of the config file, as JSON: `{"detector":{"threshold":0.4}}` |
| | `roi` | | look at one part of the picture only, two corners per source: `{"*":[[0.2,0.5],[0.8,1]]}`, 0 to 1 of the source's own picture (needs `enable-padding=true` when `mlstreammux` changes its shape) |
| | `crop-pad` | 0 | secondary: look this much around each object, % on each side |
| `mltracker` | `algorithm` | bytetrack | `bytetrack`, `sort` or `iou`, see below |
| | `max-age` | 30 | frames an object may be missing and keep its id |
| | `min-hits` | 2 | detections in a row before an object gets its id |
| | `track-high-thresh`, `track-low-thresh`, `new-track-thresh` | 0.25, 0.1, 0.25 | score thresholds (`sort` and `iou` use only the high one) |
| | `match-iou` | 0.2 | minimum overlap between a track and a detection |
| | `class-agnostic` | false | match across the classes of a model (helps when it hesitates between car and truck) |
| `mltiler` | `rows`, `columns` | 0 | grid, 0 = automatic |
| | `width`, `height` | 1920x1080 | output size |
| | `show-source` | -1 | show only this source, full frame |
| `mlosd` | `display-bbox`, `display-text`, `display-fps` | true, true, false | what to draw |
| | `border-width`, `text-size` | 2, 12 | |
| | `shapes` | | lines and zones to draw, as JSON (`gst-inspect-1.0 mlosd`) |

Sources keep their tile: source `k` is always tile `k`. A source slower than
the others keeps its last frame, boxes included, until its next one. A stream
that ends, or a camera that is lost, leaves a black tile after half a second
(three frame intervals for sources below 6 fps).

`mlurisrcbin` keeps RTSP cameras in step with the Mac's clock. No camera's
clock runs at exactly the same speed, and some are set while streaming; left
alone, a camera would fall behind until the display drops all of its frames.
Timestamps are corrected once they are more than 20 ms off. Frames never
change their order, and there is nothing to configure.

`mltracker` goes right after `mlinfer`. Tracked objects get
`object_id` (counting from 1 per source), a smoothed `rect` (the detector's
box stays in `detector_rect`), and `mlosd` labels them `person #12 0.91`.
Objects seen only once so far keep `object_id` unset; nothing is removed.
On frames `mlinfer` skips (`interval`), the tracker adds the objects at
their predicted position, so ids and boxes stay on every frame:
`interval=2` runs the model on a third of the frames. Tracking costs no
measurable throughput (745 vs 743 frames/s with 8 streams). Objects of
different models (`unique-id` in the model config) are tracked separately:
with two detectors before the tracker, give each its own `unique-id`.

| `algorithm` | Like DeepStream | How it works | Use when |
|---|---|---|---|
| `bytetrack` (default) | (none) | Kalman filter; high-score detections first, then low-score ones extend tracks the detector is unsure about | general use, partial occlusion |
| `sort` | NvSORT | Kalman filter, one IoU matching round | comparing with SORT results |
| `iou` | IOU tracker | no motion model: IoU with the last detection; skipped frames repeat the last box | high fps, slow objects, `interval=0` |

On `sample_1080p_h264.mp4` (YOLOv8n) bytetrack, iou and sort
create 326, 336 and 346 ids. None of them uses appearance (no ReID), so two
similar objects that cross while hidden can swap ids.

```sh
gst-launch-1.0 mlurisrcbin uri=file://$PWD/samples/deepstream/sample_walk.mov ! m.sink_0 \
  mlstreammux name=m width=1280 height=720 ! mlinfer config-file=configs/yolov8n.ini interval=2 \
  ! mltracker ! mltiler ! mlosd ! mldownload ! videoconvert ! osxvideosink
```

## Models and config files

`mlinfer` is model agnostic. Each model has an INI config file that names
three parts, each created by name from a registry (a factory), so a new
kind of model is a new class, not a change to `mlinfer`:

| Part | Key | Built in | What it does |
|---|---|---|---|
| backend | `[model] backend` | `coreml` | runs the model on input images, returns tensors |
| task | `[inference] network-type` | `detector`, `classifier`, `ctc` | turns the tensors into metadata |
| inputs | `[inference] process-mode` | `primary`, `secondary` | whole frame, or each selected object (crop) |

```ini
# configs/yolov8n.ini (paths relative to this file)
[model]
backend=coreml
model-location=../models/yolov8n.mlpackage
# optional: else the model's labels
labels-file=../models/coco.txt
# coreml: all | ane | gpu | cpu
compute-units=all

[preprocess]
# letterbox | stretch
scaling=letterbox
# metal (GPU) | vt (hardware scaler, primary only)
scaler=metal
pad-value=114

[inference]
network-type=detector
process-mode=primary
interval=0
unique-id=1

[parser]
# Ultralytics YOLOv8/v11 raw head
name=yolo

[detector]
threshold=0.25
nms-iou=0.45
max-detections=300
# keep only these classes
# filter-classes=0;2
# or by name, as in the labels
# filter-class-names=person;car
```

Comments need a line of their own: after a value they are part of it. A
value that cannot be read (`threshold=0,3`, `scaling=letterbox ; note`) is an
error at start, with the file and the key.

### Secondary models (classifiers on objects)

A second `mlinfer` after the tracker runs a model on the objects of the
first one, like a DeepStream SGIE. The object selection uses DeepStream's
key names:

```ini
# configs/yolov8n_cls.ini
[model]
model-location=../models/yolov8n-cls.mlpackage

[inference]
network-type=classifier
process-mode=secondary
unique-id=2
# objects of the detector (unique-id 1): car, motorcycle, bus, truck
operate-on-gie-id=1
operate-on-class-ids=2;3;5;7
input-object-min-width=40
input-object-min-height=40
# tracked objects: reuse the result for 15 frames
secondary-reinfer-interval=15

[classifier]
threshold=0.3
# > 1: several labels per object
top-k=1
# none | softmax | sigmoid (raw logits)
activation=none
```

```sh
gst-launch-1.0 mlurisrcbin uri=file://$PWD/samples/deepstream/sample_720p.mp4 ! m.sink_0 \
  mlstreammux name=m width=1280 height=720 ! mlinfer config-file=configs/yolov8n.ini \
  ! mltracker ! mlinfer config-file=configs/yolov8n_cls.ini \
  ! mltiler ! mlosd ! mldownload ! videoconvert ! osxvideosink
```

Results are `MLClassification` entries on each object
(`ml_object_meta_get_classification()`, Python `obj.classifications`,
`"cls"` in `mlstream-dump`), and `mlosd` labels the box
`car #12 0.91 | minivan 0.72`. A classifier with `process-mode=primary`
classifies the whole frame (`frame.classifications`). A detector can be
secondary too: its boxes become child objects (`parent` set) in frame
coordinates. In `mlstream-app`, add a `[secondary-gie0]` group with the
config file; in Python, `Pipeline(..., tracker=True, secondary=[...])`.

With `mltracker` before it, `secondary-reinfer-interval` makes a classifier
(or text recognition, `ctc`) cost per new object instead of per object per
frame. 8 streams, YOLOv8n + tracker + YOLOv8n-cls on vehicles (M5):

| | Total frames/s |
|---|---|
| detector + tracker | 738 |
| + classifier, `secondary-reinfer-interval=15` | 631 |
| + classifier, every frame (`=0`) | 260 |

Core ML classifiers (Create ML, coremltools `ClassifierConfig`, Ultralytics
`-cls`) output a class to probability dictionary rather than a tensor; the
`coreml` backend turns it into a `[C]` tensor in the model's label order,
so they work as they are. `configs/yolov8n_cls.ini` uses an ImageNet
classifier to show the mechanism (its labels are ImageNet classes such as
`minivan` or `cab`, not a vehicle type model); for real use, export your
own classifier and change `model-location`.

### Exporting models

```sh
tools/export_yolo.sh yolo11s          # detector -> models/yolo11s.mlpackage
tools/export_yolo.sh yolov8n-cls      # classifier (224x224)
tools/export_yolo.sh yolov8n 640 fp32 # fp32 (not run by the Neural Engine, slower)
tools/export_yolo.sh rtdetr-l         # RT-DETR-L (transformer detector)
tools/export_deim.sh n                # DEIM-N (small DETR, Apache-2.0)
tools/export_plate.sh                 # number plates (YOLOv9-t, MIT)
```

The scripts need `uv` (`brew install uv`) and get the rest themselves, about 2 GB
in `.venv-export/`, in the versions of `tools/export_versions.txt`. A flow looks for
a model where its config says, then in the folders of `MLSTREAM_MODEL_PATH`
(`a:b:c`; if not set, `~/Library/Application Support/MLStream/models`). When it is
in none of them, the message has the command that gets it.

Copy a config and change `model-location`. Export YOLO in fp16 (the
default): the Neural Engine does not run fp32 models, Core ML then falls
back to CPU/GPU at less than half the speed. DEIM in fp16 must go through
ONNX: converted directly, its decoder loses accuracy on the GPU;
`export_deim.sh` does PyTorch -> ONNX -> onnxsim -> Core ML, which is exact
in fp16, and checks the result against PyTorch.

Detectors with a config in `configs/` (same COCO labels and `unique-id`:
swap the config file to compare). 8 streams, M5, `configs/app_bench.ini`:

| Config | Model | Parser | Size | NMS | 8 streams, frames/s |
|---|---|---|---|---|---|
| `yolov8n.ini` | YOLOv8n (Ultralytics, AGPL-3.0) | `yolo` | 3M | yes | 740 |
| `deim_n.ini` | DEIM-D-FINE-N (Apache-2.0) | `rtdetr` | 4M | no | 416 (fp16; fp32: 202) |
| `rtdetr_l.ini` | RT-DETR-L (Ultralytics, AGPL-3.0) | `rtdetr` | 32M | no | 91 |

DETR-style models predict each object once (no duplicate boxes, no NMS)
and are more accurate at the same size (DEIM-N: 43 COCO AP, YOLOv8n: 37),
but their decoder does not run on the Neural Engine, hence the lower
throughput here.

`configs/plate.ini` finds number plates inside the boxes of vehicles, after
one of these. The model comes from
[open-image-models](https://github.com/ankandrew/open-image-models) (MIT); the
pictures it learned from are not published.

### Text: PaddleOCR PP-OCRv5 (detection + recognition)

```sh
tools/export_ppocr.sh            # en (default) | ch; needs no Paddle install of yours
gst-launch-1.0 mlurisrcbin uri=file://$PWD/video.mp4 ! m.sink_0 \
  mlstreammux name=m width=1280 height=720 \
  ! mlinfer config-file=configs/ppocrv5_det.ini ! mltracker \
  ! mlinfer config-file=configs/ppocrv5_rec_en.ini \
  ! mltiler ! mlosd ! mldownload ! videoconvert ! osxvideosink
```

`ppocrv5_det.ini` (DBNet, parser `db`) finds text lines as objects
labelled `text`; `ppocrv5_rec_en.ini` (task `ctc`, secondary on them)
reads each one: the string is the object's classification
(`text #3 0.91 | EXIT 12 Main St 0.97` on screen,
`obj.classifications[0]["label"]` in Python, `"cls"` in `mlstream-dump`).
Both models run entirely on the Neural Engine (det 960x544 ~2.9 ms, rec
~0.7 ms per line); 8 streams of 720p with three lines each: 280 frames/s.
The English model knows 436 characters (letters, digits, symbols);
`export_ppocr.sh ch` exports the Chinese + English + Japanese one (18383).
Neither reads Vietnamese diacritics. Boxes are axis-aligned: slanted text
gets its bounding box, and is read up to about 30 degrees.

### Extending: parsers, tasks, backends

| To support | Write | Register |
|---|---|---|
| another detector output layout | a parser function (`MLParseDetectorFunc`, `mlstream/mlinfer.h`) | `ml_infer_register_detector_parser ("name", fn)`, then `[parser] name=name` |
| another kind of model (segmentation, pose, ...) | a subclass of `MLInferTask` (`mlstream/mlinfertask.h`): `configure()` reads its config groups, `process()` writes metadata | `ml_infer_task_register ("name", TYPE)`, then `network-type=name` |
| a variant of a built-in task | a subclass of `ML_TYPE_CLASSIFIER_TASK` / `ML_TYPE_DETECTOR_TASK`, chaining up | same |
| another runtime | a subclass of `MLInferBackend` (`mlstream/mlinferbackend.h`): `load`, `get_input_info`, `predict` | `ml_infer_backend_register ("name", TYPE)`, then `backend=name` |

All are in `libmlstreaminfer` (stable C ABI). `tests/test_mlinfer_tasks.c`
registers a fake backend, a parser and a classifier subclass this way and
runs them in a pipeline.

## Tools

| Tool | Purpose |
|---|---|
| `tools/show_grid.sh` | the multi-stream demo (sample clips or `URIS=`); `RECORD=x.gif` / `x.mp4` records it |
| `tools/rtsp_demo.sh` | the demo over 8 local RTSP streams |
| `tools/fetch_deepstream_samples.sh` | download DeepStream's sample videos (no Docker) |
| `tools/export_yolo.sh` | export an Ultralytics YOLO model to Core ML |
| `build/tools/mlstream-app` | run a pipeline from an INI config, like `deepstream-app -c` ([details](#config-files-mlstream-app)) |
| `build/tools/mlstream-flow` | check and run a flow, nodes wired together in a JSON file ([details](#flows-mlstream-flow)) |
| `build/tools/mlstream-host` | run a flow for another program, which sends commands and gets answers as JSON lines |
| `build/tools/mlstream-dump` | run a pipeline, print its metadata as JSON lines |
| `build/tools/rtsp-test-server` | fake RTSP cameras: `rtsp-test-server test video.mp4` serves `rtsp://127.0.0.1:8554/cam0`, `/cam1`; also with a wrong clock, a password or UDP blocked (`--help`) |
| `tools/bench_pipeline.sh` | end-to-end throughput, N streams |
| `tools/bench_mux.sh`, `tools/bench_decode.sh` | decode and batching throughput |
| `scripts/install.sh` | release build and install from source |
| `scripts/package.sh` | build release artifacts into `dist/` (binary package, wheel) |

## Camera passwords

`rtsp://user:password@camera/...` works everywhere a URI does. MLStream does
not print the password: logs, bus messages (GStreamer's own "Connecting to
..." too) and the Python callbacks have `rtsp://user:***@camera/...`, and
parameters such as `?password=` are hidden in the same way. In your own code
use `ml_hide_passwords()` (`mlstream/mlutil.h`) or Python
`mlstream.hide_passwords(text)`.

It is still visible in `mlstream-app --dry-run`, `Pipeline.describe()` and
`Pipeline.uris`; in GStreamer's own debug logs (`GST_DEBUG` at 4 or higher,
for HTTP sources from 2) and pipeline graphs (`GST_DEBUG_DUMP_DOT_DIR`); and
in the process list when it is on a command line (`gst-launch-1.0`,
`detect.py`). For cameras that matter use a config file that only you can
read (`chmod 600`).

## Performance

Apple M5 MacBook Air, YOLOv8n fp16 640x640, `sample_ride_bike.mov` 1080p,
`tools/bench_pipeline.sh` (decode, batch, inference, grid, boxes; no
display sync):

| Streams | Total frames/s | Per stream |
|---|---|---|
| 8 | ~570 | ~71 fps |
| 16 | ~730 | ~46 fps |

Decoding alone reaches ~2400 frames/s for 8 x 1080p H.264. Details and the
optimisation history are in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## Troubleshooting

**`ninja: error: '/opt/homebrew/Cellar/gstreamer/<old-version>/lib/...' missing`**

Homebrew upgraded GStreamer (often as a side effect of another
`brew install` or `brew upgrade`) and removed the old version, but `build/`
still points at it. Reconfigure:

```sh
meson setup --wipe build && ninja -C build
```

`brew pin gstreamer` stops unexpected upgrades (`brew unpin gstreamer` to
allow them again).

**`No such element or plugin 'mlstreammux'`**

The plugin is not visible: `export GST_PLUGIN_PATH=$PWD/build/plugins/mlstream`
(source tree), or install with `scripts/install.sh`. After moving or
rebuilding, `rm -rf ~/.cache/gstreamer-1.0` forces GStreamer to rescan.

**The video window is larger than the screen**

`osxvideosink` opens a window of exactly the video size. Use
`tools/show_grid.sh 1280x720` (the default) or `glimagesink`, whose window
can be resized.

**`ModuleNotFoundError: No module named 'gi'`**

Use Homebrew's Python (`/opt/homebrew/bin/python3`) after
`brew install pygobject3`; the Python from Xcode has no GStreamer bindings.

**FPS reads about 30 although the machine is faster**

Display sinks play at the videos' own frame rate. For throughput use
`sync=false` (`tools/show_grid.sh 1280x720 2 4 "osxvideosink sync=false"`)
or `tools/bench_pipeline.sh`.

**An RTSP stream shows a black tile**

`mlurisrcbin` gets nothing from the camera and tries again; the
`ml-source-reconnect` bus message (or `Pipeline.on_reconnect`) reports each
attempt. Its `code` says why: `camera-password`, `camera-address` (the path
in the address is wrong), `camera-format` (not H.264 or H.265) or
`camera-offline`, and `text` says it in words. Try `rtsp-protocols=tcp` for cameras behind NAT or firewalls:
otherwise each connection first waits half of `data-timeout` for UDP.

**The picture of live cameras is more and more behind, or nearly stands
still**

The pipeline is slower than all the cameras together: 8 cameras at 30 fps are
240 frames/s, RT-DETR-L does 91 (see the
[table of models](#exporting-models)). MLStream does not skip frames on its
own yet. Use a faster model, `interval=2` with the tracker (the model runs on
every third frame), or a lower frame rate in the cameras.

**Messages like `Failed to load shared library ... referenced by the typelib`
or `Class ... is implemented in both ... gtk`**

Printed by `gst-plugin-scanner` while it rebuilds its registry over all
Homebrew plugins; harmless and only on the first run after a change.

## Project layout

```
libs/include/mlstream/   public C headers
libs/mlstreammeta/       MLBatchMeta / MLFrameMeta / MLObjectMeta
libs/mlstreammemory/     CVPixelBuffer-backed GstMemory and pools
libs/mlstreaminfer/      inference ABI: tensors, NMS, base classes + factories
  mlinferbackend.c       MLInferBackend (abstract) and its registry
  mlinfertask.c          MLInferTask (abstract) and its registry
  tasks/                 one file per kind of model: detector.c, classifier.c
  parsers/               one file per detector output format: yolo.c
libs/mlstreamflow/       flows: reading, checking, running; nodes in nodes/
  nodes/                 one file per node: filter.c, if.c
plugins/mlstream/        the GStreamer plugin (all ml* elements)
  backends/              one file per runtime: coreml.m
bindings/python/         Python package `mlstream`
examples/python/         Python examples
configs/                 model config files for mlinfer
scripts/                 install
studio/                  MLStream Studio, the Mac app (Swift)
tools/                   demos, benchmarks, model export, sample download, dev tools
tests/                   C and Python tests (meson test)
.github/workflows/       CI: build and tests on GitHub
docs/ARCHITECTURE.md     design, decisions, measurements, roadmap
models/, samples/        exported models and test videos (git-ignored)
DeepStream/              NVIDIA DeepStream sources, reference only (git-ignored)
```

## Licenses

- MLStream: Copyright (c) 2026 Le Minh Hoang, licensed under the
  [GNU Lesser General Public License v2.1 or later](LICENSE)
  (LGPL-2.1-or-later), the same license as GStreamer. In short: you can
  use MLStream in any application, including closed-source commercial
  products, as long as you link to it dynamically (the plugin and the
  `.dylib` libraries already are). If you modify MLStream itself and
  distribute the result, you must publish those modifications under the
  same license.
- Ultralytics YOLO models and code: AGPL-3.0. Check before shipping a
  product with them, or use a differently licensed model.
- DeepStream sample videos: NVIDIA's files under the NGC container license,
  for local development and testing only; do not redistribute or commit them.

MLStream is an independent project, not affiliated with or endorsed by
NVIDIA or Apple. DeepStream is a trademark of NVIDIA Corporation; it is
mentioned only to describe the architecture MLStream follows.
