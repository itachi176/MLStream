/*
 * Multi-object tracker core, independent of GStreamer buffers so it can be
 * tested on its own. Used by mltracker. Three algorithms:
 *
 *   ML_TRACKER_BYTETRACK (default), described below;
 *   ML_TRACKER_SORT: same Kalman filter, but one matching round: detections
 *     with score >= high_thresh against every track (no low-score round);
 *   ML_TRACKER_IOU: no motion model: a track's box is its last detection,
 *     matched by IoU (one round as SORT); on frames without detections the
 *     tracks are reported where they were last seen.
 *
 * ByteTrack, per source, each call is one frame:
 *   - every track is predicted one frame ahead (constant-velocity Kalman
 *     filter on centre x/y, width, height);
 *   - with detections: high-score detections are matched to the tracks
 *     (IoU against the predicted box, same model and class), then low-score
 *     ones to the tracks still unmatched (this keeps tracks through partial
 *     occlusion, when the detector's confidence drops), then new tracks
 *     start from the remaining high-score detections;
 *   - without detections (frame skipped by mlinfer's interval): the active
 *     tracks are reported at their predicted position.
 *
 * A track gets its id once confirmed (min_hits consecutive matches), ids
 * count from 1 per source. Tracks unmatched for more than max_age frames
 * are dropped; until then a reappearing object gets its old id back.
 */
#ifndef __ML_TRACKER_CORE_H__
#define __ML_TRACKER_CORE_H__

#include <glib.h>
#include <mlstream/mlbatchmeta.h>

G_BEGIN_DECLS

typedef enum {
  ML_TRACKER_BYTETRACK,
  ML_TRACKER_SORT,
  ML_TRACKER_IOU,
} MLTrackerAlgorithm;

typedef struct {
  MLTrackerAlgorithm algorithm;
  gfloat high_thresh;           /* first matching round, >= this score */
  gfloat low_thresh;            /* ByteTrack's second round: [low, high) */
  gfloat new_track_thresh;      /* unmatched detection starts a track */
  gfloat match_iou;             /* min IoU, first round */
  gfloat low_match_iou;         /* min IoU, second round */
  gfloat tentative_match_iou;   /* min IoU, unconfirmed tracks */
  guint max_age;                /* frames a lost track is kept */
  guint min_hits;               /* matches before a track gets its id */
  /* match across classes of the same model; a track is then of the class that
   * its detections had most (sum of scores) */
  gboolean class_agnostic;
} MLTrackerParams;

void ml_tracker_params_init (MLTrackerParams *p);

typedef struct {
  MLRect rect;
  gfloat score;
  gint class_id;
  /* copied into the track, returned with its predicted objects */
  const gchar *label;
  gint component_id;            /* model: tracks never change it */
  gboolean weak;                /* below high_thresh whatever its score */
} MLTrackerDet;

typedef struct {
  /* index into the detections passed in, -1 for a predicted-only object
   * (its model did not look at the frame) */
  gint det_index;
  guint64 id;                   /* ML_UNTRACKED_OBJECT_ID: no track (yet) */
  MLRect rect;                  /* filtered box (or the detection's) */
  gfloat score;                 /* track's last detection score */
  gint class_id;
  /* of the track (class_agnostic, or predicted objects) or the detection;
   * valid until the next update of this source */
  const gchar *label;
  gint component_id;
} MLTrackerOut;

typedef struct _MLTrackerCore MLTrackerCore;

MLTrackerCore *ml_tracker_core_new (const MLTrackerParams *params);
void ml_tracker_core_free (MLTrackerCore *core);

/* Did this model look at the frame? (Several can feed one tracker, each at
 * its own interval.) TRUE for every model with a detection in the frame. */
typedef gboolean (*MLTrackerRanFunc) (gint component_id, gpointer user_data);

/* One frame of source_id. `out` gets one entry per detection (same order),
 * then the active confirmed tracks of the models that did not look. */
void ml_tracker_core_update_models (MLTrackerCore *core, guint source_id,
    const MLTrackerDet *dets, guint n_dets, MLTrackerRanFunc ran,
    gpointer user_data, GArray *out);
/* The same with one answer for all: without has_detections, `dets` is not
 * looked at. */
void ml_tracker_core_update (MLTrackerCore *core, guint source_id,
    const MLTrackerDet *dets, guint n_dets, gboolean has_detections,
    GArray *out);

void ml_tracker_core_reset_source (MLTrackerCore *core, guint source_id);
void ml_tracker_core_reset (MLTrackerCore *core);

/* Tracks currently kept for a source (active + lost), for tests/stats. */
guint ml_tracker_core_num_tracks (MLTrackerCore *core, guint source_id);

gfloat ml_rect_iou (const MLRect *a, const MLRect *b);

G_END_DECLS

#endif /* __ML_TRACKER_CORE_H__ */
