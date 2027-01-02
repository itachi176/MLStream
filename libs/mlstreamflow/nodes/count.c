/*
 * Count: how many, on this image or over time.
 *
 *   {"how": "things", "by": "name", "over": "min", "name": "count"}
 *
 *   things, now         the rows of this image
 *   things, min | hour  different ids in this minute or hour
 *   turn                how often the value `by` of an id has changed; on the
 *                       row for this id, on the image for all of them
 *
 * On the image: "count", and with `by` also "count car", "count truck".
 * Minutes and hours are those of the clock for cameras, and of the video for
 * files. The first image of the next one tells the result of the last one,
 * with "count ended" = when it began; that is an event. A video that ends in
 * the middle of one gives it, too.
 */
#include "../mlflow-private.h"

typedef struct {
  MLFlowThing thing;
  gchar *value;                 /* of `by`: the last one */
  guint turns;
  GHashTable *groups;           /* things over time: those it counted in */
  gboolean counted;
} Thing;

typedef struct {
  gint64 period;                /* -1: none yet */
  guint total;
  GHashTable *groups;           /* text -> count */
} Tally;

typedef struct {
  MLFlowNode parent;
  gboolean turn;
  guint seconds;                /* 0: now */
  gchar *by;                    /* NULL: all */
  gboolean by_name;
  GQuark q_by;
  gchar *name;
  GQuark q_name, q_ended;
  MLFlowThings *things;
  GHashTable *tallies;          /* source -> Tally */
  MLFlowLast *last;
} MLFlowCount;

typedef struct {
  MLFlowNodeClass parent_class;
} MLFlowCountClass;

G_DEFINE_TYPE (MLFlowCount, ml_flow_count, ML_TYPE_FLOW_NODE);

static const MLFlowOption hows[] = {
  {"things", "things"}, {"turn", "each change"}, {NULL}
};
static const MLFlowOption overs[] = {
  {"now", "this image"}, {"min", "a minute"}, {"hour", "an hour"}, {NULL}
};
static const MLFlowOption bys[] = { {"all", "all together"}, {NULL} };
static const MLFlowSetting settings[] = {
  {"how", "Count", ML_FLOW_SETTING_PICK, "\"things\"", .options = hows},
  {"by", "Count each", ML_FLOW_SETTING_TEXT, "\"name\"", .options = bys,
      .editor = "value"},
  {"over", "Over", ML_FLOW_SETTING_PICK, "\"now\"", .options = overs},
  {"name", "Name", ML_FLOW_SETTING_TEXT, "\"count\"", .editor = "name"},
  {NULL}
};
static const MLFlowNodeInfo info = {
  "count", "Count", "Count things over time", NULL, settings,
  .group = "Rule", .flags = ML_FLOW_NODE_NEEDS_THINGS
};

static void
thing_clear (gpointer p)
{
  Thing *t = p;
  g_free (t->value);
  if (t->groups)
    g_hash_table_destroy (t->groups);
}

static void
tally_free (gpointer p)
{
  g_hash_table_destroy (((Tally *) p)->groups);
  g_free (p);
}

static void
count_reset (MLFlowNode *node, guint source)
{
  MLFlowCount *self = (MLFlowCount *) node;

  ml_flow_things_forget (self->things, source);
  ml_flow_last_forget (self->last, source);
  if (source == ML_FLOW_ALL_SOURCES)
    g_hash_table_remove_all (self->tallies);
  else
    g_hash_table_remove (self->tallies, GUINT_TO_POINTER (source));
}

