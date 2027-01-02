/*
 * mltracker: gives detected objects a persistent id across frames
 * (MLStream's nvtracker).
 *
 *   ... ! mlinfer ! mltracker ! mltiler ! mlosd ! ...
 *
 * In place on batches, metadata only (any caps, pixels untouched). For each
 * frame of the batch, per source (algorithm=bytetrack|sort|iou, see
 * mltrackercore.h):
 *   - objects that belong to a confirmed track get MLObjectMeta.object_id
 *     (counting from 1 per source), rect = the filtered box and
 *     tracker_confidence; detector_rect keeps the detector's box;
 *   - objects without a track (first sighting, low score) are left as they
 *     are, object_id = ML_UNTRACKED_OBJECT_ID; nothing is removed;
 *   - on frames mlinfer skipped (interval), objects are added at the
 *     predicted position of every active track, so boxes and ids stay on
 *     screen and downstream analytics see every frame. Several models can
 *     feed one tracker, each at its own interval: only the tracks of those
 *     that skipped the frame are predicted.
 *
 * In a flow (docs/FLOW_CONTRACT.md) it tracks the objects that have a mark
 * of in-marks and marks what goes on, predicted objects too, with out-port.
 *
 * Track state is per source; it is reset when a source's frame numbers go
 * back (stream restarted) and on flush.
 */
#include "gstmltracker.h"

#include <mlstream/mlbatchmeta.h>

GST_DEBUG_CATEGORY_STATIC (gst_ml_tracker_debug);
#define GST_CAT_DEFAULT gst_ml_tracker_debug

enum {
  PROP_0,
  PROP_ALGORITHM,
  PROP_HIGH_THRESH,
  PROP_LOW_THRESH,
  PROP_NEW_TRACK_THRESH,
  PROP_MATCH_IOU,
  PROP_MAX_AGE,
  PROP_MIN_HITS,
  PROP_CLASS_AGNOSTIC,
  PROP_IN_MARKS,
  PROP_OUT_PORT,
};

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE ("sink",
    GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);
