/*
 * Save: one line for each result, in a .jsonl or .csv file.
 *
 *   {"file": "plates.csv", "when": "all", "pictures": "thing"}
 *
 * A thread writes. No line is lost: when the disk is too slow, the pipeline
 * waits, and when nothing can be written any more, the flow stops with an
 * error. What is there is on disk after a second, and at the end.
 *
 * A file that is there is continued. A .csv with other columns is not: then
 * the new file is plates_2.csv. Pictures are JPEG files in plates_pictures/.
 */
#include "../mlflow-private.h"

#include <errno.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <string.h>

#define MAX_LINES 5000
#define MAX_PICTURE_BYTES (256 << 20)
#define MAX_FILES 1000

typedef enum { NO_PICTURES, OF_THING, WHOLE } Pictures;

/* Where lines go; each one that waits keeps it open. */
typedef struct {
  gint refs;
  FILE *fp;
  gchar *path;
  gchar *folder;                /* of the pictures; full path */
  gchar **columns;              /* .csv: names of the values, else NULL */
  gchar **groups;               /* those with "<name> car", ... */
  gboolean pictures;            /* the last column */
} Target;

typedef struct {
  Target *to;
  JsonObject *o;
  CVPixelBufferRef picture;
  gchar *stem;                  /* its name, without number and .jpg */
  gboolean same;                /* has the picture of the line before */
} Line;

typedef struct {
  MLFlowNode parent;
  gboolean change, dry, running;
  Pictures pictures;
  gchar *file, *layout;         /* that `target` is for */
  Target *target;
  MLFlowNews *news;
  GPtrArray *rows;              /* scratch */

  GThread *thread;
  GMutex lock;
  GCond cond;
  /* lock */
  GQueue lines;
  gsize picture_bytes;
  gboolean busy, closing, broken;
  gboolean dirty, flush_now;    /* not on disk yet; do not wait for that */
} MLFlowSave;

typedef struct {
  MLFlowNodeClass parent_class;
} MLFlowSaveClass;

G_DEFINE_TYPE (MLFlowSave, ml_flow_save, ML_TYPE_FLOW_NODE);

static const MLFlowOption whens[] = {
  {"change", "result changes"}, {"all", "every image"}, {NULL}
};
static const MLFlowOption picture_options[] = {
  {"none", "no"}, {"thing", "of each thing"}, {"whole", "the whole image"},
  {NULL}
};
static const MLFlowSetting settings[] = {
  {"file", "File", ML_FLOW_SETTING_TEXT, "\"results.jsonl\"", .editor = "save"},
  {"when", "When", ML_FLOW_SETTING_PICK, "\"all\"", .options = whens},
  {"pictures", "Save pictures", ML_FLOW_SETTING_PICK, "\"none\"",
      .options = picture_options},
  /* of a .csv: the values that the nodes before this one make */
  {"columns", "Columns", ML_FLOW_SETTING_JSON, "[]", .hidden = TRUE},
  {"groups", "Groups", ML_FLOW_SETTING_JSON, "[]", .hidden = TRUE},
  /* a test of the flow: write nothing */
  {"dry", "Write nothing", ML_FLOW_SETTING_ON, "false", .hidden = TRUE},
  {NULL}
};
static const MLFlowNodeInfo info = {
  "save", "Save", "Write results to a file", NULL, settings,
  .group = "Output", .flags = ML_FLOW_NODE_IS_OUTPUT
};

static const gchar *const first_columns[] = { "time", "video_time", "source",
  "image", "name", "id", "x", "y", "width", "height", "score", NULL
};

/* ---- text of a line ------------------------------------------------------------ */

static void
append_cell (GString *s, const gchar *text)
{
  if (!strpbrk (text, ",\"\r\n")) {
    g_string_append (s, text);
    return;
  }
  g_string_append_c (s, '"');
  for (; *text; text++) {
    if (*text == '"')
      g_string_append_c (s, '"');
    g_string_append_c (s, *text);
  }
  g_string_append_c (s, '"');
}

