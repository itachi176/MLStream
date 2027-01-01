/*
 * Line: which things cross a line, and which way?
 *
 *   {"at": {"*": [[0.1, 0.5], [0.9, 0.5]]}, "dir": "both", "name": "Door"}
 *
 * The line goes from A to B; from its left side to its right side is "in". A
 * thing is where the middle of its lower edge is. It has crossed when its way
 * goes through the line, between A and B, and it has then been on the other
 * side for three images: a box that trembles on the line counts once.
 *
 * On a row: "Door" = left side | right side, and on the image where it counts
 * "Door crossed" = in | out. On the image: "Door in", "Door out", from the
 * start of the source.
 */
#include "../mlflow-private.h"

#define IMAGES_BEHIND 3

typedef enum { NOWHERE, LEFT, RIGHT } Side;

typedef struct {
  MLFlowThing thing;
  Side side;                    /* where it is, for sure */
  MLFlowPoint last;             /* last seen on that side */
  guint behind;                 /* images on the other side since then */
  gboolean through;             /* it went there between A and B */
} Thing;

typedef struct {
  guint in, out;
} Totals;

typedef struct {
  MLFlowNode parent;
  MLFlowPlaces *at;
  gchar *at_text;
  gboolean in, out;
  gchar *name;
  GQuark q_name, q_crossed, q_in, q_out;
  MLFlowThings *things;
  GHashTable *totals;           /* source -> Totals */
} MLFlowLine;

typedef struct {
  MLFlowNodeClass parent_class;
} MLFlowLineClass;

G_DEFINE_TYPE (MLFlowLine, ml_flow_line, ML_TYPE_FLOW_NODE);

static const MLFlowOption dirs[] = {
  {"both", "both ways"}, {"in", "in"}, {"out", "out"}, {NULL}
};
static const MLFlowSetting settings[] = {
  {"at", "Line", ML_FLOW_SETTING_JSON, "{\"*\":[[0.1,0.5],[0.9,0.5]]}",
      2, 2, .editor = "line"},
  {"dir", "Count", ML_FLOW_SETTING_PICK, "\"both\"", .options = dirs},
  {"name", "Name", ML_FLOW_SETTING_TEXT, "\"Door\"", .editor = "name"},
  {NULL}
};
static const MLFlowNodeInfo info = {
  "line", "Line", "Does it cross a line", NULL, settings, .group = "Rule",
  .flags = ML_FLOW_NODE_NEEDS_THINGS | ML_FLOW_NODE_NEEDS_ID,
  .shape = "line"
};

static void
line_reset (MLFlowNode *node, guint source)
{
  MLFlowLine *self = (MLFlowLine *) node;

  ml_flow_things_forget (self->things, source);
  if (source == ML_FLOW_ALL_SOURCES)
    g_hash_table_remove_all (self->totals);
  else
    g_hash_table_remove (self->totals, GUINT_TO_POINTER (source));
}

static GQuark
with_name (const gchar *name, const gchar *more)
{
  gchar *text = g_strconcat (name, more, NULL);
  GQuark q = g_quark_from_string (text);
  g_free (text);
  return q;
}

static gboolean
line_configure (MLFlowNode *node, JsonObject *set, GError **error)
{
  MLFlowLine *self = (MLFlowLine *) node;
  JsonNode *place = json_object_get_member (set, "at");
  MLFlowPlaces *at = ml_flow_places_new (place, 2, 2, error);
  const gchar *dir = json_object_get_string_member (set, "dir");
  gchar *text;

  if (!at) {
    g_prefix_error (error, "at: ");
    return FALSE;
  }
  ml_flow_places_unref (self->at);
  self->at = at;
  text = ml_flow_json_text (place);
  if (g_strcmp0 (text, self->at_text) != 0)     /* another line: from 0 */
    line_reset (node, ML_FLOW_ALL_SOURCES);
  g_free (self->at_text);
  self->at_text = text;
  self->in = !g_str_equal (dir, "out");
  self->out = !g_str_equal (dir, "in");
  g_free (self->name);
  self->name = g_strdup (json_object_get_string_member (set, "name"));
  self->q_name = g_quark_from_string (self->name);
  self->q_crossed = with_name (self->name, " crossed");
  self->q_in = with_name (self->name, " in");
  self->q_out = with_name (self->name, " out");
  return TRUE;
}

/* > 0: right of a -> b (y goes down). */
static gdouble
turn (MLFlowPoint a, MLFlowPoint b, MLFlowPoint p)
{
  return ((gdouble) b.x - a.x) * ((gdouble) p.y - a.y) -
      ((gdouble) b.y - a.y) * ((gdouble) p.x - a.x);
}

