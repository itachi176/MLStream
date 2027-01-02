# MLStream Architecture

MLStream = GStreamer + Apple media/ML stack, modelled after NVIDIA DeepStream.

| DeepStream            | MLStream                          |
|-----------------------|-----------------------------------|
| NVMM / NvBufSurface   | `MLPixelBufferMemory` (CVPixelBuffer / IOSurface) |
| nvv4l2decoder         | `mldec` (VTDecompressionSession)  |
| nvstreammux           | `mlstreammux` (GstAggregator)     |
| nvinfer (TensorRT)    | `mlinfer` (Core ML / Vision)      |
| nvtracker             | `mltracker`                       |
| nvmultistreamtiler    | `mltiler` (Metal)                 |
| nvdsosd               | `mlosd`                           |
| NvDsBatchMeta         | `MLBatchMeta`                     |

## Target pipeline (8 streams)

```
src_i → mldec ─┐
               ├→ mlstreammux(batch=8) → mlinfer → mltracker → mltiler → mlosd → sink
src_7 → mldec ─┘
```

## Core contracts (designed for N streams from day 1)

1. **One GstBuffer = one batch.** After `mlstreammux` every buffer holds N
   `MLPixelBufferMemory` (N ≤ `ML_MAX_BATCH_SIZE` = 16) and one `MLBatchMeta`,
   even when N = 1.
2. **`MLFrameMeta.batch_id` is the memory index** of that frame in the buffer.
   It never changes when other frames are removed. Access pixels via
   `ml_buffer_peek_pixel_buffer(buf, frame->batch_id)`; never index memories
   directly, so the storage layout can change later.
3. **Zero-copy.** Frames stay in IOSurface-backed, Metal-compatible
   CVPixelBuffers. CPU mapping is only for debugging / packed formats.
4. **Elements communicate only through metadata.** Frame/object structs come
   from a global thread-safe pool (no malloc per detection in steady state).
5. **Meta survives buffer copies** (deep copy, parent pointers remapped);
   it is dropped by geometric transforms (scale), which must re-create it.

## Libraries

- `libmlstreammeta`: `mlstream/mlbatchmeta.h`, `mlstream/mlutil.h`
  (`ml_hide_passwords()`)
- `libmlstreammemory`: `mlstream/mlpixelbuffermemory.h`
  (wrap / alloc / pool / GstVideoFormat ↔ OSType)
