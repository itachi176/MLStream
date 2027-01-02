/*
 * What Save and Send write: which rows of an image, and each row as JSON
 * (docs/FLOW_CONTRACT.md, section 6).
 */
#include "mlflow-private.h"

#include <math.h>
#include <string.h>

gdouble
ml_flow_seconds (GstClockTime t)
{
  return (gdouble) ((t + 500000) / 1000000) / 1e3;
}

/* ---- a row as JSON --------------------------------------------------------- */

/* Members that are not there yet. Of what is around a row only its values,
 * not its name and box. */
static void
add_missing (JsonObject *o, JsonObject *more, gboolean own)
{
  static const gchar *const about_row[] = { "name", "id", "box", "score",
    "parent", NULL
  };
  GList *keys = json_object_get_members (more);

  for (GList *k = keys; k; k = k->next)
    if (!json_object_has_member (o, k->data) && (own ||
            !g_strv_contains (about_row, k->data)))
      json_object_set_member (o, k->data,
          json_node_copy (json_object_get_member (more, k->data)));
  g_list_free (keys);
}

/* 2026-12-31T08:15:02.120+07:00 */
static gchar *
time_text (gint64 us)
{
  GDateTime *utc = g_date_time_new_from_unix_utc (us / G_USEC_PER_SEC);
  GDateTime *t = g_date_time_to_local (utc);
  gchar *zone = g_date_time_format (t, "%:z");
  gchar *date = g_date_time_format (t, "%Y-%m-%dT%H:%M:%S");
  gchar *text = g_strdup_printf ("%s.%03d%s", date, (gint) (us %
          G_USEC_PER_SEC / 1000), zone);

  g_free (zone);
  g_free (date);
  g_date_time_unref (t);
  g_date_time_unref (utc);
  return text;
}

JsonObject *
ml_flow_row_json (const MLFlowFrame *frame, MLObjectMeta *row)
{
  const MLFrameMeta *f = frame->meta;
  guint64 nodes = frame->upstream ? frame->upstream : G_MAXUINT64;
  JsonObject *o = json_object_new (), *more;
  MLObjectMeta *owner = ml_flow_owner (row);

  if (frame->wall_time) {
    gchar *t = time_text (frame->wall_time);
    json_object_set_string_member (o, "time", t);
    g_free (t);
  }
  if (GST_CLOCK_TIME_IS_VALID (frame->video_time))
    json_object_set_double_member (o, "video_time",
        ml_flow_seconds (frame->video_time));
  json_object_set_int_member (o, "source", f->source_id);
  json_object_set_int_member (o, "image", f->frame_num);
  for (MLObjectMeta *r = row; r; r = r->parent) {
    more = ml_flow_json_values (f, r, nodes, TRUE, FALSE);
    if (r == row && owner && owner != row) {
      /* right after the name */
      json_object_set_string_member (o, "name",
          json_object_get_string_member (more, "name"));
      json_object_set_int_member (o, "id", (gint64) owner->object_id);
    }
    add_missing (o, more, r == row);
    json_object_unref (more);
  }
  more = ml_flow_json_values (f, NULL, nodes, FALSE, FALSE);
  add_missing (o, more, FALSE);
  json_object_unref (more);
  return o;
}

/* ---- what is new ------------------------------------------------------------ */

typedef struct {
  GQuark name;
  gchar *text;
} Said;

typedef struct {
  MLFlowThing thing;
  gint64 written;               /* image + 1 of the last look */
  GArray *said;                 /* Said */
} NewsThing;

struct _MLFlowNews {
  MLFlowThings *things;
  GHashTable *images;           /* source -> GArray of Said */
  GHashTable *no_ids;           /* source -> text of the rows without id */
};

static void
said_clear (gpointer p)
{
  g_free (((Said *) p)->text);
}

static GArray *
said_new (void)
{
  GArray *a = g_array_new (FALSE, FALSE, sizeof (Said));
  g_array_set_clear_func (a, said_clear);
  return a;
}

static void
news_thing_clear (gpointer p)
{
  NewsThing *t = p;
  if (t->said)
    g_array_unref (t->said);
}

MLFlowNews *
ml_flow_news_new (void)
{
  MLFlowNews *self = g_new0 (MLFlowNews, 1);
  self->things = ml_flow_things_new (sizeof (NewsThing), news_thing_clear);
  self->images = g_hash_table_new_full (g_direct_hash, g_direct_equal, NULL,
      (GDestroyNotify) g_array_unref);
  self->no_ids = g_hash_table_new_full (g_direct_hash, g_direct_equal, NULL,
      g_free);
  return self;
}

