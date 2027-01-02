/*
 * Zone: is a thing inside an area?
 *
 *   {"at": {"*": [[0.1, 0.4], [0.6, 0.4], [0.5, 0.9]]}, "spot": "feet",
 *    "name": "Area 1"}
 *
 * On a row: "Area 1" = inside | outside. On the image: "in Area 1" and
 * "outside Area 1", how many.
 */
#include "../mlflow-private.h"

typedef struct {
  MLFlowNode parent;
  MLFlowPlaces *at;
  gboolean middle;
  gchar *name;
  GQuark q_name, q_in, q_outside;
} MLFlowZone;

typedef struct {
  MLFlowNodeClass parent_class;
} MLFlowZoneClass;

G_DEFINE_TYPE (MLFlowZone, ml_flow_zone, ML_TYPE_FLOW_NODE);

static const MLFlowOption spots[] = {
  {"feet", "feet"}, {"mid", "middle"}, {NULL}
};
static const MLFlowSetting settings[] = {
  {"at", "Area", ML_FLOW_SETTING_JSON,
      "{\"*\":[[0.25,0.25],[0.75,0.25],[0.75,0.75],[0.25,0.75]]}",
      3, 20, .editor = "area"},
  {"spot", "Point that counts", ML_FLOW_SETTING_PICK, "\"feet\"",
      .options = spots},
  {"name", "Name", ML_FLOW_SETTING_TEXT, "\"Area 1\"", .editor = "name"},
  {NULL}
};
static const MLFlowNodeInfo info = {
  "zone", "Zone", "Is it inside an area", NULL, settings, .group = "Rule",
  .flags = ML_FLOW_NODE_NEEDS_THINGS, .shape = "zone"
};

static gboolean
zone_configure (MLFlowNode *node, JsonObject *set, GError **error)
{
  MLFlowZone *self = (MLFlowZone *) node;
  MLFlowPlaces *at = ml_flow_places_new (json_object_get_member (set, "at"),
      3, 20, error);
  gchar *text;

  if (!at) {
    g_prefix_error (error, "at: ");
    return FALSE;
  }
  ml_flow_places_unref (self->at);
  self->at = at;
  self->middle = g_str_equal (json_object_get_string_member (set, "spot"),
      "mid");
  g_free (self->name);
  self->name = g_strdup (json_object_get_string_member (set, "name"));
  self->q_name = g_quark_from_string (self->name);
  text = g_strconcat ("in ", self->name, NULL);
  self->q_in = g_quark_from_string (text);
  g_free (text);
  text = g_strconcat ("outside ", self->name, NULL);
  self->q_outside = g_quark_from_string (text);
  g_free (text);
  return TRUE;
}

/* Even-odd: how many sides are to the right of the point. */
static gboolean
is_inside (const MLFlowPoint *p, guint n, MLFlowPoint q)
{
  gboolean in = FALSE;

  for (guint i = 0, j = n - 1; i < n; j = i++)
    if ((p[i].y > q.y) != (p[j].y > q.y) && q.x < (p[j].x - p[i].x) *
        (q.y - p[i].y) / (p[j].y - p[i].y) + p[i].x)
      in = !in;
  return in;
}

static void
zone_process (MLFlowNode *node, MLFlowFrame *frame)
{
  MLFlowZone *self = (MLFlowZone *) node;
  guint n, counts[2] = { 0, 0 };
  const MLFlowPoint *p = ml_flow_places_get (self->at,
      frame->meta->source_id, &n);

  ml_flow_frame_pass_rows (frame, 0);
  if (!p)                       /* no area for this source */
    return;
  for (guint i = 0; i < frame->rows->len; i++) {
    MLObjectMeta *row = g_ptr_array_index (frame->rows, i);
    gboolean in = is_inside (p, n, ml_flow_row_place (frame->meta, row,
            self->middle));

    counts[in]++;
    ml_object_meta_set_text (row, self->q_name, frame->port, in ? "inside" :
        "outside", ML_NO_SCORE);
  }
  ml_frame_meta_set_number (frame->meta, self->q_in, frame->port, counts[1]);
  ml_frame_meta_set_number (frame->meta, self->q_outside, frame->port,
      counts[0]);
}

static void
zone_gives (MLFlowNode *node, GArray *values)
{
  static const gchar *const words[] = { "inside", "outside", NULL };
  MLFlowZone *self = (MLFlowZone *) node;

  ml_flow_values_add_words (values, self->name, words, FALSE);
  if (*self->name) {
    ml_flow_values_add (values, g_quark_to_string (self->q_in),
        ML_VALUE_NUMBER, TRUE);
    ml_flow_values_add (values, g_quark_to_string (self->q_outside),
        ML_VALUE_NUMBER, TRUE);
  }
}

static void
zone_finalize (GObject *object)
{
  MLFlowZone *self = (MLFlowZone *) object;

  ml_flow_places_unref (self->at);
  g_free (self->name);
  G_OBJECT_CLASS (ml_flow_zone_parent_class)->finalize (object);
}

static void
ml_flow_zone_class_init (MLFlowZoneClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = zone_finalize;
  klass->parent_class.info = &info;
  klass->parent_class.configure = zone_configure;
  klass->parent_class.process = zone_process;
  klass->parent_class.gives = zone_gives;
}

static void
ml_flow_zone_init (MLFlowZone *self)
{
  (void) self;
}
