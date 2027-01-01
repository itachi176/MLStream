/*
 * mlnode: runs one node of a flow (MLFlowNode, mlstream/mlflownode.h).
 *
 *   ... ! mlinfer ! mlnode type=filter out-port=1
 *           settings="{\"if\":[{\"f\":\"name\",\"op\":\"=\",\"v\":\"car\"}]}" ! ...
 *
 * (GStreamer's pipeline descriptions know double quotes only.)
 *
 * In place on batches, metadata only (any caps, pixels untouched). The wires
 * of the flow are marks (mlbatchmeta.h): the node gets the frames and objects
 * that have a mark of in-marks, and marks what goes on with out-port. A flow
 * of any shape is one straight chain of elements.
 *
 * Results that a node still holds when the stream ends have no picture to
 * travel with. They go downstream in an event before EOS, "ml-late-rows",
 * with a buffer that has metadata and no memory; the next mlnode takes them
 * like any frame, other elements hand the event on.
 */
#include "gstmlnode.h"

#include <mlstream/mlpixelbuffermemory.h>

GST_DEBUG_CATEGORY_STATIC (gst_ml_node_debug);
#define GST_CAT_DEFAULT gst_ml_node_debug

#define LATE_ROWS "ml-late-rows"

enum {
  PROP_0,
  PROP_TYPE,
  PROP_SETTINGS,
  PROP_IN_MARKS,
  PROP_UPSTREAM,
  PROP_OUT_PORT,
  PROP_NODE,
};

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE ("sink",
    GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);