static gboolean
count_configure (MLFlowNode *node, JsonObject *set, GError **error)
{
  MLFlowCount *self = (MLFlowCount *) node;
  gboolean turn = g_str_equal (json_object_get_string_member (set, "how"),
      "turn");
  const gchar *over = json_object_get_string_member (set, "over");
  const gchar *by = json_object_get_string_member (set, "by");
  guint seconds = g_str_equal (over, "min") ? 60 :
      g_str_equal (over, "hour") ? 3600 : 0;
  gchar *text;

  if (!*by) {
    g_set_error (error, ML_FLOW_ERROR, ML_FLOW_ERROR_BAD_SETTING,
        "by: expected the name of a value, or all");
    return FALSE;
  }
  if (g_str_equal (by, "all"))
    by = NULL;
  if (turn && !by) {
    g_set_error (error, ML_FLOW_ERROR, ML_FLOW_ERROR_BAD_SETTING,
        "by: choose the value whose changes are counted");
    return FALSE;
  }
  if (turn != self->turn || seconds != self->seconds ||
      g_strcmp0 (by, self->by) != 0)    /* something else: from 0 */
    count_reset (node, ML_FLOW_ALL_SOURCES);
  self->turn = turn;
  self->seconds = seconds;
  text = g_strdup (by);
  g_free (self->by);
  self->by = text;
  self->by_name = g_strcmp0 (by, "name") == 0;
  self->q_by = by ? g_quark_from_string (self->by) : 0;
  g_free (self->name);
  self->name = g_strdup (json_object_get_string_member (set, "name"));
  self->q_name = g_quark_from_string (self->name);
  text = g_strconcat (self->name, " ended", NULL);
  self->q_ended = g_quark_from_string (text);
  g_free (text);
  return TRUE;
}

static Tally *
tally_of (MLFlowCount *self, guint source)
{
  Tally *t = g_hash_table_lookup (self->tallies, GUINT_TO_POINTER (source));

  if (!t) {
    t = g_new0 (Tally, 1);
    t->period = -1;
    t->groups = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
        NULL);
    g_hash_table_insert (self->tallies, GUINT_TO_POINTER (source), t);
  }
  return t;
}

static void
add_group (Tally *t, const gchar *group)
{
  guint n = GPOINTER_TO_UINT (g_hash_table_lookup (t->groups, group));
  g_hash_table_insert (t->groups, g_strdup (group), GUINT_TO_POINTER (n + 1));
}

static void
drop_group (Tally *t, const gchar *group)
{
  guint n = GPOINTER_TO_UINT (g_hash_table_lookup (t->groups, group));

  if (n > 1)
    g_hash_table_insert (t->groups, g_strdup (group), GUINT_TO_POINTER (n -
            1));
  else
    g_hash_table_remove (t->groups, group);
}

/* `by` of this row as text, or NULL. */
static gchar *
group_of (MLFlowCount *self, const MLFlowFrame *frame,
    const MLObjectMeta *row)
{
  MLValue v;
  gchar buf[G_ASCII_DTOSTR_BUF_SIZE];

  if (!self->by || !ml_flow_frame_get_value (frame, row, self->q_by, FALSE,
          &v) || v.type == ML_VALUE_IMAGE)
    return NULL;
  return g_strdup (v.type == ML_VALUE_TEXT ? v.text :
      g_ascii_formatd (buf, sizeof (buf), "%.10g", v.number));
}

static Thing *
thing_of (MLFlowCount *self, const MLFlowFrame *frame, MLObjectMeta *row)
{
  const MLObjectMeta *owner = ml_flow_owner (row);

  return owner ? ml_flow_things_get (self->things, frame->meta,
      owner->unique_component_id << 8 | row->unique_component_id,
      owner->object_id, TRUE) : NULL;
}

