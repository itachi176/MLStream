/*
 * What nodes remember from one image to the next: something about each thing,
 * copies of values, and the last image of each source.
 */
#include "mlflow-private.h"

#include <string.h>

gboolean
ml_flow_can_see (const MLFlowFrame *frame, const MLValue *v)
{
  return !frame->upstream || (frame->upstream & ML_PORT_MASK (v->node));
}

gboolean
ml_flow_is_crossing (GQuark name)
{
  return g_str_has_suffix (g_quark_to_string (name), " crossed");
}

MLObjectMeta *
ml_flow_owner (MLObjectMeta *row)
{
  while (row && row->object_id == ML_UNTRACKED_OBJECT_ID)
    row = row->parent;
  return row;
}

MLFlowPoint
ml_flow_row_place (const MLFrameMeta *f, const MLObjectMeta *row,
    gboolean middle)
{
  MLRect r = ml_flow_rect_to_source (f, &row->rect);
  guint w = f->source_width ? f->source_width : f->pipeline_width;
  guint h = f->source_height ? f->source_height : f->pipeline_height;

  return (MLFlowPoint) { (r.left + r.width / 2) / MAX (w, 1),
    (r.top + r.height * (middle ? 0.5f : 1.0f)) / MAX (h, 1)
  };
}

/* ---- things ---------------------------------------------------------------- */

struct _MLFlowThings {
  GHashTable *all;              /* MLFlowThing -> itself */
  gsize size;
  GDestroyNotify clear;
};

static guint
thing_hash (gconstpointer p)
{
  const MLFlowThing *t = p;
  return g_int64_hash (&t->id) * 31 + t->source * 1009 + t->node;
}

static gboolean
thing_equal (gconstpointer a, gconstpointer b)
{
  const MLFlowThing *x = a, *y = b;
  return x->id == y->id && x->source == y->source && x->node == y->node;
}

MLFlowThings *
ml_flow_things_new (gsize size, GDestroyNotify clear)
{
  MLFlowThings *self = g_new0 (MLFlowThings, 1);

  self->all = g_hash_table_new (thing_hash, thing_equal);
  self->size = size;
  self->clear = clear;
  return self;
}

static void
drop (MLFlowThings *self, gpointer thing)
{
  if (self->clear)
    self->clear (thing);
  g_free (thing);
}

void
ml_flow_things_free (MLFlowThings *self)
{
  if (!self)
    return;
  ml_flow_things_forget (self, ML_FLOW_ALL_SOURCES);
  g_hash_table_destroy (self->all);
  g_free (self);
}

gpointer
ml_flow_things_get (MLFlowThings *self, const MLFrameMeta *frame, guint node,
    guint64 id, gboolean make)
{
  MLFlowThing key = { frame->source_id, node, id, 0 };
  MLFlowThing *t = g_hash_table_lookup (self->all, &key);

  if (!t && make) {
    t = g_malloc0 (self->size);
    *t = key;
    g_hash_table_add (self->all, t);
  }
  if (t)
    t->seen = frame->frame_num;
  return t;
}

void
ml_flow_things_age (MLFlowThings *self, const MLFrameMeta *frame, guint age,
    MLFlowThingFunc gone, gpointer data)
{
  GHashTableIter it;
  MLFlowThing *t;

  g_hash_table_iter_init (&it, self->all);
  while (g_hash_table_iter_next (&it, NULL, (gpointer *) &t)) {
    if (t->source != frame->source_id || frame->frame_num - t->seen <=
        (gint64) age)
      continue;
    if (gone)
      gone (t, data);
    g_hash_table_iter_remove (&it);
    drop (self, t);
  }
}

void
ml_flow_things_forget (MLFlowThings *self, guint source)
{
  GHashTableIter it;
  MLFlowThing *t;

  g_hash_table_iter_init (&it, self->all);
  while (g_hash_table_iter_next (&it, NULL, (gpointer *) &t))
    if (source == ML_FLOW_ALL_SOURCES || t->source == source) {
      g_hash_table_iter_remove (&it);
      drop (self, t);
    }
}

void
ml_flow_things_each (MLFlowThings *self, MLFlowThingFunc func, gpointer data)
{
  GHashTableIter it;
  gpointer t;

  g_hash_table_iter_init (&it, self->all);
  while (g_hash_table_iter_next (&it, NULL, &t))
    func (t, data);
}

/* ---- values ---------------------------------------------------------------- */

typedef struct {
  GQuark name;
  gboolean is_text;
  gdouble number;
  gchar *text;
  gfloat score;
} Kept;

struct _MLFlowKept {
  GArray *values;
};

static void
kept_clear (gpointer p)
{
  g_free (((Kept *) p)->text);
}

MLFlowKept *
ml_flow_kept_new (void)
{
  MLFlowKept *self = g_new0 (MLFlowKept, 1);
  self->values = g_array_new (FALSE, TRUE, sizeof (Kept));
  g_array_set_clear_func (self->values, kept_clear);
  return self;
}

void
ml_flow_kept_free (MLFlowKept *self)
{
  if (!self)
    return;
  g_array_unref (self->values);
  g_free (self);
}