static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE ("src",
    GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

G_DEFINE_TYPE (GstMLTracker, gst_ml_tracker, GST_TYPE_BASE_TRANSFORM);

#define GST_TYPE_ML_TRACKER_ALGORITHM (gst_ml_tracker_algorithm_get_type ())
static GType
gst_ml_tracker_algorithm_get_type (void)
{
  static GType type = 0;
  static const GEnumValue values[] = {
    {ML_TRACKER_BYTETRACK, "ByteTrack: Kalman filter, high then low score "
          "matching (best through occlusion)", "bytetrack"},
    {ML_TRACKER_SORT, "SORT: Kalman filter, one IoU matching round", "sort"},
    {ML_TRACKER_IOU, "IOU: no motion model, IoU with the last detection "
          "(cheapest, needs high fps)", "iou"},
    {0, NULL, NULL}
  };

  if (g_once_init_enter (&type)) {
    GType t = g_enum_register_static ("GstMLTrackerAlgorithm", values);
    g_once_init_leave (&type, t);
  }
  return type;
}

typedef struct {
  GstMLTracker *self;
  const MLFrameMeta *frame;
  gboolean in;                  /* the frame came to this node */
} Looked;

static gboolean
model_looked (gint component_id, gpointer user_data)
{
  const Looked *l = user_data;
  const GstMLTracker *self = l->self;

  if (!l->in)
    return FALSE;
  for (guint i = 0; i < self->dets->len; i++)
    if (g_array_index (self->dets, MLTrackerDet, i).component_id ==
        component_id)
      return TRUE;
  if (component_id >= 0 && component_id < 64 &&
      (self->reporting & ML_PORT_MASK (component_id)))
    return ml_frame_meta_has_ran (l->frame, ML_PORT_MASK (component_id));
  /* objects from elsewhere, e.g. added in Python */
  return l->frame->infer_done || ml_frame_meta_get_num_objects (l->frame) > 0;
}

/* The model right before this one found it, but was not sure enough to let it
 * through (mlinfer mark-threshold). It can still continue a track. */
static gboolean
is_weak (const GstMLTracker *self, const MLObjectMeta *o)
{
  gint node = o->unique_component_id;
  return !o->parent && node >= 0 && node < 64 && (self->in_marks &
      ML_PORT_MASK (node)) && self->params.algorithm == ML_TRACKER_BYTETRACK;
}

static void
track_frame (GstMLTracker *self, MLFrameMeta *f)
{
  guint n = ml_frame_meta_get_num_objects (f);
  gpointer last;
  gint64 next;
  Looked looked = { self, f,
    !self->in_marks || ml_frame_meta_has_mark (f, self->in_marks)
  };

  self->reporting |= ml_frame_meta_get_ran (f);

  /* frame numbers going back: the source restarted */
  if (g_hash_table_lookup_extended (self->last_frame,
          GUINT_TO_POINTER (f->source_id), NULL, &last) &&
      f->frame_num < (gint64) GPOINTER_TO_SIZE (last) - 1) {
    GST_INFO_OBJECT (self, "source %u restarted: tracks reset", f->source_id);
    ml_tracker_core_reset_source (self->core, f->source_id);
  }
  next = f->frame_num + 1;
  g_hash_table_insert (self->last_frame, GUINT_TO_POINTER (f->source_id),
      GSIZE_TO_POINTER ((gsize) MAX (next, 0)));

  g_array_set_size (self->dets, 0);
  g_ptr_array_set_size (self->objs, 0);
  for (guint i = 0; looked.in && i < n; i++) {
    MLObjectMeta *o = ml_frame_meta_get_object (f, i);
    MLTrackerDet d = { 0 };

    if (self->in_marks && !ml_object_meta_has_mark (o, self->in_marks)) {
      if (!is_weak (self, o))
        continue;
      d.weak = TRUE;
    } else if (self->out_port >= 0) {
      ml_object_meta_mark (o, self->out_port);
    }
    if (o->parent)              /* secondary results ride on their parent */
      continue;
    d.rect = o->detector_rect.width > 0 ? o->detector_rect : o->rect;
    d.score = o->confidence;
    d.class_id = o->class_id;
    d.label = o->label;
    d.component_id = o->unique_component_id;
    g_array_append_val (self->dets, d);
    g_ptr_array_add (self->objs, o);
  }

  ml_tracker_core_update_models (self->core, f->source_id,
      (MLTrackerDet *) self->dets->data, self->dets->len, model_looked,
      &looked, self->out);
  if (!looked.in)               /* tracks only get older */
    return;
  if (self->out_port >= 0)
    ml_frame_meta_mark (f, self->out_port);

  for (guint i = 0; i < self->out->len; i++) {
    const MLTrackerOut *t = &g_array_index (self->out, MLTrackerOut, i);
    MLObjectMeta *o;

    if (t->det_index >= 0) {
      o = g_ptr_array_index (self->objs, t->det_index);
      if (o->detector_rect.width <= 0)
        o->detector_rect = o->rect;
      if (t->id != ML_UNTRACKED_OBJECT_ID) {
        o->object_id = t->id;
        o->rect = t->rect;
        o->tracker_confidence = t->score;
        if (self->params.class_agnostic) {
          o->class_id = t->class_id;
          ml_object_meta_set_label (o, t->label);
        }
        if (self->out_port >= 0)        /* also a weak one */
          ml_object_meta_mark (o, self->out_port);
      }
      continue;
    }
    /* predicted object: its model skipped the frame */
    o = ml_batch_meta_acquire_object (f->batch);
    o->unique_component_id = t->component_id;
    o->class_id = t->class_id;
    o->object_id = t->id;
    o->confidence = t->score;
    o->tracker_confidence = t->score;
    o->rect = t->rect;
    o->detector_rect = (MLRect) { 0, 0, 0, 0 };
    ml_object_meta_set_label (o, t->label);
    if (self->out_port >= 0)
      ml_object_meta_mark (o, self->out_port);
    ml_frame_meta_add_object (f, o);
  }
}

static GstFlowReturn
gst_ml_tracker_transform_ip (GstBaseTransform *trans, GstBuffer *buf)
{
  GstMLTracker *self = GST_ML_TRACKER (trans);
  MLBatchMeta *batch = ml_buffer_get_batch_meta (buf);

  if (!batch)
    return GST_FLOW_OK;
  for (guint i = 0; i < ml_batch_meta_get_num_frames (batch); i++)
    track_frame (self, ml_batch_meta_get_frame (batch, i));
  return GST_FLOW_OK;
}

static gboolean
gst_ml_tracker_start (GstBaseTransform *trans)
{
  GstMLTracker *self = GST_ML_TRACKER (trans);
  MLTrackerParams p;

  GST_OBJECT_LOCK (self);
  p = self->params;
  GST_OBJECT_UNLOCK (self);
  self->core = ml_tracker_core_new (&p);
  self->reporting = 0;
  g_hash_table_remove_all (self->last_frame);
  return TRUE;
}

static gboolean
gst_ml_tracker_stop (GstBaseTransform *trans)
{
  GstMLTracker *self = GST_ML_TRACKER (trans);

  g_clear_pointer (&self->core, ml_tracker_core_free);
  return TRUE;
}

static gboolean
gst_ml_tracker_sink_event (GstBaseTransform *trans, GstEvent *event)
{
  GstMLTracker *self = GST_ML_TRACKER (trans);

  if (GST_EVENT_TYPE (event) == GST_EVENT_FLUSH_STOP && self->core) {
    ml_tracker_core_reset (self->core);
    g_hash_table_remove_all (self->last_frame);
  }
  return GST_BASE_TRANSFORM_CLASS (gst_ml_tracker_parent_class)->sink_event
      (trans, event);
}

static void
gst_ml_tracker_set_property (GObject *object, guint prop_id,
    const GValue *value, GParamSpec *pspec)
{
  GstMLTracker *self = GST_ML_TRACKER (object);

  GST_OBJECT_LOCK (self);
  switch (prop_id) {
    case PROP_ALGORITHM:
      self->params.algorithm = g_value_get_enum (value);
      break;
    case PROP_HIGH_THRESH:
      self->params.high_thresh = g_value_get_float (value);
      break;
    case PROP_LOW_THRESH:
      self->params.low_thresh = g_value_get_float (value);
      break;
    case PROP_NEW_TRACK_THRESH:
      self->params.new_track_thresh = g_value_get_float (value);
      break;
    case PROP_MATCH_IOU:
      self->params.match_iou = g_value_get_float (value);
      break;
    case PROP_MAX_AGE:
      self->params.max_age = g_value_get_uint (value);
      break;
    case PROP_MIN_HITS:
      self->params.min_hits = g_value_get_uint (value);
      break;
    case PROP_CLASS_AGNOSTIC:
      self->params.class_agnostic = g_value_get_boolean (value);
      break;
    case PROP_IN_MARKS:
      self->in_marks = g_value_get_uint64 (value);
      break;
    case PROP_OUT_PORT:
      self->out_port = g_value_get_int (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
  }
  GST_OBJECT_UNLOCK (self);
}

static void
gst_ml_tracker_get_property (GObject *object, guint prop_id, GValue *value,
    GParamSpec *pspec)
{
  GstMLTracker *self = GST_ML_TRACKER (object);

  GST_OBJECT_LOCK (self);
  switch (prop_id) {
    case PROP_ALGORITHM:
      g_value_set_enum (value, self->params.algorithm);
      break;
    case PROP_HIGH_THRESH:
      g_value_set_float (value, self->params.high_thresh);
      break;
    case PROP_LOW_THRESH:
      g_value_set_float (value, self->params.low_thresh);
      break;
    case PROP_NEW_TRACK_THRESH:
      g_value_set_float (value, self->params.new_track_thresh);
      break;
    case PROP_MATCH_IOU:
      g_value_set_float (value, self->params.match_iou);
      break;
    case PROP_MAX_AGE:
      g_value_set_uint (value, self->params.max_age);
      break;
    case PROP_MIN_HITS:
      g_value_set_uint (value, self->params.min_hits);
      break;
    case PROP_CLASS_AGNOSTIC:
      g_value_set_boolean (value, self->params.class_agnostic);
      break;
    case PROP_IN_MARKS:
      g_value_set_uint64 (value, self->in_marks);
      break;
    case PROP_OUT_PORT:
      g_value_set_int (value, self->out_port);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
  }
  GST_OBJECT_UNLOCK (self);
}

static void
gst_ml_tracker_finalize (GObject *object)
{
  GstMLTracker *self = GST_ML_TRACKER (object);

  ml_tracker_core_free (self->core);
  g_hash_table_destroy (self->last_frame);
  g_array_unref (self->dets);
  g_ptr_array_unref (self->objs);
  g_array_unref (self->out);
  G_OBJECT_CLASS (gst_ml_tracker_parent_class)->finalize (object);
}

static void
gst_ml_tracker_class_init (GstMLTrackerClass *klass)
{
  GObjectClass *gobject_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);
  GstBaseTransformClass *trans_class = GST_BASE_TRANSFORM_CLASS (klass);
  const GParamFlags flags = G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
      GST_PARAM_MUTABLE_READY;
  MLTrackerParams d;

  ml_tracker_params_init (&d);
  GST_DEBUG_CATEGORY_INIT (gst_ml_tracker_debug, "mltracker", 0,
      "MLStream multi-object tracker");

  gobject_class->set_property = gst_ml_tracker_set_property;
  gobject_class->get_property = gst_ml_tracker_get_property;
  gobject_class->finalize = gst_ml_tracker_finalize;

  g_object_class_install_property (gobject_class, PROP_ALGORITHM,
      g_param_spec_enum ("algorithm", "Algorithm", "Tracking algorithm",
          GST_TYPE_ML_TRACKER_ALGORITHM, d.algorithm, flags));
  g_object_class_install_property (gobject_class, PROP_HIGH_THRESH,
      g_param_spec_float ("track-high-thresh", "High threshold",
          "Detections with at least this score are matched first and can "
          "start tracks", 0.0f, 1.0f, d.high_thresh, flags));
  g_object_class_install_property (gobject_class, PROP_LOW_THRESH,
      g_param_spec_float ("track-low-thresh", "Low threshold",
          "Detections between this and track-high-thresh only extend "
          "existing tracks (bytetrack only; needs a detector threshold "
          "below track-high-thresh)", 0.0f, 1.0f, d.low_thresh, flags));
  g_object_class_install_property (gobject_class, PROP_NEW_TRACK_THRESH,
      g_param_spec_float ("new-track-thresh", "New track threshold",
          "Minimum score of an unmatched detection to start a track",
          0.0f, 1.0f, d.new_track_thresh, flags));
  g_object_class_install_property (gobject_class, PROP_MATCH_IOU,
      g_param_spec_float ("match-iou", "Match IoU",
          "Minimum IoU between a track's predicted box and a detection",
          0.0f, 1.0f, d.match_iou, flags));
  g_object_class_install_property (gobject_class, PROP_MAX_AGE,
      g_param_spec_uint ("max-age", "Max age",
          "Frames a track is kept without a match (its object gets the "
          "same id back if it reappears)", 0, 10000, d.max_age, flags));
  g_object_class_install_property (gobject_class, PROP_MIN_HITS,
      g_param_spec_uint ("min-hits", "Min hits",
          "Consecutive matches before a track gets its id", 1, 100,
          d.min_hits, flags));
  g_object_class_install_property (gobject_class, PROP_CLASS_AGNOSTIC,
      g_param_spec_boolean ("class-agnostic", "Class agnostic",
          "Match detections to tracks of any class of the same model; an "
          "object with an id then gets the class that it had most",
          d.class_agnostic, flags));
  g_object_class_install_property (gobject_class, PROP_IN_MARKS,
      g_param_spec_uint64 ("in-marks", "In marks",
          "Track the objects with one of these marks (bit N: output port N "
          "of an earlier node of a flow; 0: every object)", 0, G_MAXUINT64,
          0, flags));
  g_object_class_install_property (gobject_class, PROP_OUT_PORT,
      g_param_spec_int ("out-port", "Out port",
          "Mark what goes on with this output port, unique in the flow (-1: "
          "no marks)", -1, 63, -1, flags));

  gst_element_class_add_static_pad_template (element_class, &sink_template);
  gst_element_class_add_static_pad_template (element_class, &src_template);
  gst_element_class_set_static_metadata (element_class,
      "MLStream tracker", "Filter/Analyzer/Video",
      "Multi-object tracker (ByteTrack, SORT, IOU): persistent object ids in "
      "MLBatchMeta (like nvtracker)", "MLStream");

  trans_class->passthrough_on_same_caps = FALSE;
  trans_class->transform_ip = GST_DEBUG_FUNCPTR (gst_ml_tracker_transform_ip);
  trans_class->start = GST_DEBUG_FUNCPTR (gst_ml_tracker_start);
  trans_class->stop = GST_DEBUG_FUNCPTR (gst_ml_tracker_stop);
  trans_class->sink_event = GST_DEBUG_FUNCPTR (gst_ml_tracker_sink_event);
}

static void
gst_ml_tracker_init (GstMLTracker *self)
{
  ml_tracker_params_init (&self->params);
  self->out_port = -1;
  self->last_frame = g_hash_table_new (g_direct_hash, g_direct_equal);
  self->dets = g_array_new (FALSE, FALSE, sizeof (MLTrackerDet));
  self->objs = g_ptr_array_new ();
  self->out = g_array_new (FALSE, FALSE, sizeof (MLTrackerOut));
  gst_base_transform_set_in_place (GST_BASE_TRANSFORM (self), TRUE);
}
