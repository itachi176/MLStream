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
| 4 | `mlstreammux` (8 → batch, timeout, per-stream EOS) | next |
| 5 | `mltiler` + sink — 8-video grid, no AI (skeleton milestone) | |
| 6 | `mlinfer` + Vision backend | |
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

## Known limits

- Max 16 frames per batch (GstBuffer memory limit). Hidden behind
  `ml_buffer_peek_pixel_buffer()`; can move to a single batch memory later.
- `gst_memory_map()` fails on planar formats (NV12/I420/P010) by design.
