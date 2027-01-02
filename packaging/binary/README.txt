MLStream binary package (macOS, Apple Silicon)
==============================================

Requirements
  macOS 26 or later. On an older one build it yourself, from the source.
  brew install gstreamer            # runtime
  brew install pygobject3 uv        # optional: Python bindings, model export

Install (default prefix ~/.local, no sudo)
  ./install.sh
  ./install.sh --prefix /opt/mlstream
  ./install.sh --uninstall           (same --prefix as for install)

Get a model and run
  ~/.local/share/mlstream/tools/export_yolo.sh yolov8n
  /opt/homebrew/bin/python3 ~/.local/share/mlstream/examples/detect.py video.mp4 --display

Contents
  lib/                     libmlstreammeta, -memory, -infer, -flow, pkg-config
  include/mlstream/        C headers
  share/gstreamer-1.0/     GStreamer plugin (mlurisrcbin, mldec, mlstreammux, mlinfer, ...)
  bin/                     mlstream-app, mlstream-flow, mlstream-host, mlstream-dump,
                           rtsp-test-server
  lib/mlstream/python/     Python package "mlstream"
  share/mlstream/          configs, scripts that get models, examples

Documentation: https://github.com/itachi176/MLStream
License: LGPL-2.1-or-later (see LICENSE). Models you export (e.g.
Ultralytics YOLO, AGPL-3.0) have their own licenses.