- `libmlstreaminfer`: see [mlinfer design](#mlinfer-design-model-agnostic)
- `libmlstreamflow`: `mlstream/mlflow.h`, `mlstream/mlflownode.h`, see
  [Flows](#flows-mlnode)

## Roadmap

| # | Step | Status |
|---|------|--------|
| 2 | meson, `libmlstreammeta`, `MLPixelBufferMemory`, tests | done |
| 3 | `mldec` (VideoToolbox → MLPixelBufferMemory) + `mldownload` | done |
| 4 | `mlstreammux` (8 → batch, timeout, per-stream EOS) + `mlupload` | done |
| 5 | `mltiler` + sink: 8-video grid, no AI (skeleton milestone) | done |
| 6a | `mlinfer` core: config, backend/parser layers, Core ML, `yolo` parser | done |
| 6b | Vision backend + `vision-detector` parser | next |
| 6c | custom parsers / tasks / backends from a `.dylib` (`custom-lib-path`, + template) | next |
| 6d | `MLInferBackend` / `MLInferTask` classes + factories; classifier task, `MLClassification`, secondary mode (object crops, per-track cache) | done |
| 6e | output tensor meta (`output-tensor-meta=1`, parse in Python); segmentation, pose tasks | |
| 6f | secondary input selection as a pluggable class (`MLInferInputFilter`: ROI, best-quality crop per track, Python callback); `mlstream-app` free stage order / several primary GIEs | later |
| 7 | `mlosd` | done |
| 8 | performance: concurrency, SIMD parser, Metal preprocess, queues | done (first pass) |
| S2 | sources: `mlurisrcbin` (file/RTSP, reconnect), mux `sync-inputs` | done |
| B | Python bindings (`mlstream.meta`, `mlstream.Pipeline`), install script | done |
| A | `mlstream-app -c config.ini` (sources, sinks: display/file/RTSP) | done |
| 9 | `mltracker` (ByteTrack, SORT, IOU; fills `interval` frames) | done |
| CI | build and tests for every pull request (`.github/workflows/ci.yml`) | done |
| F | flows: `libmlstreamflow`, `mlstream-flow`, `mlstream-host`; zones, lines, counting, CSV/JSON lines, HTTP | done |
| S | MLStream Studio, the Mac app (`studio/`) | done |
| later | MQTT, AV1 decode, demux, more parsers, runtime source add/remove, Swift API | |

## mldec notes

- VideoToolbox returns frames in **decode order** (`EnableTemporalProcessing`
  is not honoured). mldec reorders: a decoded frame with PTS P is pushed once
  a frame with DTS >= P has been submitted. Without DTS, decode order.
- Synchronous decode on the streaming thread; one pipeline/thread per stream.
- VideoToolbox can drop a session for good (`kVTInvalidSessionErr`,
  `kVTVideoDecoderMalfunctionErr`, e.g. its decoder service restarted). mldec
  then opens a new one at the next keyframe, which it asks upstream for.
- Measured on Apple M5 (MacBook Air), 1080p30, `videotestsrc pattern=ball`,
  `tools/bench_decode.sh`:

  | streams | codec | decoder | total fps |
  |---|---|---|---|
  | 1 | H.264 | mldec | ~1055 |
  | 8 | H.264 | mldec | ~2400 (300/stream) |
  | 8 | H.264 | vtdec | ~2330 |
  | 8 | HEVC  | mldec | ~2580 |
  | 16 | H.264 | mldec | ~2480 (155/stream) |

  Real footage (DeepStream sample clips, 1443 frames each):

  | streams | clip | decoder | total fps |
  |---|---|---|---|
  | 8 | `sample_1080p_h264.mp4` | mldec | ~2400 (300/stream) |
  | 8 | `sample_1080p_h264.mp4` | vtdec | ~2390 |
  | 8 | `sample_1080p_h265.mp4` | mldec | ~2780 (348/stream) |

- Correctness on real clips: frame counts match `vtdec` on
  `sample_1080p_h264/h265.mp4`, `sample_720p.mp4`, `sample_ride_bike.mov`.
  mldec PTS are strictly increasing on all of them; `vtdec` (gst-plugins-bad
  1.28.9) emits 1–2 duplicate PTS at EOS on the H.264 clips.

## mlstreammux notes

- `GstAggregator` subclass, request pads `sink_%u` (`source_id` = N).
- One frame per source per batch. Non-live: waits for every non-EOS source
  (lossless). Live: also pushes a partial batch after
  `batched-push-timeout` (µs, via `gst_aggregator_set_latency`); with nothing
  queued it sleeps until a frame comes, without a deadline.
  More sources than `batch-size` → round-robin. `batch-size=0` = #pads.
- Per-stream EOS: the source stops contributing; EOS downstream when all
  sources are EOS.
- Every frame is made `width`×`height` in the negotiated format (NV12
  preferred). Matching frames pass through (zero-copy); others are scaled
  by `VTPixelTransferSession` (`enable-padding` = letterbox) into a pool.
  Scaling runs in a buffer probe on each sink pad, i.e. in each input's
  streaming thread (one transfer session per pad). The aggregator `clip`
  vfunc can't be used for this: it asserts the buffer does not grow.
- Output PTS = earliest running time in the batch, kept monotonic. Per-frame
  original PTS is in `MLFrameMeta.pts`.
- `sync-inputs` (default TRUE): a batch is a time slot `[t0, t0 + d)`, t0 =
  earliest pending frame, d = shortest frame duration among sources; a
  source contributes only if its next frame is in the slot. Mixed frame
  rates keep their real pace (a 25 fps clip next to 30 fps ones shows
  ~25 fps instead of being pulled to 30). `sync-inputs=false` = the old
  "one frame per source per batch".
- Letterbox offsets are not recorded in the meta yet (needed when mlinfer
  maps boxes back to source coordinates).

Measured on Apple M5, `tools/bench_mux.sh`, `sample_1080p_h264.mp4`
(1443 frames/stream), `mldec ! queue` per stream:

| streams | output | path | frames/s | × realtime |
|---|---|---|---|---|
| 8 | 1920x1080 | pass-through | ~2420 | 10.1 |
| 8 | 1280x720 | scaled | ~1150 | 4.8 |
| 8 | 640x640 | scaled | ~1240 | 5.1 |
| 16 | 1280x720 | scaled | ~1120 | 2.3 |
| 8 (HEVC) | 1280x720 | scaled | ~1140 | 4.7 |

Scaling tops out around 1.1–1.2k frames/s regardless of thread layout
(moving it from the aggregate thread to per-pad threads gained ~22%), so the
hardware scaler is the limit. Pass-through is decode-bound.

## mltiler notes

- `GstBaseTransform`, batch (NV12/BGRA) in → one BGRA frame out.
- Tile k always shows `source_id` k; the grid size is sticky (never
  shrinks), so an ended stream leaves a black tile. Auto layout:
  `cols = ceil(sqrt(n))`, `rows = ceil(n / cols)` (8 → 3x3); `rows`/`columns`
  override. `show-source=N` shows one source full frame (changeable while
  playing).
- Metal compute, zero-copy via `CVMetalTextureCache`: one clear pass, one
  dispatch per tile (bilinear + YCbCr→RGB using the buffer's
  `kCVImageBufferYCbCrMatrixKey`, BT.709 default, video/full range from the
  pixel format). Shaders are compiled at runtime from source (no `.metal`
  build step). Synchronous (`waitUntilCompleted`) for now.
- Sources missing from a batch (25 fps next to 30, more sources than
  `batch-size`, late frames) are drawn from their last frame, or their tile
  would flicker black: the tiler keeps one surface and a copy of its meta per
  source. Dropped after 3 of the source's frame intervals (between 0.5 and
  10 s): the stream has ended.
- Meta: all frames kept with `batch_id = 0`, pipeline size = output size,
  object rects mapped into their tile; frames without a tile are removed. A
  frame drawn again brings its meta again (same `frame_num` and `pts`), so
  boxes stay with the picture. What counts or stores results belongs before
  the tiler (as the Python callbacks are).
- `mlupload` now tags buffers with the YCbCr matrix from caps colorimetry.

Measured (8 × `sample_1080p_h264.mp4`, `TAIL=... tools/bench_mux.sh`):

| mux | tiler | grids/s |
|---|---|---|
| 1280x720 (scaled) | 1920x1080 | ~145 (mux scaler bound) |
| 1920x1080 (pass-through) | 1920x1080 | ~127 |
| 1920x1080 (pass-through) | 3840x2160 | ~302 (decode bound) |

Heavy downscaling straight from decoder surfaces (1920→480 per tile) is
slower than near-1:1 sampling; still >4x realtime. Candidates if it matters:
async command buffers, mip/box prefilter.

## mlinfer design (model-agnostic)

`mlinfer` (GstBaseTransform) only orchestrates. What is model-specific is
in objects created by name from the model config file:

```
                  mlinfer: inputs, preprocess, batching, cache
                    |
      +-------------+---------------------+
      v                                   v
 MLInferBackend (abstract)          MLInferTask (abstract)
 [model] backend=                   [inference] network-type=
  +- coreml (plugin)                 +- detector -- [parser] name=yolo | custom
  +- (subclasses: other runtimes)    +- classifier
                                     +- (subclasses: segmentation, pose, ...)

 process-mode=primary:   one input per frame (roi = frame)
 process-mode=secondary: one input per selected object (roi = its box)

 roi --preprocess (Metal letterbox/stretch of the roi)--> model input
     --backend.predict (batch)--> MLTensor[]
     --task.process (MLInferTaskInput: frame, object, MLNetworkInfo, labels)
     --> MLObjectMeta (detector; children of the object when secondary)
       | MLClassification (classifier; on the object, or the frame)
```

- **Why classes and factories.** The first version hard-wired Core ML,
  "detector", primary-only and `MLDetection` -> `MLObjectMeta`: a classifier,
  a second runtime or a model on crops each needed changes in the element.
  Now each axis is an abstract GObject class (`G_DECLARE_DERIVABLE_TYPE`,
  virtual methods in the class struct) with a name -> GType registry:
  `ml_infer_backend_register()`, `ml_infer_task_register()`. GObject
  because GStreamer already uses it (type system, refcounts, chaining up),
  and because a subclass can live in an application or a separate library
  without touching MLStream. The input selection (frame vs objects) stayed
  a mode in the element: it is two fixed cases with shared batching and
  caching, a class would not remove code.
- **One file per class.** `libs/mlstreaminfer/tasks/<name>.c` per task,
  `parsers/<name>.c` per detector output format,
  `plugins/mlstream/backends/<name>.m` per runtime; the base classes and
  registries are in `mlinfertask.c` / `mlinferbackend.c`, helpers shared by
  the built-in tasks in `mlinfertask-private.h`. Adding a kind of model is
  adding a file plus one registration line.
- **Config file** per model (INI via `GKeyFile`, like nvinfer's
  `config_infer_*.txt`); paths relative to the file. mlinfer reads
  `[model] [preprocess] [inference]`; the backend and the task get the whole
  `GKeyFile` and read their own keys (`compute-units`, `[parser]`,
  `[detector]`, `[classifier]`), so a new class brings its own options.
- **Backend `coreml`**: `.mlpackage`/`.mlmodel` compiled on first use and kept in
  `~/Library/Caches/mlstream/models` (`MLSTREAM_CACHE_DIR`), by path, size and
  date of all files and the version of macOS: at a fixed place Core ML also
  finds its own cache again, so a second start takes 0.3 s and not 2 s. Image
  input size/format read from the model, all inputs of a call in one
  `predictionsFromBatch`, multi-array outputs exposed as `MLTensor` views
  without copies. Classifier models output a class -> probability
  dictionary: turned into a float32 `[C]` tensor in `classLabels` order,
  which are then the labels; string outputs are skipped.
  An `MLModel` may only be used by one thread at a time (Apple's
  documentation; sharing one gave no wrong result in 19,200 concurrent
  predictions, but nothing promises that), and mlinfer predicts the frames of
  a batch concurrently: the backend has up to 4 instances of the model,
  loaded when they are first needed (one stream: 1), and each worker takes
  one for a prediction. 4 are as fast as sharing one for every model measured
  (YOLOv8n, YOLOv8n-cls, DEIM-N, RT-DETR-L, PP-OCRv5); with 2, DEIM-N runs at
  less than half the speed; 8 are no faster and take more memory (RT-DETR-L:
  1.2 instead of 0.7 GB).
- **Tasks** (`libmlstreaminfer`, `mlstream/mlinfertask.h`). `detector`:
  parser by name (built-in `yolo` = Ultralytics v8/v11 raw head
  `[1, 4+C, N]`, either axis order), `filter-classes`, mapping to the frame
  with `MLNetworkInfo`; when secondary, boxes become child objects. Scratch
  detection lists come from a small locked pool (process() runs on several
  workers). `classifier`: finds the score tensor (`output-name` or the
  first with more than one element, any `[1, C, 1, 1]` layout), optional
  softmax/sigmoid, top-k above threshold.
- **DETR parser** (`parsers/rtdetr.c`): one query per object, boxes
  normalised cx cy w h, no NMS (sorted and capped only). Layouts
  `[1, N, 6]` (Ultralytics end-to-end RT-DETR) and `[1, N, 4 + C]` (raw;
  `tools/export_deim.sh` concatenates D-FINE's `pred_boxes` and
  `sigmoid(pred_logits)` into it, so no new parser was needed). Both are
  trained on stretched images: `scaling=stretch`.
- **DEIM / D-FINE on Core ML**: D-FINE's `Integral` uses `F.linear` with a
  1-D weight, which coremltools rejects; the export script replaces it by
  the same matmul. Converted directly, fp32 matches PyTorch exactly; fp16
  is exact on CPU and ANE but not on the GPU (DEIM-N top score 0.95 ->
  0.69, duplicates), and the ANE cannot compile the whole model (37 ms per
  image). Keeping the decoder in fp32 with coremltools' op selector did not
  help. Going through ONNX does: PyTorch -> ONNX -> onnxsim (constant
  folding, 1595 -> 757 nodes) -> onnx2torch (plus a GridSample converter,
  and empty optional inputs removed) -> Core ML fp16 is exact on the GPU:
  416 frames/s for 8 streams, vs 202 in fp32. (coremltools has no ONNX
  frontend since 6.0, hence the trip back to PyTorch.) The export script
  checks Core ML against PyTorch on a real image, matching detections by
  class and IoU: DETR selects its queries by top-k, so fp16 may reorder
  them and query-by-query comparison is meaningless.
- **OCR** (PP-OCRv5): the detector is a DBNet probability map, decoded by
  parser `db` (binarise, 8-connected regions by flood fill, mean
  probability in the rectangle around the region, unclip by area * ratio /
  perimeter per side: PaddleOCR's DBPostProcess for rectangles). The
  rectangle follows the region's principal axis when that is tighter than
  the upright box, where slanted text scores too low within a few degrees
  (0.9 at 0, 0.72 at 3, under 0.6 at 7); the result is axis-aligned all the
  same. `MLDetectorParams.config`
  lets a parser read its own `[parser]` keys. Recognition is task `ctc`
  (argmax per step with vDSP, repeats merged, blanks dropped; class k ->
  line k - 1 of the labels file, the class after the dictionary is the
  space; text cut at a UTF-8 boundary to fit the label). Export: Paddle ->
  paddle2onnx -> onnxsim with fixed shapes -> onnx2torch (paddle2onnx's
  Constant weights turned into initializers) -> Core ML, the BGR
  normalisation inside the model. Unlike DEIM, both models are convolution
  and plain attention only: 100% Neural Engine.
- **Secondary inputs**: objects with `unique_component_id ==
  operate-on-gie-id`, class in `operate-on-class-ids`, at least
  `input-object-min-width/height`, clipped to the frame; the objects present
  when the frame starts (a secondary detector adds children while it
  goes). Crops go to the backend 8 per call; the Metal preprocessor already
  took an ROI (`MLNetworkInfo.roi`). VTPixelTransfer cannot crop without
  attaching a clean aperture to the shared source buffer, so secondary
  needs `scaler=metal`.
- **Per-track cache** (`classifier` and `ctc`, `secondary-reinfer-interval`
  N > 0): (source, detector, object_id) -> classifications and the frame they were
  computed on. A tracked object reuses them for N frames, also on batches
  skipped by `interval`; untracked objects are always inferred. Entries
  not seen for 1024 batches are dropped, and those of a source that starts
  again. 8 streams with tracker and
  YOLOv8n-cls on vehicles: 631 frames/s with N=15, 260 with N=0, 738
  without the classifier.
- **Classification meta**: `MLClassification` (component, class, confidence,
  label) arrays on `MLObjectMeta` and `MLFrameMeta`, stored in a
  `_reserved` slot (struct sizes and the Python mirror unchanged), kept
  with the struct in the pool and emptied on reuse, deep copied with the
  buffer. A re-inferred object has its old results from that component
  replaced, not appended.
- **Config values** (`mlconfig-private.h`, also used by `mlstream-app`):
  missing or empty = default, malformed = error at start. GKeyFile has no
  comments after a value, so `threshold=0.3 ; note` is malformed; taking the
  default instead ran models with other settings than their file said.
- **Preprocess**: Metal by default (`[preprocess] scaler=metal`,
  `pad-value=114`), or `scaler=vt` (VTPixelTransfer, black padding,
  primary only).
- Meta: one `MLObjectMeta` per detection (`unique_component_id`, class,
  label, confidence, rect = detector_rect), `infer_done` on the frame for
  primary inference. `interval=N` infers one batch then skips N.
- Tests without a model: `tests/test_mlinfer_tasks.c` registers a fake
  backend (subclass), a parser and a classifier subclass, and runs
  secondary classifier, cache, primary classifier and secondary detector
  pipelines through the factories.
- `tools/mlstream-app` runs a pipeline described by an INI config
  (`deepstream-app -c`), `[secondary-gieN]` after the tracker.
- `tools/mlstream-dump` prints a pipeline's meta as JSON lines.

Validation (YOLOv8n, `sample_720p.mp4` frame 0, vs Ultralytics' own
predict on the same model): 9/10 objects matched, IoU 0.87–0.99.

Measured: 8 × `sample_ride_bike.mov` (1080p) → mux 1280x720 → mlinfer,
YOLOv8n 640, `tools/bench_mux.sh` with `TAIL=mlinfer ...`:

| model precision | compute-units | frames/s (8 streams) |
|---|---|---|
| fp32 | all | ~171 |
| fp32 | ane | ~100 (ANE can't run fp32 → CPU) |
| **fp16** | **all / ane** | **~275 (1.15x realtime)** |
| fp16 | gpu | ~127 |

So: export fp16 for the Neural Engine. Headroom is thin; step 8 (true
batch model, async pipeline, Metal preprocess) is where throughput comes
from.

## mlosd notes

- In place on BGRA MLPixelBuffer (normally right after `mltiler`, whose
  meta is already in tile coordinates). For each frame, its objects are
  drawn on the surface `frame->batch_id`; on a copy of it when another buffer
  holds the surface too (`gst_memory_is_writable()`: a `tee`, or mltiler
  keeping a last frame), so that the other branch stays clean.
- CoreGraphics bitmap context over the locked IOSurface (no copy; the CPU
  only writes the pixels it draws) + CoreText labels. How it looks is in
  `mlosdlook.c`: a fine outline with strong corners, at most 1/14 of the
  object wide; labels are light text on a dark plate with a stripe in the
  colour of the object, values in a second line. Labels take places in a fixed
  order (oldest id first) and never overlap: full, then name only, then none.
  One colour per class name (a hash, 16 colours); the app draws its test
  results with the same rule (`studio/.../BoxLook.swift`).
- Properties: `display-bbox`, `display-text`, `border-width`, `text-size`,
  `display-fps` (all changeable while playing).
- `display-fps`: per-source rate of new frames reaching mlosd (first estimate
  after 0.25 s, then 1 s windows; frames mltiler repeats are not counted),
  drawn as `src N  30.0 fps` at the top-left of the frame's area
  `MLFrameMeta.surface_rect` (set by mltiler to the tile; all-zero = whole
  surface).

Full demo pipeline, 8 × `sample_ride_bike.mov` (1080p) → mux 1280x720 →
YOLOv8n fp16 → 2x4 tiler 1920x1080 → mlosd: **~258 frames/s (1.1x
realtime for 8 × 30 fps)**; mlosd costs ~4%.

## Performance work (step 8)

Measured with `tools/bench_pipeline.sh` (N × `sample_ride_bike.mov` 1080p →
mux → queue → mlinfer (YOLOv8n fp16) → queue → mltiler → mlosd → fakesink,
no sync), Apple M5:

| change | 8 streams | 16 streams |
|---|---|---|
| baseline (one thread, mux 720p) | 259 fps total (32/stream) | ~287 (18/stream) |
| + queues between stages | 281 | |
| + per-frame concurrency in mlinfer (GCD) | 586 (73/stream) | 546 (34/stream) |
| + vDSP YOLO parser (0.45 → 0.046 ms) | 583 (CPU freed, same fps) | 549 |
| + Metal preprocessing (scaler=metal) | 569 / 559 at mux 1080p | **733 (46/stream)** |

Where the time went, and why each change helped:

- Raw YOLOv8n fp16 on the ANE is ~1.47 ms/frame (~680/s measured from
  Python). The baseline ran scale → predict → parse serially per frame, so
  ANE, CPU and scaler took turns. `dispatch_apply` over the batch overlaps
  them (each worker owns a scaler session and detection list; Core ML
  predictions run concurrently, the ANE serialises internally).
- With work overlapped, the hardware scaler became the limit (mux and
  mlinfer each scaled every frame, ~1150 scales/s total). Moving mlinfer's
  letterbox to a Metal kernel (`mlpreprocess.m`) leaves the scaler to the
  mux and uses the otherwise idle GPU. It also pads grey 114 and maps
  exactly through `MLNetworkInfo`: vs Ultralytics on the same frame, 10/10
  objects matched, mean |Δconf| 0.007 (VT path: 9/10, 0.041).
- 8 streams are now ANE-latency bound per batch (8 × ~1.5 ms); 16 streams
  keep the ANE busier, hence higher total throughput.

Not done yet (next candidates): cross-batch pipelining (submit batch k+1
while k finishes), a batch-N Core ML model, zero-copy display sink.

## mlurisrcbin (nvurisrcbin equivalent)

```
[rebuilt on reconnect]  rtsp://  rtspsrc -> rtph26Xdepay -> h26Xparse
                        others   urisourcebin parse-streams -> h26Xparse
[persistent]            mldec -> ghost "src"
```

- First H.264/HEVC video stream is decoded; others go to fakesinks (without
  the sink flag, or the pipeline's EOS would wait for them).
- The parser converts any packaging (byte-stream, avc3, hev1) to what
  mldec takes (avc / hvc1).
- Live URIs reconnect (new source chain, same src pad, downstream links
  untouched) on: child ERROR (swallowed, also from a source being torn
  down), EOS (let through the decoder so it drains its reorder queue,
  dropped at the decoder output), or no frame for `data-timeout` s, unless
  downstream is what blocks (a frame still held by the decoder's sink pad).
  Waits `reconnect-interval`, posts `ml-source-reconnect` with the reason (from
  the RTSP status: 401 is a wrong password, 404 a wrong path), gives up with one
  error after `reconnect-attempts` consecutive failures.
- A file without an H.264/HEVC video would end in fakesinks and never give a
  picture. If the decoder has no video 1 s after the list of streams came, that
  is an error: `no-video` or `video-unreadable`.
- rtspsrc falls back from UDP to TCP after its `timeout`, set to half of
  `data-timeout`: with the same 5 s, the watchdog restarted the connection
  before TCP was ever tried.
- LATENCY queries are answered by the bin itself (live, at least `latency`):
  they fail in a source that is not connected, and the mux would wait for
  that camera forever.
- Time base: rtspsrc runs with `buffer-mode=none` (RTP timestamps; the
  default "slave" mode jitters PTS by 10-20 ms and puts B-frames out of
  order). A reconnected source gets its own base time (= now, start-time
  NONE) so its jitterbuffer behaves like in a fresh pipeline (otherwise it
  hits the NPT stop of finite streams at once and sends EOS). Timestamps
  start at 0 with every connection, so at its first frame (also of the first
  connection) the bin's src pad gets an offset = running time then - the
  frame's: downstream sees continuous running time (no "late" frames in
  sync'ed sinks), and cameras that connect at different times share batches.
- mldec without DTS (RTP): holds `reorder_depth` frames, read from the SPS
  (`num_reorder_frames` / `max_num_reorder_pics`; 0 for baseline and for
  `pic_order_cnt_type` 2, common in IP cameras; DPB size from the level
  otherwise), and reports that delay as latency.
- Camera clocks (`mlclockdrift.c`, no GStreamer objects, tested on simulated
  cameras): with RTP timestamps nothing ties a stream to the pipeline clock.
  With one that is too slow, frames come later and later, at last by more than
  the latency. The display reports that upstream (QoS), and the decoder base
  class drops all of that camera's frames from then on. Of 8 cameras, 4 of
  them 1 % slow (cameras that count frames of a wrong length), those 4 were
  gone after 50 s and for good, without any error; of 8 slow ones, 1 to 2 fps
  of two were left.
  Every half second the most punctual frame's arrival is compared with its
  timestamp: late by more than 20 ms, the timestamps move at once; early,
  they move back at 5 % speed; a jump of more than a second is a clock that
  was set, and the first frame after it is taken as on time.
  - The arrival is the time the packet enters the jitterbuffer (a probe
    stamps it with a `GstReferenceTimestampMeta`, another one takes the last
    packet's off again before the depayloader). Measured at the decoder, the
    waiting of a busy pipeline would count as lateness: timestamps would move
    forward, which allows it to be later still.
  - Changes only happen with a frame that is displayed after all the earlier
    ones, so B-frames keep their order.
  - `buffer-mode=slave` does this in rtspsrc, but per packet and with the
    jitter of the network, hence `none` (above).
- Passwords: `self->uri` is never printed, `self->shown_uri` is
  (`ml_hide_passwords()`). rtspsrc and souphttpsrc put the address into their
  progress, error and `http-headers` messages (the last one has the login a
  second time, as a header): the bin rewrites those of its children. Giving
  rtspsrc `user-id`/`user-pw` instead was rejected: it then tries a wrong
  password several times per connection, and cameras lock the account.
- `tools/rtsp-test-server` fakes cameras (live pattern, with or without
  sound, or files) and their faults: a clock that is wrong or set while
  streaming, no UDP, a password. `tests/test_mlurisrcbin.c` runs eight at
  once, most of them with a problem. `tools/rtsp_demo.sh` = the grid demo on
  8 RTSP streams.

## Python bindings and packaging

- `bindings/python/mlstream`: pure Python (ctypes over `libmlstreammeta`,
  PyGObject for GStreamer). Struct layouts are mirrored in ctypes and
  checked against `ml_meta_abi_sizes()` at import. Buffers are reached with
  `hash(Gst.Buffer)` (the C pointer, as pyds does).
- Callbacks run in GObject closures and pad probes, where PyGObject prints
  an exception and goes on. `Pipeline` catches it, stops, and `run()` raises
  it.
- `Pipeline.run()` with `display=True` on macOS goes through
  `Gst.macos_main_simple()`: video sinks dispatch window work to the main
  thread and need the Cocoa event loop there, otherwise the sink stalls at
  its first frame (seen with osxvideosink and glimagesink).
- `scripts/install.sh`: release build, `meson install` with an install rpath
  to `<prefix>/lib`; default prefix `~/.local` puts the plugin in
  `~/.local/share/gstreamer-1.0/plugins`, which GStreamer scans by default.
  The Python package goes to `<prefix>/lib/mlstream/python` plus a `.pth`
  file for Homebrew's Python (PEP 668 forbids `pip install` there).

## Tests and CI

- `meson test -C build`: a minute, most of it `test_mlurisrcbin` waiting for
  fake cameras in real time. Suites: `core` (plain computation) and `media`
  (VideoToolbox, Metal).
- `.github/workflows/ci.yml` builds and runs both on a GitHub Mac, for pull
  requests and `main`. Homebrew has GStreamer bottles for macOS 26 only, hence
  `macos-26`. Those Macs are virtual machines without a Neural Engine, and
  other projects report valid H.264 being refused or decoded in the wrong
  colours there: a failure in `media` is a warning, only `core` and the build
  can fail the run. Run `media` on a real Mac before a release.
- Memory errors and data races: a build with
  `-Db_sanitize=address,undefined` or `-Db_sanitize=thread`, and
  `-Db_lundef=false`.

## Flows (mlnode)

Nodes wired together by the user in a flow file (`mlstream-flow`, `MLFlow`;
an app is to come). The
elements stay one straight chain, whatever the shape of the flow:

- **Wires are marks.** Every output port of a node has a number (0..63). A
  node marks the frames and objects it lets through with its port
  (`ml_object_meta_mark()`), the next one takes what has the marks of the
  ports wired to it (`in-marks`). A branch or a join is one more bit: no
  `tee`, no copy of pictures or metadata, and nothing is removed, so what
  went through every node can be read at the end of the chain.
- **Named values** belong to the node that made them. The chain has an order
  the flow does not have: a node of another branch may already have written a
  value of the same name. `upstream` limits a node to the values of the nodes
  before it. Lookup: the object, its parent, the frame.
- `MLFlowNode` (`libmlstreamflow`) is an abstract class with a registry, one
  file per node in `libs/mlstreamflow/nodes/`. The base class checks settings
  against the node's own description of them (`MLFlowNodeInfo`) and lets one
  call at a time into the node, so settings can change while it runs.
- `mlinfer`, `mltracker` and `mlosd` are nodes too (`in-marks`, `out-port`;
  all off by default, then nothing changes). What a model did not find must
  not look like what it did not look for: `mlinfer` notes on each frame which
  models ran (`ml_frame_meta_set_ran()`, by `unique-id`), and `mltracker`
  predicts the objects of those that did not. This also holds without a flow:
  two detectors at different `interval`s can share a tracker.
- Places (`roi`, `shapes`, lines and zones) are in 0..1 of the source's
  own picture (`MLFlowPlaces`), so they survive scaling, padding and tiling.
  `mltiler` keeps the size of the picture before tiling for this
  (`ml_frame_meta_get_picture_size()`).
- Two lines of text (`text-rows=auto`): an object under 3 times as wide as
  high is read whole and as two lines; two lines count as sure as the less
  sure one, and the surer reading wins. Three inputs instead of one, on tracked
  objects only once in `secondary-reinfer-interval` frames. `mltextrows.c`
  finds the lines in the brightness of the image: it cuts where it changes
  least along x, in the middle third of the box, and makes each line as wide as
  its text, as the model reads nothing on a line that is mostly empty.
- A model that looks into crops can find one thing in two of them, when the box of a
  bus reaches over the car before it. Only the one in the nearer box (it ends
  lower; if about equal, the smaller one) gets the mark of the node.
- In a flow the mux gives NV12 (`capsfilter`). Left alone it changes to BGRA when a
  `mltiler` follows, and models then see slightly other colours: what is saved would
  depend on whether there is a Show.
- Detect right before a ByteTrack Track runs with threshold 0.1. What is under
  its own score has no mark (`mark-threshold`), so no node takes it but this
  Track: for the low-score round only, never for a new track. If it goes on with
  a track it gets the mark of Track.
- `mlnode` runs one node. At EOS a node may still hold results that no
  picture can carry: they go downstream before EOS in the event
  `ml-late-rows`, as a buffer with metadata and no memory.
- What nodes tell each other and nobody else has a name that begins with a dot
  (`.event`: a line was crossed, a result of Best, a minute is over; Save and
  Send with `when: change` look for it). It is not in rows and not drawn.
- Settings can be hidden (`MLFlowSetting.hidden`): the plan fills them in from the
  rest of the flow, like the columns of a `.csv` or the `age` of the Track before
  a Best, and a file that has them is wrong.
- Save, Send and Python work outside of the pipeline's threads. Save has a thread and a queue
  with an end; when it is full the pipeline waits, so nothing is lost. Send
  has one, too, but drops the oldest, so nothing waits. At EOS `finish` waits
  until the queue is empty (Send: at most 8 s, and only while the other side
  answers). Python is a process per node, one line of JSON there and one back for
  each image over a socket (0.2 ms), in a process group of its own, so that what
  it started ends with it.
- Best keeps at most 8 different readings of a thing, each with its picture.
- `MLFlow` has three parts: `mlflow.c` reads the file, `mlflowplan.c` checks
  it and turns it into a list of elements with their properties,
  `mlflowrun.c` runs that. The list becomes a pipeline description, so
  `--describe` prints exactly what runs, and new settings are compared with
  it: what differs is set on the running elements if they allow it
  (`GST_PARAM_MUTABLE_PLAYING`), else `ml_flow_needs_restart()` says so.
- Everything about nodes is read at one place, after the last node and before
  `mltiler`, which changes boxes and repeats pictures. It costs nothing until
  a node is watched.
- `end: loop` and tests of a part are seeks with a flush: models stay loaded,
  and every element forgets its state on `FLUSH_STOP` (ids, caches, intervals,
  counts). A test is repeatable to the last digit.
- A thread with its own main loop looks after the pipeline
  (`mlrunner.c`, shared with `mlstream-app`), so an app needs no GLib loop.
- What can be wrong is one table (`mlflowissues.c`): code, title, what to do, kind
  of repair. A code that is not in it is a critical warning, so tests fail.
  Errors while it runs bring their code along: a node with
  `ml_flow_node_fail_error()`, an element in the details of its message
  (`ml-code`); only what has none is sorted by its GStreamer error.
- A node with `"off": true` has no element. Like `crop` it puts out the marks that
  come in.
- `mlstream-host` runs one flow for an application. Three threads: one reads
  commands, one writes answers, the main one works. A test waits for a slow
  application, a flow that just runs drops rows and pictures instead. When the
  input ends, or the parent process is gone, the flow stops like after Ctrl-C and
  files are closed; what hangs is cut off after 15 s.
- Pictures go to the application as IOSurfaces over a Mach port
  (`mlpictureport.c`), 3 at most on their way. The sender holds on to the last
  ones, or its pool would draw over them before the other side has taken them.
- Cameras in a flow have a leaky queue of 2 pictures in front of the muxer.
- Cost: six nodes on 8 x 1080p with DEIM-N and the tracker make no measurable
  difference (396 frames/s before, 399 with them, runs vary by 5 %).

## Known limits

- Max 16 frames per batch (GstBuffer memory limit). Hidden behind
  `ml_buffer_peek_pixel_buffer()`; can move to a single batch memory later.
- `gst_memory_map()` fails on planar formats (NV12/I420/P010) by design.
- Overload outside of flows: nothing skips frames when live cameras deliver
  more than the pipeline can do, they pile up in the jitterbuffers. 8 cameras at 30 fps with
  RT-DETR-L (91 of 240 frames/s): 39 s behind after a minute, and a synced
  display, which drops late frames, shows 0.3 fps although 8 to 12 per camera
  are processed. Flows drop the oldest (0.5 to 0.7 s behind with the same
  cameras and model).

## mltracker notes

- Core in `mltrackercore.c`, independent of GStreamer buffers (tested on
  synthetic scenes in `tests/test_tracker_core.c`); `gstmltracker.c` maps
  `MLObjectMeta` to it and back.
- ByteTrack association: high-score detections vs confirmed tracks (active
  and lost), then low-score detections vs the remaining active tracks, then
  high-score detections vs tentative tracks; leftovers start tracks. Greedy
  matching by IoU against the Kalman-predicted box, per model
  (`unique_component_id`) and per class unless `class-agnostic`: class 0 of
  one model has nothing to do with class 0 of another. With `class-agnostic`
  a track has the class with the largest sum of scores, and so have its objects.
- `algorithm=sort`: one round, high-score detections vs every track
  (confirmed or tentative) with `match-iou`. `algorithm=iou`: the same
  round without Kalman filter, the track's box is its last detection and
  frames without inference repeat it. The track life cycle (min-hits,
  max-age, ids) is the same for the three.
- Kalman filter on (cx, cy, w, h) with constant velocity; with the diagonal
  noise of SORT/ByteTrack the 8x8 filter is four independent 2x2 filters.
- The tracker never removes detections. Ids are assigned at confirmation
  (`min-hits`), count from 1 per source, and survive `max-age` frames
  without a match. Frames without inference (`infer_done` false and no
  objects) get the active tracks at their predicted position.
- State per `source_id`; reset when a source's `frame_num` goes back and on
  flush.