static void
count_row (MLFlowCount *self, MLFlowFrame *frame, MLObjectMeta *row,
    Tally *sum)
{
  gchar *group = group_of (self, frame, row);
  Thing *t = self->turn || self->seconds ? thing_of (self, frame, row) :
      NULL;

  if (self->turn && t) {
    if (group && t->value && !g_str_equal (group, t->value)) {
      t->turns++;
      sum->total++;
    }
    if (group) {
      g_free (t->value);
      t->value = g_steal_pointer (&group);
    }
    ml_object_meta_set_number (row, self->q_name, frame->port, t->turns);
  } else if (self->seconds && !self->turn && t) {
    sum->total += !t->counted;
    t->counted = TRUE;
    if (!t->groups)
      t->groups = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
          NULL);
    /* A thing has one name: if Track knows better now, it moves. */
    if (group && self->by_name && t->value && !g_str_equal (group,
            t->value) && g_hash_table_remove (t->groups, t->value))
      drop_group (sum, t->value);
    if (group) {
      g_free (t->value);
      t->value = g_strdup (group);
    }
    if (group && !g_hash_table_contains (t->groups, group)) {
      add_group (sum, group);
      g_hash_table_add (t->groups, g_steal_pointer (&group));
    }
  } else if (!self->seconds && !self->turn) {
    sum->total++;
    if (group)
      add_group (sum, group);
  }
  g_free (group);
}

static void
tell (MLFlowCount *self, MLFrameMeta *f, guint port, Tally *sum)
{
  GHashTableIter it;
  gpointer group, n;

  ml_frame_meta_set_number (f, self->q_name, port, sum->total);
  g_hash_table_iter_init (&it, sum->groups);
  while (g_hash_table_iter_next (&it, &group, &n)) {
    gchar *name = g_strdup_printf ("%s %s", self->name, (gchar *) group);
    ml_frame_meta_set_number (f, g_quark_from_string (name), port,
        GPOINTER_TO_UINT (n));
    g_free (name);
  }
}

/* Number of the minute or hour that this is in; they begin when the clock
 * (cameras) or the video says so. */
static gint64
period_of (MLFlowCount *self, const MLFlowFrame *frame)
{
  if (frame->wall_time) {
    gint64 s = frame->wall_time / G_USEC_PER_SEC;
    GDateTime *utc = g_date_time_new_from_unix_utc (s);
    GDateTime *t = g_date_time_to_local (utc);

    s += g_date_time_get_utc_offset (t) / G_USEC_PER_SEC;
    g_date_time_unref (t);
    g_date_time_unref (utc);
    return s / self->seconds;
  }
  return GST_CLOCK_TIME_IS_VALID (frame->video_time) ? (gint64)
      (frame->video_time / GST_SECOND) / self->seconds : 0;
}

/* "2026-12-31 08:15" or, in a video, "0:01:00" */
static void
tell_end (MLFlowCount *self, MLFlowFrame *to, const Tally *sum,
    gboolean clock)
{
  gint64 s = sum->period * self->seconds;
  GDateTime *t = clock ? g_date_time_new_from_unix_utc (s) : NULL;
  gchar *text = t ? g_date_time_format (t, "%Y-%m-%d %H:%M") :
      g_strdup_printf ("%d:%02d:%02d", (gint) (s / 3600),
      (gint) (s / 60 % 60), (gint) (s % 60));

  ml_frame_meta_set_text (to->meta, self->q_ended, to->port, text,
      ML_NO_SCORE);
  ml_flow_frame_event (to, NULL, g_quark_to_string (self->q_ended));
  g_free (text);
  if (t)
    g_date_time_unref (t);
}

static void
start_again (gpointer thing, gpointer source)
{
  Thing *t = thing;

  if (t->thing.source != GPOINTER_TO_UINT (source))
    return;
  t->counted = FALSE;
  t->turns = 0;
  if (t->groups)
    g_hash_table_remove_all (t->groups);
}

static void
tally_clear (Tally *t)
{
  t->total = 0;
  g_hash_table_remove_all (t->groups);
}