static gchar *
header_text (const Target *t)
{
  GString *s = g_string_new (NULL);

  for (guint i = 0; first_columns[i]; i++)
    g_string_append_printf (s, "%s%s", i ? "," : "", first_columns[i]);
  for (gchar **c = t->columns; *c; c++) {
    g_string_append_c (s, ',');
    append_cell (s, *c);
  }
  for (gchar **c = t->groups; *c; c++) {
    gchar *name = g_strconcat (*c, " each", NULL);
    g_string_append_c (s, ',');
    append_cell (s, name);
    g_free (name);
  }
  if (t->pictures)
    g_string_append (s, ",picture");
  return g_string_free (s, FALSE);
}

static void
append_member (GString *s, JsonObject *o, const gchar *name)
{
  JsonNode *n = json_object_get_member (o, name);
  gchar *text;

  if (!n || JSON_NODE_HOLDS_NULL (n))
    return;
  text = JSON_NODE_HOLDS_VALUE (n) && json_node_get_value_type (n) ==
      G_TYPE_STRING ? json_node_dup_string (n) : ml_flow_json_text (n);
  append_cell (s, text);
  g_free (text);
}

/* "count car": 3, "count bus": 1 -> "car 3; bus 1" */
static void
append_group (GString *s, JsonObject *o, const gchar *group)
{
  gchar *prefix = g_strconcat (group, " ", NULL);
  gchar *ended = g_strconcat (group, " ended", NULL);
  GString *all = g_string_new (NULL);
  GList *names = json_object_get_members (o);

  for (GList *k = names; k; k = k->next) {
    gchar *v;
    if (!g_str_has_prefix (k->data, prefix) || g_str_equal (k->data, ended))
      continue;
    v = ml_flow_json_text (json_object_get_member (o, k->data));
    g_string_append_printf (all, "%s%s %s", all->len ? "; " : "",
        (gchar *) k->data + strlen (prefix), v);
    g_free (v);
  }
  append_cell (s, all->str);
  g_list_free (names);
  g_string_free (all, TRUE);
  g_free (ended);
  g_free (prefix);
}

static gchar *
csv_text (const Target *t, JsonObject *o)
{
  GString *s = g_string_new (NULL);
  JsonNode *box = json_object_get_member (o, "box");

  for (guint i = 0; first_columns[i]; i++) {
    if (i)
      g_string_append_c (s, ',');
    if (i >= 6 && i < 10) {
      if (box)
        g_string_append_printf (s, "%" G_GINT64_FORMAT,
            json_array_get_int_element (json_node_get_array (box), i - 6));
    } else {
      append_member (s, o, first_columns[i]);
    }
  }
  for (gchar **c = t->columns; *c; c++) {
    g_string_append_c (s, ',');
    append_member (s, o, *c);
  }
  for (gchar **c = t->groups; *c; c++) {
    g_string_append_c (s, ',');
    append_group (s, o, *c);
  }
  if (t->pictures) {
    g_string_append_c (s, ',');
    append_member (s, o, "picture");
  }
  return g_string_free (s, FALSE);
}

/* ---- files ---------------------------------------------------------------------- */

static Target *
target_ref (Target *t)
{
  g_atomic_int_inc (&t->refs);
  return t;
}

static void
target_unref (Target *t)
{
  if (!t || !g_atomic_int_dec_and_test (&t->refs))
    return;
  if (t->fp)
    fclose (t->fp);
  g_strfreev (t->columns);
  g_strfreev (t->groups);
  g_free (t->path);
  g_free (t->folder);
  g_free (t);
}

/* The first line of a file that is there and not empty, or NULL. */
static gchar *
first_line (const gchar *path)
{
  FILE *fp = g_fopen (path, "r");
  GString *s = g_string_new (NULL);
  gint c;

  if (!fp) {
    g_string_free (s, TRUE);
    return NULL;
  }
  while ((c = getc (fp)) != EOF && c != '\n' && s->len < 65536)
    g_string_append_c (s, (gchar) c);
  fclose (fp);
  if (c == EOF && !s->len) {
    g_string_free (s, TRUE);
    return NULL;
  }
  if (s->len && s->str[s->len - 1] == '\r')
    g_string_truncate (s, s->len - 1);
  return g_string_free (s, FALSE);
}