void
ml_flow_news_free (MLFlowNews *self)
{
  if (!self)
    return;
  ml_flow_things_free (self->things);
  g_hash_table_destroy (self->images);
  g_hash_table_destroy (self->no_ids);
  g_free (self);
}

void
ml_flow_news_forget (MLFlowNews *self, guint source)
{
  ml_flow_things_forget (self->things, source);
  if (source == ML_FLOW_ALL_SOURCES) {
    g_hash_table_remove_all (self->images);
    g_hash_table_remove_all (self->no_ids);
  } else {
    g_hash_table_remove (self->images, GUINT_TO_POINTER (source));
    g_hash_table_remove (self->no_ids, GUINT_TO_POINTER (source));
  }
}

/* TRUE: not what was said last. A count that nobody has seen yet is not new
 * while it is 0. */
static gboolean
say (GArray *said, GQuark name, const gchar *text)
{
  Said s = { name, NULL };

  for (guint i = 0; i < said->len; i++) {
    Said *old = &g_array_index (said, Said, i);
    if (old->name != name)
      continue;
    if (g_str_equal (old->text, text))
      return FALSE;
    g_free (old->text);
    old->text = g_strdup (text);
    return TRUE;
  }
  s.text = g_strdup (text);
  g_array_append_val (said, s);
  return !g_str_equal (text, "0");
}

static gboolean
get_value (const MLFlowFrame *frame, const MLObjectMeta *row, guint i,
    MLValue *v)
{
  return (row ? ml_object_meta_get_nth_value (row, i, v) :
      ml_frame_meta_get_nth_value (frame->meta, i, v)) &&
      ml_flow_can_see (frame, v);
}

static guint
count_values (const MLFlowFrame *frame, const MLObjectMeta *row)
{
  return row ? ml_object_meta_get_num_values (row) :
      ml_frame_meta_get_num_values (frame->meta);
}

/* It is said once by an event, and is gone on the next image. */
static gboolean
is_moment (const MLFlowFrame *frame, const MLObjectMeta *row,
    const MLValue *of)
{
  MLValue v;

  for (guint i = 0; i < count_values (frame, row); i++)
    if (get_value (frame, row, i, &v) && v.name == ML_FLOW_EVENT &&
        v.node == of->node && g_str_equal (v.text,
            g_quark_to_string (of->name)))
      return TRUE;
  return FALSE;
}

/* The texts of a row that differ from those before; a text that is missing
 * this time (a plate that was not found) is no news. */
static gboolean
row_is_new (const MLFlowFrame *frame, const MLObjectMeta *row, GArray *said,
    GString *all)
{
  gboolean is_new = FALSE;
  MLValue v;

  for (guint i = 0; i < count_values (frame, row); i++) {
    if (!get_value (frame, row, i, &v) || v.type != ML_VALUE_TEXT)
      continue;
    if (v.name == ML_FLOW_EVENT) {
      is_new = TRUE;
    } else if (g_quark_to_string (v.name)[0] == '.' ||
        is_moment (frame, row, &v)) {
      continue;
    } else if (said) {
      is_new |= say (said, v.name, v.text);
    } else {
      g_string_append_printf (all, "\1%s\2%s", g_quark_to_string (v.name),
          v.text);
    }
  }
  return is_new;
}

/* The numbers of an image that count something, and its texts. */
static gboolean
image_is_new (MLFlowNews *self, const MLFlowFrame *frame, gboolean *event)
{
  gpointer key = GUINT_TO_POINTER (frame->meta->source_id);
  GArray *said = g_hash_table_lookup (self->images, key);
  guint64 quiet = 0;
  gboolean is_new = FALSE;
  gchar text[G_ASCII_DTOSTR_BUF_SIZE];
  MLValue v;

  if (!said) {
    said = said_new ();
    g_hash_table_insert (self->images, key, said);
  }
  *event = FALSE;
  for (guint i = 0; i < count_values (frame, NULL); i++)
    if (get_value (frame, NULL, i, &v)) {
      *event |= v.name == ML_FLOW_EVENT;
      if (v.name == ML_FLOW_QUIET)
        quiet |= ML_PORT_MASK (v.node);
    }
  for (guint i = 0; i < count_values (frame, NULL); i++) {
    if (!get_value (frame, NULL, i, &v) || v.type == ML_VALUE_IMAGE ||
        g_quark_to_string (v.name)[0] == '.' ||
        (quiet & ML_PORT_MASK (v.node)) || is_moment (frame, NULL, &v))
      continue;
    if (v.type == ML_VALUE_NUMBER && v.number != floor (v.number))
      continue;                 /* a size or a speed */
    is_new |= say (said, v.name, v.type == ML_VALUE_TEXT ? v.text :
        g_ascii_formatd (text, sizeof (text), "%.0f", v.number));
  }
  return is_new;
}

