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
   `ml_buffer_peek_pixel_buffer(buf, frame->batch_id)` — never index memories
   directly, so the storage layout can change later.
3. **Zero-copy.** Frames stay in IOSurface-backed, Metal-compatible
   CVPixelBuffers. CPU mapping is only for debugging / packed formats.
4. **Elements communicate only through metadata.** Frame/object structs come
   from a global thread-safe pool (no malloc per detection in steady state).
5. **Meta survives buffer copies** (deep copy, parent pointers remapped);
   it is dropped by geometric transforms (scale), which must re-create it.

## Libraries

- `libmlstreammeta` — `mlstream/mlbatchmeta.h`
- `libmlstreammemory` — `mlstream/mlpixelbuffermemory.h`
  (wrap / alloc / pool / GstVideoFormat ↔ OSType)

## Roadmap

| # | Step | Status |
|---|------|--------|
| 2 | meson, `libmlstreammeta`, `MLPixelBufferMemory`, tests | done |
| 3 | `mldec` (VideoToolbox → MLPixelBufferMemory) + `mldownload` | done |
| 4 | `mlstreammux` (8 → batch, timeout, per-stream EOS) + `mlupload` | done |
| 5 | `mltiler` + sink — 8-video grid, no AI (skeleton milestone) | done |
| 6 | `mlinfer` + Vision backend | next |
| 7 | `mlosd` | |
| 8 | Core ML batch backend + Metal preprocess + async | |
| 9 | `mltracker`, `interval` | |
| 10 | demux, RTSP, SGIE, msgbroker, Swift API | |

## mldec notes

- VideoToolbox returns frames in **decode order** (`EnableTemporalProcessing`
  is not honoured). mldec reorders: a decoded frame with PTS P is pushed once
  a frame with DTS >= P has been submitted. Without DTS, decode order.
- Synchronous decode on the streaming thread; one pipeline/thread per stream.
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
  `batched-push-timeout` (µs, via `gst_aggregator_set_latency`).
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
  shrinks), so an ended/missing stream leaves a black tile. Auto layout:
  `cols = ceil(sqrt(n))`, `rows = ceil(n / cols)` (8 → 3x3); `rows`/`columns`
  override. `show-source=N` shows one source full frame (changeable while
  playing).
- Metal compute, zero-copy via `CVMetalTextureCache`: one clear pass, one
  dispatch per tile (bilinear + YCbCr→RGB using the buffer's
  `kCVImageBufferYCbCrMatrixKey`, BT.709 default, video/full range from the
  pixel format). Shaders are compiled at runtime from source (no `.metal`
  build step). Synchronous (`waitUntilCompleted`) for now.
- Meta: all frames kept with `batch_id = 0`, pipeline size = output size,
  object rects mapped into their tile; frames without a tile are removed.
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

## Known limits

- Max 16 frames per batch (GstBuffer memory limit). Hidden behind
  `ml_buffer_peek_pixel_buffer()`; can move to a single batch memory later.
- `gst_memory_map()` fails on planar formats (NV12/I420/P010) by design.