/* plates.csv, plates_2.csv, ...: the first that is new or has our columns. */
static gchar *
choose_path (const gchar *file, const gchar *header, gboolean *is_new)
{
  const gchar *dot = strrchr (file, '.');

  for (guint i = 1; i < MAX_FILES; i++) {
    gchar *path = i == 1 ? g_strdup (file) : g_strdup_printf ("%.*s_%u%s",
        (gint) (dot - file), file, i, dot);
    gchar *line = first_line (path);
    gboolean ok = !line || !header || g_str_equal (line, header);

    *is_new = !line;
    g_free (line);
    if (ok)
      return path;
    g_free (path);
  }
  return NULL;
}

/* A line that was cut off (no power) must not swallow the next one. */
static gboolean
ends_in_line (const gchar *path)
{
  FILE *fp = g_fopen (path, "r");
  gint c = '\n';

  if (fp) {
    if (fseek (fp, -1, SEEK_END) == 0)
      c = getc (fp);
    fclose (fp);
  }
  return c != '\n';
}

static gchar **
read_names (JsonObject *set, const gchar *key)
{
  JsonNode *n = json_object_get_member (set, key);
  JsonArray *a = JSON_NODE_HOLDS_ARRAY (n) ? json_node_get_array (n) : NULL;
  GPtrArray *out = g_ptr_array_new ();

  for (guint i = 0; a && i < json_array_get_length (a); i++)
    g_ptr_array_add (out, g_strdup (json_array_get_string_element (a, i)));
  g_ptr_array_add (out, NULL);
  return (gchar **) g_ptr_array_free (out, FALSE);
}

/* What errno says about a file that cannot be written. */
static void
set_write_error (GError **error, const gchar *what, const gchar *path)
{
  int e = errno;

  g_set_error (error, ML_FLOW_ERROR, e == ENOSPC || e == EDQUOT ?
      ML_FLOW_ERROR_DISK_FULL : e == ENOENT ? ML_FLOW_ERROR_FOLDER_MISSING :
      ML_FLOW_ERROR_CANNOT_WRITE, "%s %s: %s", what, path, g_strerror (e));
}

static gboolean
target_open (Target *t, const gchar *file, gboolean csv, GError **error)
{
  gchar *header = csv ? header_text (t) : NULL;
  gboolean is_new = FALSE, ok = FALSE, cut;

  t->path = choose_path (file, header, &is_new);
  if (!t->path) {
    g_set_error (error, ML_FLOW_ERROR, ML_FLOW_ERROR_CANNOT_WRITE,
        "there are %d files like %s with other columns", MAX_FILES, file);
  } else {
    cut = !is_new && ends_in_line (t->path);
    t->folder = g_strdup_printf ("%.*s_pictures", (gint) (strrchr (t->path,
                '.') - t->path), t->path);
    t->fp = g_fopen (t->path, "a");
    ok = t->fp && (!cut || fputc ('\n', t->fp) != EOF) &&
        (!is_new || !header || fprintf (t->fp, "%s\n", header) > 0) &&
        fflush (t->fp) == 0;
    if (!ok)
      set_write_error (error, "cannot write", t->path);
  }
  g_free (header);
  return ok;
}

/* ---- the thread that writes ------------------------------------------------------- */

static void
line_free (Line *l)
{
  target_unref (l->to);
  json_object_unref (l->o);
  CVPixelBufferRelease (l->picture);
  g_free (l->stem);
  g_free (l);
}

/* Writes the picture under a name that is free; returns what the line says. */
static gchar *
write_picture (const Line *l, GError **error)
{
  gchar *folder = g_path_get_basename (l->to->folder), *said = NULL;

  if (g_mkdir_with_parents (l->to->folder, 0755) != 0) {
    set_write_error (error, "cannot make the folder", l->to->folder);
    g_free (folder);
    return NULL;
  }
  for (guint i = 1; !said; i++) {
    gchar *name = i == 1 ? g_strdup_printf ("%s.jpg", l->stem) :
        g_strdup_printf ("%s_%u.jpg", l->stem, i);
    gchar *path = g_build_filename (l->to->folder, name, NULL);
    gboolean taken = g_file_test (path, G_FILE_TEST_EXISTS);

    if (!taken && ml_flow_picture_save (l->picture, path, error))
      said = g_strdup_printf ("%s/%s", folder, name);
    g_free (path);
    g_free (name);
    if (!taken && !said)
      break;
  }
  g_free (folder);
  return said;
}