static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE ("src",
    GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

G_DEFINE_TYPE (GstMLNode, gst_ml_node, GST_TYPE_BASE_TRANSFORM);

static void
run_batch (GstMLNode *self, GstBuffer *buf, GstClockTime running_time)
{
  MLBatchMeta *batch = ml_buffer_get_batch_meta (buf);

  for (guint i = 0; batch && i < ml_batch_meta_get_num_frames (batch); i++) {
    MLFrameMeta *f = ml_batch_meta_get_frame (batch, i);
    MLFlowFrame frame = {
      .meta = f,
      .pixels = ml_buffer_peek_pixel_buffer (buf, f->batch_id),
      .running_time = running_time,
      .video_time = ml_frame_meta_get_video_time (f),
      .wall_time = ml_frame_meta_get_wall_time (f),
      .rows = self->rows,
      .port = self->out_port,
      .upstream = self->upstream,
    };

    if (self->in_marks && !ml_frame_meta_has_mark (f, self->in_marks))
      continue;
    g_ptr_array_set_size (self->rows, 0);
    for (guint k = 0; k < ml_frame_meta_get_num_objects (f); k++) {
      MLObjectMeta *o = ml_frame_meta_get_object (f, k);
      if (!self->in_marks || ml_object_meta_has_mark (o, self->in_marks))
        g_ptr_array_add (self->rows, o);
    }
    ml_flow_node_process (self->node, &frame);
  }
  g_ptr_array_set_size (self->rows, 0);
}

/* A source whose frame numbers go back has started again. */
static void
check_restart (GstMLNode *self, GstBuffer *buf)
{
  MLBatchMeta *batch = ml_buffer_get_batch_meta (buf);

  for (guint i = 0; batch && i < ml_batch_meta_get_num_frames (batch); i++) {
    MLFrameMeta *f = ml_batch_meta_get_frame (batch, i);
    gpointer key = GUINT_TO_POINTER (f->source_id), last;

    if (g_hash_table_lookup_extended (self->last_frame, key, NULL, &last) &&
        f->frame_num < (gint64) GPOINTER_TO_SIZE (last)) {
      GST_INFO_OBJECT (self, "source %u restarted", f->source_id);
      ml_flow_node_reset (self->node, f->source_id);
    }
    g_hash_table_insert (self->last_frame, key,
        GSIZE_TO_POINTER ((gsize) MAX (f->frame_num, 0)));
  }
}

static GstFlowReturn
gst_ml_node_transform_ip (GstBaseTransform *trans, GstBuffer *buf)
{
  GstMLNode *self = GST_ML_NODE (trans);
  GstClockTime t = GST_CLOCK_TIME_NONE;

  if (GST_BUFFER_PTS_IS_VALID (buf))
    t = gst_segment_to_running_time (&trans->segment, GST_FORMAT_TIME,
        GST_BUFFER_PTS (buf));
  check_restart (self, buf);
  run_batch (self, buf, t);
  return ml_flow_node_has_failed (self->node) ? GST_FLOW_ERROR : GST_FLOW_OK;
}

/* ---- late rows ---------------------------------------------------------- */

static void
send_late_rows (GstMLNode *self)
{
  GstBuffer *buf = gst_buffer_new ();
  MLBatchMeta *late = ml_buffer_add_batch_meta (buf, ML_MAX_BATCH_SIZE);

  ml_flow_node_finish (self->node, late, self->out_port);
  if (ml_batch_meta_get_num_frames (late) > 0)
    gst_pad_push_event (GST_BASE_TRANSFORM_SRC_PAD (self),
        gst_event_new_custom (GST_EVENT_CUSTOM_DOWNSTREAM,
            gst_structure_new (LATE_ROWS, "buffer", GST_TYPE_BUFFER, buf,
                NULL)));
  gst_buffer_unref (buf);
}

static gboolean
gst_ml_node_sink_event (GstBaseTransform *trans, GstEvent *event)
{
  GstMLNode *self = GST_ML_NODE (trans);

  switch (GST_EVENT_TYPE (event)) {
    case GST_EVENT_CUSTOM_DOWNSTREAM:
      if (self->node && gst_event_has_name (event, LATE_ROWS)) {
        const GValue *v = gst_structure_get_value (gst_event_get_structure
            (event), "buffer");
        /* The event belongs to this chain of elements alone, and so does its
         * metadata. */
        run_batch (self, gst_value_get_buffer (v), GST_CLOCK_TIME_NONE);
      }
      break;
    case GST_EVENT_EOS:
      if (self->node)
        send_late_rows (self);
      break;
    case GST_EVENT_FLUSH_STOP:
      if (self->node)
        ml_flow_node_reset (self->node, ML_FLOW_ALL_SOURCES);
      g_hash_table_remove_all (self->last_frame);
      break;
    default:
      break;
  }
  return GST_BASE_TRANSFORM_CLASS (gst_ml_node_parent_class)->sink_event
      (trans, event);
}

/* ------------------------------------------------------------------------ */

static void set_settings (GstMLNode *self, const gchar *json);

/* From any thread of the node. */
static void
on_report (MLFlowNode *node, gboolean failed, const gchar *code,
    const gchar *text, gpointer data)
{
  GstMLNode *self = data;

  (void) node;
  if (failed)
    GST_ELEMENT_ERROR_WITH_DETAILS (self, LIBRARY, FAILED, ("%s", text),
        (NULL), ("ml-code", G_TYPE_STRING, code, NULL));
  else
    GST_ELEMENT_WARNING_WITH_DETAILS (self, LIBRARY, FAILED, ("%s", text),
        (NULL), ("ml-code", G_TYPE_STRING, code, NULL));
}

/* For mlflowrun.c. */
static void
on_did (MLFlowNode *node, const gchar *json, gpointer data)
{
  (void) node;
  gst_element_post_message (GST_ELEMENT (data), gst_message_new_element
      (GST_OBJECT (data), gst_structure_new ("ml-node-did", "json",
              G_TYPE_STRING, json, NULL)));
}

static void
end_node (MLFlowNode *node)
{
  ml_flow_node_stop (node);     /* may still say something */
  ml_flow_node_set_report (node, NULL, NULL);
  ml_flow_node_set_did (node, NULL, NULL);
  g_object_unref (node);
}

static gboolean
gst_ml_node_start (GstBaseTransform *trans)
{
  GstMLNode *self = GST_ML_NODE (trans);
  MLFlowNode *node = NULL;
  gchar *type, *settings, *newer = NULL;
  GError *err = NULL;
  guint n_ports;

  GST_OBJECT_LOCK (self);
  type = g_strdup (self->type);
  settings = g_strdup (self->settings);
  GST_OBJECT_UNLOCK (self);

  if (!type)
    g_set_error (&err, ML_FLOW_ERROR, ML_FLOW_ERROR_UNKNOWN_NODE,
        "type property not set");
  else
    node = ml_flow_node_new (type, &err);
  if (node) {
    n_ports = ml_flow_node_info_get_n_ports (ml_flow_node_get_info (node));
    if (self->out_port + n_ports > 64)
      g_set_error (&err, ML_FLOW_ERROR, ML_FLOW_ERROR_BAD_SETTING,
          "out-port %u: this node has %u ports, the last port is 63",
          self->out_port, n_ports);
    else if (ml_flow_node_configure_json (node, settings, &err)) {
      ml_flow_node_set_report (node, on_report, self);
      ml_flow_node_set_did (node, on_did, self);
      ml_flow_node_start (node, &err);
    }
  }
  g_free (type);
  if (err) {
    GST_ELEMENT_ERROR_WITH_DETAILS (self, RESOURCE, SETTINGS, ("%s",
            err->message), (NULL), ("ml-code", G_TYPE_STRING,
            ml_flow_error_code (err, "failed"), NULL));
    g_error_free (err);
    g_free (settings);
    g_clear_pointer (&node, end_node);
    return FALSE;
  }
  g_hash_table_remove_all (self->last_frame);
  GST_OBJECT_LOCK (self);
  self->node = node;
  if (g_strcmp0 (self->settings, settings) != 0)        /* set meanwhile */
    newer = g_strdup (self->settings);
  GST_OBJECT_UNLOCK (self);
  g_free (settings);
  if (newer)
    set_settings (self, newer);
  g_free (newer);
  return TRUE;
}

static gboolean
gst_ml_node_stop (GstBaseTransform *trans)
{
  GstMLNode *self = GST_ML_NODE (trans);
  MLFlowNode *node;

  GST_OBJECT_LOCK (self);
  node = g_steal_pointer (&self->node);
  GST_OBJECT_UNLOCK (self);
  g_clear_pointer (&node, end_node);
  return TRUE;
}

/* While running: the node takes them at once, or keeps what it had. */
static void
set_settings (GstMLNode *self, const gchar *json)
{
  MLFlowNode *node;
  GError *err = NULL;

  GST_OBJECT_LOCK (self);
  node = self->node ? g_object_ref (self->node) : NULL;
  if (!node) {
    g_free (self->settings);
    self->settings = g_strdup (json);
  }
  GST_OBJECT_UNLOCK (self);
  if (!node)
    return;

  if (ml_flow_node_configure_json (node, json, &err)) {
    GST_OBJECT_LOCK (self);
    g_free (self->settings);
    self->settings = g_strdup (json);
    GST_OBJECT_UNLOCK (self);
  } else {
    GST_ELEMENT_WARNING_WITH_DETAILS (self, RESOURCE, SETTINGS, ("%s",
            err->message), ("settings not changed"), ("ml-code",
            G_TYPE_STRING, ml_flow_error_code (err, "warning"), NULL));
    g_error_free (err);
  }
  g_object_unref (node);
}

static void
gst_ml_node_set_property (GObject *object, guint prop_id,
    const GValue *value, GParamSpec *pspec)
{
  GstMLNode *self = GST_ML_NODE (object);

  if (prop_id == PROP_SETTINGS) {
    set_settings (self, g_value_get_string (value));
    return;
  }
  GST_OBJECT_LOCK (self);
  switch (prop_id) {
    case PROP_TYPE:
      g_free (self->type);
      self->type = g_value_dup_string (value);
      break;
    case PROP_IN_MARKS:
      self->in_marks = g_value_get_uint64 (value);
      break;
    case PROP_UPSTREAM:
      self->upstream = g_value_get_uint64 (value);
      break;
    case PROP_OUT_PORT:
      self->out_port = g_value_get_uint (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
  }
  GST_OBJECT_UNLOCK (self);
}

static void
gst_ml_node_get_property (GObject *object, guint prop_id, GValue *value,
    GParamSpec *pspec)
{
  GstMLNode *self = GST_ML_NODE (object);

  GST_OBJECT_LOCK (self);
  switch (prop_id) {
    case PROP_TYPE:
      g_value_set_string (value, self->type);
      break;
    case PROP_SETTINGS:
      g_value_set_string (value, self->settings);
      break;
    case PROP_IN_MARKS:
      g_value_set_uint64 (value, self->in_marks);
      break;
    case PROP_UPSTREAM:
      g_value_set_uint64 (value, self->upstream);
      break;
    case PROP_OUT_PORT:
      g_value_set_uint (value, self->out_port);
      break;
    case PROP_NODE:
      g_value_set_object (value, self->node);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
  }
  GST_OBJECT_UNLOCK (self);
}

static void
gst_ml_node_finalize (GObject *object)
{
  GstMLNode *self = GST_ML_NODE (object);

  g_clear_object (&self->node);
  g_free (self->type);
  g_free (self->settings);
  g_hash_table_destroy (self->last_frame);
  g_ptr_array_unref (self->rows);
  G_OBJECT_CLASS (gst_ml_node_parent_class)->finalize (object);
}

static void
gst_ml_node_class_init (GstMLNodeClass *klass)
{
  GObjectClass *gobject_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);
  GstBaseTransformClass *trans_class = GST_BASE_TRANSFORM_CLASS (klass);
  const GParamFlags flags = G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
      GST_PARAM_MUTABLE_READY;

  GST_DEBUG_CATEGORY_INIT (gst_ml_node_debug, "mlnode", 0,
      "MLStream flow node");

  gobject_class->set_property = gst_ml_node_set_property;
  gobject_class->get_property = gst_ml_node_get_property;
  gobject_class->finalize = gst_ml_node_finalize;

  g_object_class_install_property (gobject_class, PROP_TYPE,
      g_param_spec_string ("type", "Type",
          "The node to run, e.g. filter or if", NULL, flags));
  g_object_class_install_property (gobject_class, PROP_SETTINGS,
      g_param_spec_string ("settings", "Settings",
          "Settings of the node, a JSON object as in a flow file", NULL,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
          GST_PARAM_MUTABLE_PLAYING));
  g_object_class_install_property (gobject_class, PROP_IN_MARKS,
      g_param_spec_uint64 ("in-marks", "In marks",
          "Take frames and objects with one of these marks (bit N: output "
          "port N of an earlier node; 0: take everything)", 0, G_MAXUINT64,
          0, flags));
  g_object_class_install_property (gobject_class, PROP_UPSTREAM,
      g_param_spec_uint64 ("upstream", "Upstream",
          "Output ports of all nodes before this one: only their values are "
          "seen (0: every value)", 0, G_MAXUINT64, 0, flags));
  g_object_class_install_property (gobject_class, PROP_OUT_PORT,
      g_param_spec_uint ("out-port", "Out port",
          "Number of the node's first output port, unique in the pipeline",
          0, 63, 0, flags));
  g_object_class_install_property (gobject_class, PROP_NODE,
      g_param_spec_object ("node", "Node",
          "The running MLFlowNode, NULL when stopped", ML_TYPE_FLOW_NODE,
          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS));

  gst_element_class_add_static_pad_template (element_class, &sink_template);
  gst_element_class_add_static_pad_template (element_class, &src_template);
  gst_element_class_set_static_metadata (element_class,
      "MLStream flow node", "Filter/Analyzer/Video",
      "Runs one node of a flow on the metadata of a batch: filter, if, ...",
      "MLStream");

  trans_class->passthrough_on_same_caps = FALSE;
  trans_class->transform_ip = GST_DEBUG_FUNCPTR (gst_ml_node_transform_ip);
  trans_class->start = GST_DEBUG_FUNCPTR (gst_ml_node_start);
  trans_class->stop = GST_DEBUG_FUNCPTR (gst_ml_node_stop);
  trans_class->sink_event = GST_DEBUG_FUNCPTR (gst_ml_node_sink_event);
}

static void
gst_ml_node_init (GstMLNode *self)
{
  self->last_frame = g_hash_table_new (g_direct_hash, g_direct_equal);
  self->rows = g_ptr_array_new ();
  gst_base_transform_set_in_place (GST_BASE_TRANSFORM (self), TRUE);
}