static void
count_process (MLFlowNode *node, MLFlowFrame *frame)
{
  MLFlowCount *self = (MLFlowCount *) node;
  guint source = frame->meta->source_id;
  Tally *sum = tally_of (self, source);
  gint64 period = self->seconds ? period_of (self, frame) : 0;
  gboolean ended = self->seconds && sum->period >= 0 &&
      period != sum->period;

  ml_flow_frame_pass_rows (frame, 0);
  if (self->seconds)
    ml_flow_last_take (self->last, frame);
  if (ended) {
    tell (self, frame->meta, frame->port, sum);
    tell_end (self, frame, sum, frame->wall_time != 0);
    ml_flow_things_each (self->things, start_again,
        GUINT_TO_POINTER (source));
    tally_clear (sum);
  } else if (!self->seconds && !self->turn) {
    tally_clear (sum);
  }
  sum->period = period;
  for (guint i = 0; i < frame->rows->len; i++)
    count_row (self, frame, g_ptr_array_index (frame->rows, i), sum);
  if (!ended)
    tell (self, frame->meta, frame->port, sum);
  if (self->seconds)
    ml_frame_meta_set_text (frame->meta, ML_FLOW_QUIET, frame->port, "", 1);
  if (self->seconds || self->turn)
    ml_flow_things_age (self->things, frame->meta, ML_FLOW_LONG_GONE, NULL,
        NULL);
}

static void
count_finish (MLFlowNode *node, MLBatchMeta *late, guint port)
{
  MLFlowCount *self = (MLFlowCount *) node;
  GHashTableIter it;
  gpointer source, t;

  if (!self->seconds)
    return;
  g_hash_table_iter_init (&it, self->tallies);
  while (g_hash_table_iter_next (&it, &source, &t)) {
    MLFlowFrame f = { .port = port };

    f.meta = ml_flow_last_frame (self->last, GPOINTER_TO_UINT (source), late,
        port);
    if (!f.meta || ((Tally *) t)->period < 0)
      continue;
    tell (self, f.meta, port, t);
    tell_end (self, &f, t, ml_frame_meta_get_wall_time (f.meta) != 0);
  }
  count_reset (node, ML_FLOW_ALL_SOURCES);
}

static void
count_gives (MLFlowNode *node, GArray *values)
{
  MLFlowCount *self = (MLFlowCount *) node;

  if (self->turn)
    ml_flow_values_add (values, self->name, ML_VALUE_NUMBER, FALSE);
  ml_flow_values_add (values, self->name, ML_VALUE_NUMBER, TRUE);
  if (self->by && !self->turn)
    g_array_index (values, MLFlowValueInfo, values->len - 1).groups = TRUE;
  if (self->seconds && *self->name)
    ml_flow_values_add (values, g_quark_to_string (self->q_ended),
        ML_VALUE_TEXT, TRUE);
}

static void
count_reads (MLFlowNode *node, GPtrArray *names)
{
  MLFlowCount *self = (MLFlowCount *) node;

  if (self->by && !g_str_equal (self->by, "name"))
    g_ptr_array_add (names, g_strdup (self->by));
}

/* Or one thing would count again on every image. */
static MLFlowNodeFlags
count_needs (MLFlowNode *node)
{
  MLFlowCount *self = (MLFlowCount *) node;
  return self->turn || self->seconds ? ML_FLOW_NODE_NEEDS_ID : 0;
}

static void
count_finalize (GObject *object)
{
  MLFlowCount *self = (MLFlowCount *) object;

  ml_flow_things_free (self->things);
  ml_flow_last_free (self->last);
  g_hash_table_destroy (self->tallies);
  g_free (self->by);
  g_free (self->name);
  G_OBJECT_CLASS (ml_flow_count_parent_class)->finalize (object);
}

static void
ml_flow_count_class_init (MLFlowCountClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = count_finalize;
  klass->parent_class.info = &info;
  klass->parent_class.configure = count_configure;
  klass->parent_class.process = count_process;
  klass->parent_class.reset = count_reset;
  klass->parent_class.finish = count_finish;
  klass->parent_class.gives = count_gives;
  klass->parent_class.reads = count_reads;
  klass->parent_class.needs = count_needs;
}

static void
ml_flow_count_init (MLFlowCount *self)
{
  self->things = ml_flow_things_new (sizeof (Thing), thing_clear);
  self->tallies = g_hash_table_new_full (g_direct_hash, g_direct_equal, NULL,
      tally_free);
  self->last = ml_flow_last_new ();
}