/* p and q are on different sides of the line through a and b. */
static gboolean
goes_between (MLFlowPoint a, MLFlowPoint b, MLFlowPoint p, MLFlowPoint q)
{
  gdouble s = turn (p, q, a), t = turn (p, q, b);
  return (s <= 0 && t >= 0) || (s >= 0 && t <= 0);
}

/* TRUE: on this image it has crossed the line, to t->side. */
static gboolean
move (Thing *t, const MLFlowPoint *line, MLFlowPoint p)
{
  gdouble d = turn (line[0], line[1], p);
  Side side = d > 0 ? RIGHT : d < 0 ? LEFT : NOWHERE;

  if (t->side == NOWHERE) {     /* seen for the first time */
    t->side = side;
    t->last = p;
    return FALSE;
  }
  if (side == NOWHERE)          /* on the line: wait */
    return FALSE;
  if (side == t->side) {
    t->last = p;
    t->behind = 0;
    return FALSE;
  }
  if (t->behind++ == 0)
    t->through = goes_between (line[0], line[1], t->last, p);
  if (t->behind < IMAGES_BEHIND)
    return FALSE;
  t->side = side;
  t->last = p;
  t->behind = 0;
  return t->through;
}

static void
line_process (MLFlowNode *node, MLFlowFrame *frame)
{
  MLFlowLine *self = (MLFlowLine *) node;
  gpointer source = GUINT_TO_POINTER (frame->meta->source_id);
  guint n;
  const MLFlowPoint *line = ml_flow_places_get (self->at,
      frame->meta->source_id, &n);
  Totals *sum;

  ml_flow_frame_pass_rows (frame, 0);
  if (!line)
    return;
  sum = g_hash_table_lookup (self->totals, source);
  if (!sum) {
    sum = g_new0 (Totals, 1);
    g_hash_table_insert (self->totals, source, sum);
  }
  for (guint i = 0; i < frame->rows->len; i++) {
    MLObjectMeta *row = g_ptr_array_index (frame->rows, i);
    gboolean in;
    Thing *t;

    if (row->object_id == ML_UNTRACKED_OBJECT_ID)
      continue;
    t = ml_flow_things_get (self->things, frame->meta,
        row->unique_component_id, row->object_id, TRUE);
    if (move (t, line, ml_flow_row_place (frame->meta, row, FALSE))) {
      in = t->side == RIGHT;
      if (in ? self->in : self->out) {
        sum->in += in;
        sum->out += !in;
        ml_object_meta_set_text (row, self->q_crossed, frame->port, in ?
            "in" : "out", ML_NO_SCORE);
        ml_flow_frame_event (frame, row, g_quark_to_string (self->q_crossed));
      }
    }
    if (t->side != NOWHERE)
      ml_object_meta_set_text (row, self->q_name, frame->port,
          t->side == LEFT ? "left side" : "right side", ML_NO_SCORE);
  }
  if (self->in)
    ml_frame_meta_set_number (frame->meta, self->q_in, frame->port, sum->in);
  if (self->out)
    ml_frame_meta_set_number (frame->meta, self->q_out, frame->port,
        sum->out);
  ml_flow_things_age (self->things, frame->meta, ML_FLOW_LONG_GONE, NULL,
      NULL);
}

static void
line_gives (MLFlowNode *node, GArray *values)
{
  static const gchar *const sides[] = { "left side", "right side", NULL };
  static const gchar *const ways[] = { "in", "out", NULL };
  MLFlowLine *self = (MLFlowLine *) node;

  ml_flow_values_add_words (values, self->name, sides, FALSE);
  if (!*self->name)
    return;
  ml_flow_values_add_words (values, g_quark_to_string (self->q_crossed),
      ways, FALSE);
  if (self->in)
    ml_flow_values_add (values, g_quark_to_string (self->q_in),
        ML_VALUE_NUMBER, TRUE);
  if (self->out)
    ml_flow_values_add (values, g_quark_to_string (self->q_out),
        ML_VALUE_NUMBER, TRUE);
}

static void
line_finalize (GObject *object)
{
  MLFlowLine *self = (MLFlowLine *) object;

  ml_flow_places_unref (self->at);
  ml_flow_things_free (self->things);
  g_hash_table_destroy (self->totals);
  g_free (self->at_text);
  g_free (self->name);
  G_OBJECT_CLASS (ml_flow_line_parent_class)->finalize (object);
}

static void
ml_flow_line_class_init (MLFlowLineClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = line_finalize;
  klass->parent_class.info = &info;
  klass->parent_class.configure = line_configure;
  klass->parent_class.process = line_process;
  klass->parent_class.reset = line_reset;
  klass->parent_class.gives = line_gives;
}

static void
ml_flow_line_init (MLFlowLine *self)
{
  self->things = ml_flow_things_new (sizeof (Thing), NULL);
  self->totals = g_hash_table_new_full (g_direct_hash, g_direct_equal, NULL,
      g_free);
}