static gboolean
write_line (Line *l, gchar **last_picture, FlowDone *done, GError **error)
{
  gchar *text;
  gboolean ok;

  if (l->picture) {
    g_free (*last_picture);
    *last_picture = write_picture (l, error);
    if (!*last_picture)
      return FALSE;
  }
  if ((l->picture || l->same) && *last_picture)
    json_object_set_string_member (l->o, "picture", *last_picture);
  text = l->to->columns ? csv_text (l->to, l->o) :
      ml_flow_json_object_text (l->o);
  ok = fprintf (l->to->fp, "%s\n", text) > 0;
  if (!ok)
    set_write_error (error, "cannot write", l->to->path);
  else
    ml_flow_done_add (done, l->o);
  g_free (text);
  return ok;
}

static gboolean
flush (Target *t, GError **error)
{
  if (!t || fflush (t->fp) == 0)
    return TRUE;
  set_write_error (error, "cannot write", t->path);
  return FALSE;
}

/* It is in the file now. */
static void
say_done (MLFlowSave *self, FlowDone *done, const Target *t)
{
  gchar *text = t ? ml_flow_done_say (done, "file", t->path) : NULL;

  if (text)
    ml_flow_node_did (ML_FLOW_NODE (self), text);
  g_free (text);
}

static gpointer
write_thread (gpointer data)
{
  MLFlowSave *self = data;
  Target *now = NULL;
  gchar *last_picture = NULL;
  gint64 flushed = g_get_monotonic_time ();
  FlowDone done = { 0 };
  gboolean written;
  GError *err = NULL;
  Line *l;

  g_mutex_lock (&self->lock);
  while (!err) {
    while (!self->lines.length && !self->closing && (!self->dirty ||
            (!self->flush_now && g_get_monotonic_time () < flushed +
                G_TIME_SPAN_SECOND))) {
      if (self->dirty)
        g_cond_wait_until (&self->cond, &self->lock, flushed +
            G_TIME_SPAN_SECOND);
      else
        g_cond_wait (&self->cond, &self->lock);
    }
    l = g_queue_pop_head (&self->lines);
    if (!l && self->closing)
      break;
    if (l && l->picture)
      self->picture_bytes -= CVPixelBufferGetDataSize (l->picture);
    self->busy = TRUE;
    self->dirty = TRUE;
    g_mutex_unlock (&self->lock);

    if (l) {
      if (now != l->to) {
        if (flush (now, &err))
          say_done (self, &done, now);
        target_unref (now);
        now = target_ref (l->to);
      }
      if (!err)
        write_line (l, &last_picture, &done, &err);
      line_free (l);
    }
    written = !err && (!l || g_get_monotonic_time () >= flushed +
        G_TIME_SPAN_SECOND);
    if (written) {
      if (flush (now, &err))
        say_done (self, &done, now);
      flushed = g_get_monotonic_time ();
    }
    g_mutex_lock (&self->lock);
    self->dirty = !written;
    self->busy = FALSE;
    g_cond_broadcast (&self->cond);
  }
  g_mutex_unlock (&self->lock);

  if (!err && flush (now, &err))
    say_done (self, &done, now);
  ml_flow_done_clear (&done);
  if (err)
    ml_flow_node_fail_error (ML_FLOW_NODE (self), err);
  g_clear_error (&err);
  g_mutex_lock (&self->lock);
  self->broken = TRUE;          /* nobody writes any more */
  while ((l = g_queue_pop_head (&self->lines)))
    line_free (l);
  g_cond_broadcast (&self->cond);
  g_mutex_unlock (&self->lock);
  target_unref (now);
  g_free (last_picture);
  return NULL;
}

/* ---- the node ---------------------------------------------------------------------- */

