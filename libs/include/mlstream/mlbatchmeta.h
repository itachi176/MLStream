/*
 * MLStream batch metadata.
 *
 * Hierarchy (modelled after DeepStream's NvDsBatchMeta):
 *
 *   GstBuffer (one batch, N GstMemory = N frames)
 *     └── MLBatchMeta
 *           └── MLFrameMeta[]   (one per frame, batch_id = memory index)
 *                 └── MLObjectMeta[]  (detections / tracked objects)
 *
 * Every pipeline buffer after mlstreammux carries exactly one MLBatchMeta,
 * even when batch-size == 1. Plugins never talk to each other directly;
 * they only read/write this metadata.
 *
 * Frame and object structs come from a process-wide pool, so steady-state
 * operation does not malloc per detection.
 *
 * Thread-safety: the pool is thread-safe. A given MLBatchMeta is NOT; it is
 * owned by whichever element currently holds the buffer (normal GStreamer
 * buffer ownership rules apply).
 */
#ifndef __ML_BATCH_META_H__
#define __ML_BATCH_META_H__

#include <gst/gst.h>

G_BEGIN_DECLS

/* Upper bound on frames per batch (limited by GstBuffer's memory count). */
#define ML_MAX_BATCH_SIZE 16
#define ML_MAX_LABEL_SIZE 128
/* object_id value for objects that have not been assigned a track. */
#define ML_UNTRACKED_OBJECT_ID G_MAXUINT64
/* batch_id value for frames not yet bound to a memory index. */
#define ML_INVALID_BATCH_ID G_MAXUINT

typedef struct _MLBatchMeta MLBatchMeta;
typedef struct _MLFrameMeta MLFrameMeta;
typedef struct _MLObjectMeta MLObjectMeta;

/* Rectangle in pixels of the pipeline (muxer output) frame. */
typedef struct {
  gfloat left;
  gfloat top;
  gfloat width;
  gfloat height;
} MLRect;

struct _MLObjectMeta {
  /* Owning frame; set by ml_frame_meta_add_object(). */
  MLFrameMeta *frame;
  /* Parent object (e.g. secondary inference on a crop). May be NULL. */
  MLObjectMeta *parent;

  /* Id of the element instance that created this object (mlinfer unique-id). */
  gint unique_component_id;
  gint class_id;
  /* Track id assigned by mltracker, or ML_UNTRACKED_OBJECT_ID. */
  guint64 object_id;
  gfloat confidence;
  gfloat tracker_confidence;

  /* Final box (after tracker smoothing, if any). */
  MLRect rect;
  /* Raw box as produced by the detector. */
  MLRect detector_rect;

  gchar label[ML_MAX_LABEL_SIZE];

  /*< private >*/
  gpointer _reserved[8];
};

struct _MLFrameMeta {
  /* Owning batch; set on acquire. */
  MLBatchMeta *batch;
  /* Index of this frame's GstMemory inside the batch buffer. */
  guint batch_id;
  /* Muxer sink pad index the frame arrived on. */
  guint pad_index;
  /* Application-level source/camera id. */
  guint source_id;
  /* Running frame number for this source. After mltiler the same frame can
   * come again (same frame_num and pts): the source had no newer one. */
  gint64 frame_num;
  GstClockTime pts;

  /* Resolution at muxer input. */
  guint source_width;
  guint source_height;
  /* Resolution at muxer output (what rects are expressed in). */
  guint pipeline_width;
  guint pipeline_height;

  /* TRUE if a primary inference ran on this frame (vs. skipped by interval). */
  gboolean infer_done;

  /* Where this frame is drawn on surface batch_id. All zero = the whole
   * surface (batches); mltiler sets it to the frame's tile. */
  MLRect surface_rect;

  /*< private >*/
  GPtrArray *_objects;
  gpointer _reserved[8];
};

struct _MLBatchMeta {
  GstMeta meta;
  guint max_frames;

  /*< private >*/
  GPtrArray *_frames;
};

GType ml_batch_meta_api_get_type (void);
const GstMetaInfo *ml_batch_meta_get_info (void);
#define ML_BATCH_META_API_TYPE (ml_batch_meta_api_get_type ())
#define ML_BATCH_META_INFO (ml_batch_meta_get_info ())

/* ---- Buffer level ------------------------------------------------------ */

/* Attach a new, empty batch meta. Buffer must be writable and must not
 * already carry one. max_frames in [1, ML_MAX_BATCH_SIZE]. */
