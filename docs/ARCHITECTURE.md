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
| 3 | `mldec` (VideoToolbox → MLPixelBufferMemory) | next |
| 4 | `mlstreammux` (8 → batch, timeout, per-stream EOS) | |
| 5 | `mltiler` + sink — 8-video grid, no AI (skeleton milestone) | |
| 6 | `mlinfer` + Vision backend | |
| 7 | `mlosd` | |
| 8 | Core ML batch backend + Metal preprocess + async | |
| 9 | `mltracker`, `interval` | |
| 10 | demux, RTSP, SGIE, msgbroker, Swift API | |

## Known limits

- Max 16 frames per batch (GstBuffer memory limit). Hidden behind
  `ml_buffer_peek_pixel_buffer()`; can move to a single batch memory later.
- `gst_memory_map()` fails on planar formats (NV12/I420/P010) by design.