static gboolean
save_configure (MLFlowNode *node, JsonObject *set, GError **error)
{
  MLFlowSave *self = (MLFlowSave *) node;
  const gchar *file = json_object_get_string_member (set, "file");
  const gchar *pictures = json_object_get_string_member (set, "pictures");
  const gchar *base = strrchr (file, '/') ? strrchr (file, '/') + 1 : file;
  gboolean csv = g_str_has_suffix (file, ".csv");
  Target *t;
  gchar *layout;

  if ((!csv && !g_str_has_suffix (file, ".jsonl")) || base[0] == '.') {
    g_set_error (error, ML_FLOW_ERROR, ML_FLOW_ERROR_BAD_SETTING,
        "file: expected a name that ends in .jsonl or .csv");
    return FALSE;
  }

  t = g_new0 (Target, 1);
  t->refs = 1;
  t->pictures = !g_str_equal (pictures, "none");
  if (csv) {
    t->columns = read_names (set, "columns");
    t->groups = read_names (set, "groups");
  }
  layout = csv ? header_text (t) : g_strdup ("");
  if (g_strcmp0 (file, self->file) != 0 ||
      g_strcmp0 (layout, self->layout) != 0) {
    /* While it runs: the lines that wait still go to the old file. */
    if (self->running && !target_open (t, file, csv, error)) {
      target_unref (t);
      g_free (layout);
      return FALSE;
    }
    target_unref (self->target);
    self->target = target_ref (t);
    g_free (self->file);
    self->file = g_strdup (file);
    g_free (self->layout);
    self->layout = g_strdup (layout);
  }
  target_unref (t);
  g_free (layout);
  self->change = g_str_equal (json_object_get_string_member (set, "when"),
      "change");
  self->pictures = g_str_equal (pictures, "thing") ? OF_THING :
      g_str_equal (pictures, "whole") ? WHOLE : NO_PICTURES;
  self->dry = json_object_get_boolean_member (set, "dry");
  return TRUE;
}

static void
save_stop (MLFlowNode *node)
{
  MLFlowSave *self = (MLFlowSave *) node;

  if (self->thread) {
    g_mutex_lock (&self->lock);
    self->closing = TRUE;
    g_cond_broadcast (&self->cond);
    g_mutex_unlock (&self->lock);
    g_thread_join (g_steal_pointer (&self->thread));
  }
  self->running = FALSE;
}

static gboolean
save_start (MLFlowNode *node, GError **error)
{
  MLFlowSave *self = (MLFlowSave *) node;
  Target *old = self->target, *t;

  g_return_val_if_fail (old != NULL, FALSE);
  if (self->dry)
    return TRUE;
  t = g_new0 (Target, 1);
  t->refs = 1;
  t->columns = g_strdupv (old->columns);
  t->groups = g_strdupv (old->groups);
  t->pictures = old->pictures;
  self->target = t;
  target_unref (old);
  if (!target_open (t, self->file, t->columns != NULL, error))
    return FALSE;
  if (!g_str_equal (t->path, self->file))
    ml_flow_node_warn (node, "%s has other columns: the results go to %s",
        self->file, t->path);
  self->closing = self->broken = self->dirty = self->flush_now = FALSE;
  self->running = TRUE;
  self->thread = g_thread_new ("mlsave", write_thread, self);
  return TRUE;
}

/* Not so for a result that comes when its thing has gone. */
static gboolean
is_on_image (const MLFlowFrame *frame, const MLObjectMeta *row)
{
  MLValue v;

  for (guint i = 0; i < ml_frame_meta_get_num_objects (frame->meta); i++) {
    const MLObjectMeta *o = ml_frame_meta_get_object (frame->meta, i);
    if (o != row && o->object_id == row->object_id &&
        o->unique_component_id == row->unique_component_id &&
        !ml_object_meta_get_value (o, ML_FLOW_PICTURE, 0, &v))
      return TRUE;
  }
  return FALSE;
}