MLBatchMeta *ml_buffer_add_batch_meta (GstBuffer *buffer, guint max_frames);
MLBatchMeta *ml_buffer_get_batch_meta (GstBuffer *buffer);

/* ---- Frames ------------------------------------------------------------ */

/* Get a zeroed frame from the pool (batch_id = ML_INVALID_BATCH_ID). */
MLFrameMeta *ml_batch_meta_acquire_frame (MLBatchMeta *batch);
/* Append frame to batch. If frame->batch_id is ML_INVALID_BATCH_ID it is set
 * to the frame's position. Returns FALSE if the batch is full. */
gboolean ml_batch_meta_add_frame (MLBatchMeta *batch, MLFrameMeta *frame);
/* Remove frame from batch and return it (and its objects) to the pool. */
void ml_batch_meta_remove_frame (MLBatchMeta *batch, MLFrameMeta *frame);
/* Return an acquired frame that was never added. */
void ml_batch_meta_release_frame (MLFrameMeta *frame);
/* Append a deep copy of a frame (of any batch), with its objects and
 * classifications. Returns the copy, NULL if the batch is full. */
MLFrameMeta *ml_batch_meta_copy_frame (MLBatchMeta *batch,
    const MLFrameMeta *frame);

guint ml_batch_meta_get_num_frames (const MLBatchMeta *batch);
MLFrameMeta *ml_batch_meta_get_frame (const MLBatchMeta *batch, guint index);
/* Find the frame bound to a given memory index, or NULL. */
MLFrameMeta *ml_batch_meta_find_frame_by_batch_id (const MLBatchMeta *batch,
    guint batch_id);

/* ---- Objects ----------------------------------------------------------- */

/* Get a zeroed object from the pool (class_id = -1, untracked). */
MLObjectMeta *ml_batch_meta_acquire_object (MLBatchMeta *batch);
void ml_frame_meta_add_object (MLFrameMeta *frame, MLObjectMeta *object);
/* Remove object from frame and return it to the pool. Children pointing at
 * it get parent = NULL. */
void ml_frame_meta_remove_object (MLFrameMeta *frame, MLObjectMeta *object);
void ml_frame_meta_clear_objects (MLFrameMeta *frame);
/* Return an acquired object that was never added. */
void ml_batch_meta_release_object (MLObjectMeta *object);

guint ml_frame_meta_get_num_objects (const MLFrameMeta *frame);
MLObjectMeta *ml_frame_meta_get_object (const MLFrameMeta *frame, guint index);

void ml_object_meta_set_label (MLObjectMeta *object, const gchar *label);

/* ---- Classifications ---------------------------------------------------- */

/* Result of a classifier (mlinfer network-type=classifier): on an object
 * (secondary, e.g. vehicle colour) or on a whole frame (primary, e.g.
 * scene). A classifier may add several (top-k, multi-label). */
typedef struct {
  gint unique_component_id;     /* mlinfer unique-id of the classifier */
  gint class_id;
  gfloat confidence;
  gchar label[ML_MAX_LABEL_SIZE];
} MLClassification;

void ml_object_meta_add_classification (MLObjectMeta *object,
    const MLClassification *c);
guint ml_object_meta_get_num_classifications (const MLObjectMeta *object);
const MLClassification *ml_object_meta_get_classification
    (const MLObjectMeta *object, guint index);
/* Remove the classifications of one component (-1: all). */
void ml_object_meta_clear_classifications (MLObjectMeta *object,
    gint unique_component_id);

void ml_frame_meta_add_classification (MLFrameMeta *frame,
    const MLClassification *c);
guint ml_frame_meta_get_num_classifications (const MLFrameMeta *frame);
const MLClassification *ml_frame_meta_get_classification
    (const MLFrameMeta *frame, guint index);
void ml_frame_meta_clear_classifications (MLFrameMeta *frame,
    gint unique_component_id);

/* ---- Diagnostics ------------------------------------------------------- */

/* Number of structs currently idle in the global pool. */
void ml_meta_pool_get_stats (guint *free_frames, guint *free_objects);

/* sizeof of the public structs, for language bindings that mirror them
 * (the Python package checks these at import). */
void ml_meta_abi_sizes (gsize *batch, gsize *frame, gsize *object);

G_END_DECLS

#endif /* __ML_BATCH_META_H__ */