static gboolean
any_event (const MLFlowFrame *frame, const MLObjectMeta *row)
{
  MLValue v;

  for (; row; row = row->parent)
    for (guint i = 0; i < count_values (frame, row); i++)
      if (get_value (frame, row, i, &v) && v.name == ML_FLOW_EVENT)
        return TRUE;
  return FALSE;
}

static gboolean
thing_is_new (MLFlowNews *self, const MLFlowFrame *frame,
    const MLObjectMeta *row, const MLObjectMeta *owner)
{
  NewsThing *t = NULL;
  gboolean is_new;

  /* two plates of one car are two things */
  for (guint n = 0; !t || t->written == frame->meta->frame_num + 1; n++)
    t = ml_flow_things_get (self->things, frame->meta, n << 16 |
        owner->unique_component_id << 8 | row->unique_component_id,
        owner->object_id, TRUE);
  t->written = frame->meta->frame_num + 1;
  is_new = !t->said;
  if (is_new)
    t->said = said_new ();
  is_new |= row_is_new (frame, row, t->said, NULL);
  return is_new | any_event (frame, row);
}

static void
pick_changes (MLFlowNews *self, const MLFlowFrame *frame, GPtrArray *out)
{
  gpointer source = GUINT_TO_POINTER (frame->meta->source_id);
  GString *all = g_string_new (NULL);
  gboolean event, image = image_is_new (self, frame, &event), others;

  for (guint i = 0; i < frame->rows->len; i++) {
    MLObjectMeta *row = g_ptr_array_index (frame->rows, i);
    if (!ml_flow_owner (row)) {
      g_string_append_printf (all, "\3%s", row->label);
      row_is_new (frame, row, NULL, all);
    }
  }
  others = all->len && g_strcmp0 (g_hash_table_lookup (self->no_ids, source),
      all->str) != 0;
  g_hash_table_insert (self->no_ids, source, g_string_free (all, FALSE));

  for (guint i = 0; i < frame->rows->len; i++) {
    MLObjectMeta *row = g_ptr_array_index (frame->rows, i);
    MLObjectMeta *owner = ml_flow_owner (row);
    if (owner ? thing_is_new (self, frame, row, owner) : others)
      g_ptr_array_add (out, row);
  }
  if (event || (image && !out->len))
    g_ptr_array_add (out, NULL);
  ml_flow_things_age (self->things, frame->meta, ML_FLOW_LONG_GONE, NULL,
      NULL);
}

void
ml_flow_news_pick (MLFlowNews *self, const MLFlowFrame *frame,
    gboolean change, GPtrArray *out)
{
  g_ptr_array_set_size (out, 0);
  if (change) {
    pick_changes (self, frame, out);
    return;
  }
  for (guint i = 0; i < frame->rows->len; i++)
    g_ptr_array_add (out, g_ptr_array_index (frame->rows, i));
  if (!out->len)
    g_ptr_array_add (out, NULL);
}

/* ---- what an output node has done ---------------------------------------- */

#define NEWEST 5

void
ml_flow_done_add (FlowDone *d, JsonObject *row)
{
  d->count++;
  g_queue_push_tail (&d->rows, json_object_ref (row));
  if (d->rows.length > NEWEST)
    json_object_unref (g_queue_pop_head (&d->rows));
}

gchar *
ml_flow_done_say (FlowDone *d, const gchar *key, const gchar *where)
{
  JsonObject *o, *row;
  JsonArray *rows;
  gchar *text;

  if (d->count == d->said)
    return NULL;
  o = json_object_new ();
  rows = json_array_new ();
  while ((row = g_queue_pop_head (&d->rows)))
    json_array_add_object_element (rows, row);
  json_object_set_int_member (o, "count", (gint64) d->count);
  json_object_set_string_member (o, key, where);
  json_object_set_array_member (o, "rows", rows);
  text = ml_flow_json_object_text (o);
  json_object_unref (o);
  d->said = d->count;
  d->t_said = g_get_monotonic_time ();
  return text;
}

void
ml_flow_done_clear (FlowDone *d)
{
  g_queue_clear_full (&d->rows, (GDestroyNotify) json_object_unref);
  d->count = d->said = 0;
  d->t_said = 0;
}