static void
add_picture (MLFlowSave *self, const MLFlowFrame *frame, MLObjectMeta *row,
    guint index, Line *l, gboolean *whole_taken)
{
  const MLFrameMeta *f = frame->meta;
  MLRect area = ml_flow_picture_area (f);
  MLObjectMeta *owner = ml_flow_owner (row);
  MLValue v;
  gboolean kept = row && ml_object_meta_get_value (row, ML_FLOW_PICTURE,
      frame->upstream, &v) && v.type == ML_VALUE_IMAGE;

  if (kept && (self->pictures == OF_THING || !frame->pixels ||
          !is_on_image (frame, row))) {
    l->picture = CVPixelBufferRetain ((CVPixelBufferRef) v.image);
    l->stem = g_strdup_printf ("%u_%" G_GUINT64_FORMAT, f->source_id,
        row->object_id);
  } else if (!frame->pixels) {
    return;
  } else if (self->pictures == WHOLE) {
    l->same = *whole_taken;
    if (*whole_taken)
      return;
    l->picture = ml_flow_picture_copy (frame->pixels, &area);
    l->stem = g_strdup_printf ("%u_%" G_GINT64_FORMAT, f->source_id,
        f->frame_num);
    *whole_taken = l->picture != NULL;
  } else if (row) {
    l->picture = ml_flow_picture_copy (frame->pixels, &row->rect);
    l->stem = owner ? g_strdup_printf ("%u_%" G_GUINT64_FORMAT "_%"
        G_GINT64_FORMAT, f->source_id, owner->object_id, f->frame_num) :
        g_strdup_printf ("%u_%" G_GINT64_FORMAT "_%u", f->source_id,
        f->frame_num, index + 1);
  }
}

static void
save_process (MLFlowNode *node, MLFlowFrame *frame)
{
  MLFlowSave *self = (MLFlowSave *) node;
  gboolean whole_taken = FALSE;

  ml_flow_frame_pass_rows (frame, 0);
  if (!self->running)
    return;
  ml_flow_news_pick (self->news, frame, self->change, self->rows);
  for (guint i = 0; i < self->rows->len; i++) {
    MLObjectMeta *row = g_ptr_array_index (self->rows, i);
    Line *l = g_new0 (Line, 1);

    l->to = target_ref (self->target);
    l->o = ml_flow_row_json (frame, row);
    if (self->pictures != NO_PICTURES)
      add_picture (self, frame, row, i, l, &whole_taken);

    g_mutex_lock (&self->lock);
    while (!self->broken && (self->lines.length >= MAX_LINES ||
            self->picture_bytes >= MAX_PICTURE_BYTES))
      g_cond_wait (&self->cond, &self->lock);
    if (self->broken) {
      line_free (l);
    } else {
      if (l->picture)
        self->picture_bytes += CVPixelBufferGetDataSize (l->picture);
      g_queue_push_tail (&self->lines, l);
      g_cond_broadcast (&self->cond);
    }
    g_mutex_unlock (&self->lock);
  }
}

/* The flow may play again after this: only wait until all is written. */
static void
save_finish (MLFlowNode *node, MLBatchMeta *late, guint port)
{
  MLFlowSave *self = (MLFlowSave *) node;

  (void) late;
  (void) port;
  if (!self->running)
    return;
  g_mutex_lock (&self->lock);
  self->flush_now = TRUE;
  g_cond_broadcast (&self->cond);
  while (!self->broken && (self->lines.length || self->busy || self->dirty))
    g_cond_wait (&self->cond, &self->lock);
  self->flush_now = FALSE;
  g_mutex_unlock (&self->lock);
}

static void
save_reset (MLFlowNode *node, guint source)
{
  ml_flow_news_forget (((MLFlowSave *) node)->news, source);
}

static void
save_finalize (GObject *object)
{
  MLFlowSave *self = (MLFlowSave *) object;

  save_stop ((MLFlowNode *) self);
  target_unref (self->target);
  ml_flow_news_free (self->news);
  g_ptr_array_unref (self->rows);
  g_mutex_clear (&self->lock);
  g_cond_clear (&self->cond);
  g_free (self->file);
  g_free (self->layout);
  G_OBJECT_CLASS (ml_flow_save_parent_class)->finalize (object);
}

static void
ml_flow_save_class_init (MLFlowSaveClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = save_finalize;
  klass->parent_class.info = &info;
  klass->parent_class.configure = save_configure;
  klass->parent_class.process = save_process;
  klass->parent_class.reset = save_reset;
  klass->parent_class.start = save_start;
  klass->parent_class.stop = save_stop;
  klass->parent_class.finish = save_finish;
}

static void
ml_flow_save_init (MLFlowSave *self)
{
  self->news = ml_flow_news_new ();
  self->rows = g_ptr_array_new ();
  g_queue_init (&self->lines);
  g_mutex_init (&self->lock);
  g_cond_init (&self->cond);
}
