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

Video analytics on a Mac: find, follow, count and read things in many videos or
cameras at once. Like NVIDIA DeepStream, but for Apple Silicon: it runs on
GStreamer, Core ML and Metal, and your videos stay on your Mac.

There are two ways to use it:

- **MLStream Studio**, a Mac app: build a flow with the mouse, no code.
- **The engine**: config files, flows in JSON, Python or GStreamer.

![A flow in MLStream Studio that counts cars](docs/assets/studio-flow.png)

## Install

You need a Mac with Apple Silicon and [Homebrew](https://brew.sh). The engine runs on
macOS 13 or later, the app needs macOS 26 and Xcode 26.

```sh
brew install gstreamer meson ninja pygobject3 uv

git clone https://github.com/itachi176/MLStream.git
cd MLStream
meson setup build
ninja -C build
```

Then get the models. They are not in the repository, because each has its own license.
The first one also downloads about 2 GB of tools.

```sh
tools/export_deim.sh           # finds cars, people and 78 other things
tools/export_ppocr.sh          # reads text
tools/export_plate.sh          # finds number plates
tools/export_yolo.sh yolov8n   # the fast one, for the engine examples below
```

## MLStream Studio

```sh
studio/Scripts/make_app.sh
open "build/MLStream Studio.app"
```

You can move the app to `/Applications`.

![Home: new flows, your flows and samples](docs/assets/studio-start.png)

**Your first flow: count cars**

1. Click the sample `Count cars`.
2. Choose your video.
3. Drag the line across the road.
4. Press `Test` to check 2 seconds of it.
5. Run all of it. The results go to `cars.csv`, next to your flow, or in your home folder
   if you have not saved the flow yet.

The steps at the top of the window take you through this. To build your own flow,
click `Blank flow` or drop a video into the app, and press `+` to add the next node. Flows that
you save are at Home the next time.

**What you can do with it**

| | |
|---|---|
| **Build** | Connect nodes: find things, give them ids, lines, areas, filters, read text, count, save, send, your own Python code |
| **Test** | See what goes into and comes out of each node, as image, table or JSON. If nothing comes out, the app says why |
| **Preview** | Watch the whole flow run, with the speed of each node, and change settings meanwhile |
| **Fix** | Each problem has a message in plain words, and most have a button that repairs it |

It works with video files and RTSP cameras. Passwords of cameras stay in the keychain
of your Mac. More: [studio/README.md](studio/README.md).

## The engine

These examples use the sample videos of DeepStream (600 MB):

```sh
tools/fetch_deepstream_samples.sh
```

**Many videos in one window**, described in a config file:

```sh
build/tools/mlstream-app -c configs/app_samples.ini
```

**A flow**, the same JSON file that the app saves:

```sh
build/tools/mlstream-flow configs/flow_plates.json           # run it
build/tools/mlstream-flow configs/flow_plates.json --check   # is anything wrong with it?
```

**Python:**

```sh
/opt/homebrew/bin/python3 examples/python/detect.py samples/deepstream/sample_720p.mp4 --display
```

```python
import mlstream

p = mlstream.Pipeline(["video.mp4", "rtsp://camera/stream"],
                      config="configs/yolov8n.ini", tracker=True, display=True)

@p.on_frame
def on_frame(frame):
    print(frame["source_id"], [o["label"] for o in frame["objects"]])

p.run()
```

For your own scripts, run `scripts/install.sh` once, so that Python finds `mlstream`.

**GStreamer:**

```sh
export GST_PLUGIN_PATH=$PWD/build/plugins/mlstream
gst-inspect-1.0 mlstream       # all elements: mlurisrcbin, mlstreammux, mlinfer, mltracker, ...
```

<p align="center">
  <img src="docs/assets/demo-4x2.gif" width="100%"
       alt="8 videos in a grid: people, cars, a bicycle and bottles in boxes with their ids">
</p>
<p align="center"><sub>8 videos at once with DEIM and tracking on an M5 MacBook Air, more than 50
images per second each. Videos: <a href="https://github.com/intel-iot-devkit/sample-videos">Intel
sample videos</a>, <a href="https://creativecommons.org/licenses/by/4.0/">CC BY 4.0</a>, cut, with
boxes drawn on them.</sub></p>

## If something does not work

| Problem | What to do |
|---|---|
| `ninja` says a file in `Cellar/gstreamer` is missing | Homebrew updated GStreamer: `meson setup --wipe build && ninja -C build` |
| `No such element or plugin 'mlstreammux'` | Set `GST_PLUGIN_PATH` as above |
| `No module named 'gi'` | Use `/opt/homebrew/bin/python3` |

More in [Troubleshooting](docs/REFERENCE.md#troubleshooting).

## More

- [docs/REFERENCE.md](docs/REFERENCE.md): all settings, nodes, elements, models and tools
- [studio/README.md](studio/README.md): the app, its keys and its parts
- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md): how the engine works
- [CHANGELOG.md](CHANGELOG.md): what is new
- [CONTRIBUTING.md](CONTRIBUTING.md): how to build, test and send a change

## License

MLStream is [LGPL-2.1-or-later](LICENSE): you can use it in any app, also in a
commercial one. Models have their own licenses. Ultralytics YOLO is AGPL-3.0, so check
it before you ship a product with it. The DeepStream sample videos belong to NVIDIA and
are for testing only.

MLStream is an independent project, not affiliated with NVIDIA or Apple.
