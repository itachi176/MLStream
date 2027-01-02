# Changelog

All notable changes to MLStream. Versions follow [Semantic Versioning](https://semver.org);
before 1.0 the API and ABI may change between minor versions.

## [Unreleased]

### Added

- MLStream Studio begins at Home: your own flows, found again wherever their files
  are, and the samples, with tags that tell them apart (`Sample`, `Not saved`,
  `Running`, `Not found`). `Blank flow` goes straight to the canvas, with a Source on it
- Flows: a camera can have a connection of its own (TCP or UDP, how long to wait for
  late data, when to try again), for a list of cameras that are not all alike:
  `{"url": "rtsp://...", "net": "tcp"}`. In MLStream Studio it is below the address

### Changed

- Boxes and labels on the video look different: fine outlines with strong corners,
  dark labels that do not lie on each other, values in a second line, and one colour per
  class name instead of per class id. Test results in MLStream Studio look the same
- `mlosd`: `text-size` is 0 by default, which fits the text to the picture (it was 12)
- MLStream Studio: a flow that is saved under another name is called like its file, and
  `Documents/MLStream` is offered as the place to save

### Fixed

- A wide `Line width` covered small objects completely; in the small pictures of a test
  in MLStream Studio every box was too thick
- MLStream Studio: "Waiting for the first image" was written on the first image

## [0.3.0] - 2027-01-02

There was no release 0.2: what it was meant to have is in this one. In short:

- **MLStream Studio**, a Mac app to build, test and run flows with the mouse
- **Flows**: nodes wired together in a JSON file, which count, save and send
- **Tracking**, models on the objects of other models, reading text, number plates
- Cameras that go offline, have a wrong clock or are behind a firewall work
- Build programs that use the C libraries again: their ABI may change before 1.0

### Added

- MLStream Studio (`studio/`), a Mac app to build flows with the mouse: drag and
  connect nodes, undo everything, and see at once what is wrong, with a button
  that repairs it. Every setting has a field of its own: lines and areas are drawn
  on a picture of the video, tests and names are chosen from what a node really
  gets, and a new name can be changed in all nodes that use it. `Test` runs some
  seconds of a video and shows the input and output of every node as image, table
  or JSON; when nothing comes out of a node it says why. `Preview` runs the whole
  flow with a live picture: images a second of each video, the time of each node,
  what was saved and sent, and settings that are used at once where the engine
  can. Passwords of cameras are kept in the keychain of the Mac. It begins with a
  video, a camera or one of five sample flows, which say step by step what is left
  to do. `make_app.sh` puts the engine into the app, so it can be moved to
  `/Applications`; GStreamer and the models stay outside, and the app shows how to
  get what is missing
- Flows find models in `MLSTREAM_MODEL_PATH`, too, and a missing model comes with
  the command that gets it. The catalog has `guides`: what to do outside of the app
- The export scripts use fixed versions of the Python packages
  (`tools/export_versions.txt`): with the newest ones, and on a Mac without
  `.venv-export/`, they did not work any more. They are installed with the library
- Flows say what Save and Send have done (`did` in `MLFlowCallbacks`, `did` of
  `mlstream-host`), and passwords can be given for one name at a camera
  (`me@10.0.0.5`)
- Tests of flows: `cut` in the rows of Crop, the pieces that the next model gets.
  Issues about a video say which one (`source`), and a video that is missing no
  longer stops a test of another one
- `mlstream-flow flow.json`: checks and runs a flow, nodes wired together in a
  JSON file (`configs/flow_plates.json`). It says what is wrong with a flow
  before it runs, prints what goes into and comes out of every node
  (`--rows`), runs a part of one video (`--test 5-7`), plays videos again and
  again without loading the models again, and with cameras drops the oldest
  pictures when the models cannot keep up (8 cameras, RT-DETR-L: 0.7 s
  behind at most; it was 26 s after 44 s, and growing)
- Nodes for flows: `zone`, `line`, `count`, `best` (one result for each id),
  `save` (`.csv` or `.jsonl`, with pictures), `send` (HTTP POST) and `python`
  (own code, in its own process)
- Number plates: `tools/export_plate.sh`, `configs/plate.ini`, `"m": "plate"` in
  `detect`, and the flow `configs/flow_cars_plates.json`
- Fewer new ids in flows: a `track` right behind a `detect` also uses the boxes
  that `detect` was less sure of, to go on with things that it knows
  (`mlinfer mark-threshold`), and a van that is a car on one image and a truck on
  the next stays one thing with one name. On the sample road video 11 vehicles
  instead of 26 lost their id in the middle of the picture
- Text in two lines: cut between the lines and close to the text, not in the
  middle of the box (drawn plates in a road scene: 98% of the readings right
  instead of 81%)
- A plate in the boxes of two vehicles belongs to the nearer one
- The same for programs: `mlstream/mlflow.h` in `libmlstreamflow`
- For applications with flows: `mlstream-host` runs a flow in a process of its
  own (JSON lines, pictures over `mlstream/mlpictureport.h`); a repair for each
  issue and a list of all codes in the catalog; `ml_flow_about()` (values and
  names to choose from); the callback `frame` with the clean pictures of a
  test; `editor` for settings, with the models that there are and their
  licenses; `"off": true` for a node
- Flows check before they run that files, folders and Python are there
- Flows and `ml-source-reconnect` say why there is no picture: wrong password,
  wrong path, other format, or no answer; and `stuck` after 10 s without images
- `ml_frame_meta_get_video_time()`, `_get_wall_time()`: seconds since the source
  began, and the time of day for cameras; `mlstreammux` writes them
- Groundwork for flows:
  - named values on objects and frames (`ml_object_meta_set_number()`,
    `_set_text()`, `_set_image()`, `_get_value()`, the same for frames) and
    marks (`ml_object_meta_mark()`, `ml_frame_meta_mark()`,
    `ml_frame_meta_set_ran()`), in reserved space: struct sizes unchanged
  - `libmlstreamflow` (`mlstream/mlflownode.h`): abstract class `MLFlowNode`
    with a registry, and the nodes `filter` and `if`; needs json-glib, which
    Homebrew's GStreamer already brings
  - element `mlnode`: runs one node in a pipeline
  - `mlinfer`, `mltracker` and `mlosd` as nodes: `in-marks`, `out-port`;
    `mlinfer value-name` leaves the class or text as a named value,
    `mlosd display-values` and `upstream` draw them
- `mlinfer`: `overrides` (keys that replace those of the config file), `roi`
  (one part of the picture, per source), `crop-pad`; in the config file
  `[detector] filter-class-names` and `[inference] text-rows=1|2|auto` for
  text in two lines, like the plate of a motorbike
- `mlosd shapes`: lines and zones, with the numbers of their nodes
- Python: `obj.parent`, `obj.values`, `obj.set_value()`, the same for frames
- `mltracker` (like nvtracker): persistent object ids across frames,
  per source; `algorithm=bytetrack` (default: two-round IoU matching,
  Kalman filter), `sort` (Kalman filter, one round) or `iou` (no motion
  model);
  smoothed boxes with the detector's box kept; objects predicted on frames
  skipped by `mlinfer interval`; no measurable throughput cost
- `mlosd` labels tracked objects `class #id confidence`
- `mlstream-app` `[tracker]` group; Python `Pipeline(tracker=True)`,
  `detect.py --track`; `mlstream-dump` prints `id`
- Secondary inference (like a DeepStream SGIE): `process-mode=secondary`
  runs the model on object crops chosen with `operate-on-gie-id`,
  `operate-on-class-ids`, `input-object-min-width/height`; crops batched
  8 per call; `secondary-reinfer-interval` reuses the result (classes,
  recognised text) per tracked object (8 streams with a classifier: 631
  frames/s vs 260 re-classifying every frame)
- Classifier task (`network-type=classifier`): top-k, threshold,
  `activation=none|softmax|sigmoid`; results as `MLClassification` on the
  object (secondary) or the frame (primary), new metadata API
  `ml_object_meta_*_classification(s)` / `ml_frame_meta_*` (in reserved
  space: struct sizes unchanged); `mlosd` draws them after the label,
  `mlstream-dump` prints `cls`, Python `obj.classifications`,
  `obj.add_classification()`, `frame.classifications`
- A secondary detector makes child objects (`parent` set) in frame
  coordinates
- Core ML classifier models (class to probability dictionary output) are
  supported; `tools/export_yolo.sh yolov8n-cls` and
  `configs/yolov8n_cls.ini`
- `mlstream-app` `[secondary-gieN]` groups; Python
  `Pipeline(secondary=[...])`
- DETR-style detectors: parser `rtdetr` (`[1, N, 6]` end-to-end or
  `[1, N, 4 + C]` raw, normalised boxes, no NMS); `configs/rtdetr_l.ini`
  (`tools/export_yolo.sh rtdetr-l`) and `configs/deim_n.ini`
  (`tools/export_deim.sh n`: DEIM-D-FINE-N, Apache-2.0; fp16 through
  PyTorch -> ONNX -> onnxsim -> Core ML, since a direct fp16 export loses
  the decoder's accuracy on the GPU; the script checks the result against
  PyTorch). 8 streams: DEIM-N 416 frames/s (fp32: 202), RT-DETR-L 91
- Text detection and recognition: PaddleOCR PP-OCRv5 mobile through
  `tools/export_ppocr.sh` (Paddle -> paddle2onnx -> onnxsim -> Core ML,
  checked against onnxruntime), parser `db` (DBNet probability map ->
  boxes, PaddleOCR's DBPostProcess, axis-aligned) and task `ctc` (greedy
  CTC decoding with the labels file as dictionary, the text as an
  `MLClassification`); `configs/ppocrv5_det.ini`,
  `configs/ppocrv5_rec_en.ini`. Both models run entirely on the Neural
  Engine; 8 x 720p with det + tracker + rec: 280 frames/s
- `MLDetectorParams.config`: the model config file, so parsers can read
  their own `[parser]` keys
- One file per parser / task / backend (`libs/mlstreaminfer/parsers/`,
  `tasks/`, `plugins/mlstream/backends/`)
- `ml_batch_meta_copy_frame()`: deep copy of a frame into another batch
- `rtsp-test-server`: `test-audio`, a fake camera with sound; `--clock`,
  `--clock-set`, `--no-udp` and `--login` for cameras with a wrong clock,
  behind a firewall or with a password
- CI: every pull request is built and tested on a GitHub Mac
- `ml_hide_passwords()` (`mlstream/mlutil.h`), Python
  `mlstream.hide_passwords()`: text with camera addresses, fit to be shown

### Changed

- `mlinfer` is split into replaceable parts created by name from the model
  config (factories): `MLInferBackend` (`[model] backend`, built-in
  `coreml`) and `MLInferTask` (`[inference] network-type`, built-in
  `detector`, `classifier`), abstract GObject classes in
  `libmlstreaminfer` (`mlstream/mlinferbackend.h`, `mlstream/mlinfertask.h`)
  that applications and libraries can subclass and register. Existing
  config files work unchanged; detector throughput unchanged.
- `process-mode=secondary` needs `scaler=metal` (the default)
- `tools/export_yolo.sh` writes `coco.txt` only for detectors
- A value in a config file, of a model or of `mlstream-app`, that cannot be
  read is an error at start. It silently became the default, or 0:
  `threshold=0.3 ; note` ran with 0.25, since comments need a line of their
  own (the examples in the README were wrong), and `bitrate=4M` recorded with
  1 kbit/s
- Camera passwords are no longer printed: logs and bus messages have
  `rtsp://user:***@...`, and so do the addresses given to Python callbacks
  (`frame["uri"]`; `Pipeline.uris` has the complete ones)
- Python: an exception in a callback stops the pipeline and is raised by
  `Pipeline.run()`. It was printed for every frame and the pipeline went on
- After `mltiler`, the metadata can hold the same frame again (same
  `frame_num` and `pts`) while its source has no newer one

### Fixed

- Core ML models were compiled again at every start, and macOS kept one more
  copy each time (gigabytes after some weeks). They are kept in
  `~/Library/Caches/mlstream/models` now: the second start with three models
  takes 0.3 s, it was 2 s. The old copies in `~/Library/Caches/mlstream-app`,
  `mlstream-flow` and `mlstream-dump` can be deleted
- A file with sound only, or with a video that is not H.264 or H.265, hung
  forever without a word; it is an error now
- After a seek, `mlstreammux` gave out times outside of the new segment, and
  the sinks dropped every picture; `mlinfer` went on with its `interval` and
  its cached results from before
- The parsers `yolo` and `rtdetr` refuse the output of the other family. It
  was read as nonsense: no boxes, or wrong ones
- `mltracker` behind two models with different `interval`s: the objects of the
  slower model lost their tracks on the images that only the other one looked
  at, and got no id at all
- `mlinfer secondary-reinfer-interval`: results of a stream that starts again
  are no longer used for its new objects
- RTSP cameras (`mlurisrcbin`):
  - a camera that is offline at start no longer blocks all the others, nor
    the end of the pipeline
  - cameras that take longer to connect get the right timestamps: their
    frames were dropped as late by displays, and never shared a batch with
    the others
  - UDP blocked by a firewall: TCP is tried before `data-timeout` restarts
    the connection (it never was)
  - cameras without B-frames that do not say so in their SPS were held back
    by up to 16 frames, and dropped as late by displays; the delay of streams
    with B-frames is now part of the latency
  - while downstream is blocked: no reconnect, no hang or crash when stopping
  - a camera that refuses the connection while the pipeline is started or
    stopped: its source was sometimes destroyed while it still ran, which left
    a thread behind and could crash the program
  - one error after `reconnect-attempts`, not an endless flood
  - an application EOS ends pipelines with cameras that also send sound
  - timestamps follow the Mac's clock when the camera's runs too fast or too
    slow, or is set while streaming. On a display, cameras with a slow clock
    disappeared for good once they were about 0.4 s behind (1 % slow: after
    50 s; with a good clock after hours), without any error; one whose clock
    was set by more than 3 s showed 0.5 fps from then on
- `mldec`: a VideoToolbox session dropped by the system is replaced; the
  stream stayed frozen until a restart
- `mlstreammux`: no CPU use when all live sources are silent (it was a full
  core)
- `mltiler`: the tiles of sources with a lower frame rate than the others, or
  left out of a batch, no longer flicker black
- `mlosd`: no crash on labels that are not valid UTF-8; boxes are no longer
  drawn on the frames of other branches of a `tee` (e.g. a recording without
  boxes next to the display)
- `mltracker`: objects of different models are tracked separately, also when
  their class numbers are the same; one could take over the id of another
- Core ML: a model instance is only used by one thread at a time, as Apple
  asks for (up to 4 instances per model, throughput unchanged)
- Python: Ctrl+C works again once `Pipeline.run()` has returned (it did
  nothing for the rest of the program); the `duration` of a run that ended
  earlier no longer stops the next run of the same `Pipeline`
- Labels longer than 127 bytes are cut between characters, not inside one
- `mlstream-dump`: valid JSON for labels with quotes, backslashes or control
  characters

### Known limitations

- MLStream Studio needs macOS 26 and has to be built on your own Mac (see the
  README): it is not signed for download
- Cameras were tested with a server that plays one, not with a real camera yet
- Number plates were tested on plates drawn into road scenes, not on real ones at
  night or from the side
- Without a flow nothing is dropped when the models cannot keep up with live
  cameras: the delay grows. Flows drop the oldest pictures
- At most 16 frames per batch; Apple Silicon only

## [0.1.0] - 2026-11-30

First public version.

### Added

- GStreamer plugin `mlstream`:
  - `mlurisrcbin`: any URI (file, RTSP, HTTP) to decoded frames; RTSP
    reconnects on error, EOS or data timeout, keeps a continuous timeline
  - `mldec`: H.264/HEVC hardware decoding (VideoToolbox) to zero-copy
    IOSurface frames, B-frame reordering with or without DTS
  - `mlstreammux`: N streams into batches with `MLBatchMeta`, hardware
    scaling, letterbox, live timeout, `sync-inputs` for mixed frame rates
  - `mlinfer`: model-agnostic Core ML inference (INI config per model,
    parser registry, built-in Ultralytics YOLO parser), Metal letterbox
    preprocessing, frames of a batch processed concurrently
  - `mltiler`: batch to grid (Metal), object boxes mapped to tiles
  - `mlosd`: boxes, labels, per-stream FPS
  - `mlupload`, `mldownload`: system memory to and from MLStream frames
- Libraries: `libmlstreammeta`, `libmlstreammemory`, `libmlstreaminfer`
  (stable C ABI for custom parsers), with headers and pkg-config files
- Python bindings: `mlstream.meta` (pyds-style metadata access),
  `mlstream.Pipeline` (sources, inference, callbacks, display)
- `mlstream-app -c config.ini`: complete pipeline from an INI config
  (sources, streammux, primary-gie, tiled-display, osd, sinks), key names as
  in deepstream-app, per-stream FPS, clean Ctrl+C; sinks: fakesink,
  display, file (MP4/MOV) and RTSP output (built-in server, H.264/H.265,
  hardware encoded); sample configs for
  clips, RTSP cameras and benchmarking
- Tools: multi-stream demo, RTSP demo, `rtsp-test-server`,
  `mlstream-dump`, YOLO export, DeepStream sample download, benchmarks
- Packaging: `scripts/install.sh`, relocatable binary package, Python
  wheel, Homebrew formula

### Verified

- No memory leaks in MLStream code: `leaks` on every test suite and on an
  8-stream RTSP pipeline (8 minutes, about 550 reconnects), GStreamer's
  `leaks` tracer reports no live object at exit, memory stays flat at about
  190 MB over time
- An application EOS (`gst-launch-1.0 -e`, Ctrl+C) finishes pipelines with
  RTSP sources, also while a reconnect is pending

### Performance (Apple M5, YOLOv8n fp16, 1080p sources)

- 8 streams: about 570 frames/s in total (71 fps per stream)
- 16 streams: about 730 frames/s in total (46 fps per stream)

### Known limitations

- Detection models only; no tracker, secondary classifiers or result
  outputs (MQTT, recording) yet
- At most 16 frames per batch; Apple Silicon only
- `rtspsrc` (GStreamer) leaks 80 bytes per RTSP connection, so each
  reconnect costs a little memory

[Unreleased]: https://github.com/itachi176/MLStream/compare/v0.3.0...main
[0.3.0]: https://github.com/itachi176/MLStream/releases/tag/v0.3.0
[0.1.0]: https://github.com/itachi176/MLStream/releases/tag/v0.1.0