static Kept *
kept_find (MLFlowKept *self, GQuark name)
{
  Kept k = { .name = name };

  for (guint i = 0; i < self->values->len; i++)
    if (g_array_index (self->values, Kept, i).name == name)
      return &g_array_index (self->values, Kept, i);
  g_array_append_val (self->values, k);
  return &g_array_index (self->values, Kept, self->values->len - 1);
}

void
ml_flow_kept_take (MLFlowKept *self, const MLFlowFrame *frame,
    const MLObjectMeta *row)
{
  guint n = row ? ml_object_meta_get_num_values (row) :
      ml_frame_meta_get_num_values (frame->meta);

  for (guint i = 0; i < n; i++) {
    MLValue v;
    Kept *k;

    if (!(row ? ml_object_meta_get_nth_value (row, i, &v) :
            ml_frame_meta_get_nth_value (frame->meta, i, &v)) ||
        v.type == ML_VALUE_IMAGE || g_quark_to_string (v.name)[0] == '.' ||
        !ml_flow_can_see (frame, &v))
      continue;
    k = kept_find (self, v.name);
    k->is_text = v.type == ML_VALUE_TEXT;
    k->number = v.number;
    k->score = v.score;
    if (g_strcmp0 (k->text, k->is_text ? v.text : NULL) != 0) {
      g_free (k->text);
      k->text = k->is_text ? g_strdup (v.text) : NULL;
    }
  }
}

void
ml_flow_kept_put (const MLFlowKept *self, MLFrameMeta *frame,
    MLObjectMeta *row, guint port)
{
  for (guint i = 0; i < self->values->len; i++) {
    const Kept *k = &g_array_index (self->values, Kept, i);

    if (k->is_text && row)
      ml_object_meta_set_text (row, k->name, port, k->text, k->score);
    else if (k->is_text)
      ml_frame_meta_set_text (frame, k->name, port, k->text, k->score);
    else if (row)
      ml_object_meta_set_number (row, k->name, port, k->number);
    else
      ml_frame_meta_set_number (frame, k->name, port, k->number);
  }
}

/* ---- the last image --------------------------------------------------------- */

typedef struct {
  MLFrameMeta f;                /* only its plain numbers */
  GstClockTime video_time;
  gint64 wall_time;
  MLFlowKept *values;
} Last;

struct _MLFlowLast {
  GHashTable *sources;          /* source id -> Last */
};

static void
last_free (gpointer p)
{
  ml_flow_kept_free (((Last *) p)->values);
  g_free (p);
}

MLFlowLast *
ml_flow_last_new (void)
{
  MLFlowLast *self = g_new0 (MLFlowLast, 1);
  self->sources = g_hash_table_new_full (g_direct_hash, g_direct_equal, NULL,
      last_free);
  return self;
}

void
ml_flow_last_free (MLFlowLast *self)
{
  if (!self)
    return;
  g_hash_table_destroy (self->sources);
  g_free (self);
}

void
ml_flow_last_take (MLFlowLast *self, const MLFlowFrame *frame)
{
  const MLFrameMeta *f = frame->meta;
  Last *l = g_hash_table_lookup (self->sources,
      GUINT_TO_POINTER (f->source_id));

  if (!l) {
    l = g_new0 (Last, 1);
    l->values = ml_flow_kept_new ();
    g_hash_table_insert (self->sources, GUINT_TO_POINTER (f->source_id), l);
  }
  l->f.pad_index = f->pad_index;
  l->f.source_id = f->source_id;
  l->f.frame_num = f->frame_num;
  l->f.pts = f->pts;
  l->f.source_width = f->source_width;
  l->f.source_height = f->source_height;
  l->f.pipeline_width = f->pipeline_width;
  l->f.pipeline_height = f->pipeline_height;
  l->video_time = frame->video_time;
  l->wall_time = frame->wall_time;
  ml_flow_kept_take (l->values, frame, NULL);
}

void
ml_flow_last_forget (MLFlowLast *self, guint source)
{
  if (source == ML_FLOW_ALL_SOURCES)
    g_hash_table_remove_all (self->sources);
  else
    g_hash_table_remove (self->sources, GUINT_TO_POINTER (source));
}

MLFrameMeta *
ml_flow_last_frame (MLFlowLast *self, guint source, MLBatchMeta *late,
    guint port)
{
  const Last *l = g_hash_table_lookup (self->sources,
      GUINT_TO_POINTER (source));
  MLFrameMeta *f;

  for (guint i = 0; i < ml_batch_meta_get_num_frames (late); i++) {
    f = ml_batch_meta_get_frame (late, i);
    if (f->source_id == source)
      return f;
  }
  if (!l || ml_batch_meta_get_num_frames (late) >= late->max_frames)
    return NULL;
  f = ml_batch_meta_acquire_frame (late);
  f->pad_index = l->f.pad_index;
  f->source_id = source;
  f->frame_num = l->f.frame_num;
  f->pts = l->f.pts;
  f->source_width = l->f.source_width;
  f->source_height = l->f.source_height;
  f->pipeline_width = l->f.pipeline_width;
  f->pipeline_height = l->f.pipeline_height;
  ml_frame_meta_set_times (f, l->video_time, l->wall_time);
  ml_batch_meta_add_frame (late, f);
  ml_flow_kept_put (l->values, f, NULL, port);
  ml_frame_meta_mark (f, port);
  return f;
}
