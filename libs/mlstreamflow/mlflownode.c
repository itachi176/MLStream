/*
 * MLFlowNode: base class, check of settings, registry, and what nodes read
 * from a frame. The nodes are in nodes/, one file each.
 */
#include "mlflow-private.h"

#include <math.h>
#include <string.h>

G_DEFINE_QUARK (ml-flow-error-quark, ml_flow_error)

typedef struct {
  GMutex lock;                  /* one call into the subclass at a time */
  GMutex report_lock;
  MLFlowNodeReport report;
  gpointer report_data;
  MLFlowNodeDid did;
  gpointer did_data;
  gint failed;                  /* atomic */
} MLFlowNodePrivate;

G_DEFINE_ABSTRACT_TYPE_WITH_PRIVATE (MLFlowNode, ml_flow_node, G_TYPE_OBJECT);

static void
ml_flow_node_finalize (GObject *object)
{
  MLFlowNodePrivate *priv =
      ml_flow_node_get_instance_private (ML_FLOW_NODE (object));

  g_mutex_clear (&priv->lock);
  g_mutex_clear (&priv->report_lock);
  G_OBJECT_CLASS (ml_flow_node_parent_class)->finalize (object);
}

static void
ml_flow_node_class_init (MLFlowNodeClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = ml_flow_node_finalize;
}

static void
ml_flow_node_init (MLFlowNode *self)
{
  MLFlowNodePrivate *priv = ml_flow_node_get_instance_private (self);

  g_mutex_init (&priv->lock);
  g_mutex_init (&priv->report_lock);
}

static void
node_lock (MLFlowNode *self)
{
  MLFlowNodePrivate *priv = ml_flow_node_get_instance_private (self);
  g_mutex_lock (&priv->lock);
}

static void
node_unlock (MLFlowNode *self)
{
  MLFlowNodePrivate *priv = ml_flow_node_get_instance_private (self);
  g_mutex_unlock (&priv->lock);
}

guint
ml_flow_node_info_get_n_ports (const MLFlowNodeInfo *info)
{
  g_return_val_if_fail (info != NULL, 0);
  return info->ports ? g_strv_length ((gchar **) info->ports) : 1;
}

const MLFlowNodeInfo *
ml_flow_node_get_info (MLFlowNode *self)
{
  g_return_val_if_fail (ML_IS_FLOW_NODE (self), NULL);
  return ML_FLOW_NODE_GET_CLASS (self)->info;
}

/* ======================================================================== */
/* settings                                                                 */
/* ======================================================================== */

static const MLFlowSetting *
find_setting (const MLFlowNodeInfo *info, const gchar *key)
{
  for (const MLFlowSetting *s = info->settings; s && s->key; s++)
    if (g_str_equal (s->key, key))
      return s;
  return NULL;
}

static gboolean
bad_setting (const MLFlowSetting *s, JsonNode *value, const gchar *expected,
    GError **error)
{
  gchar *text = json_to_string (value, FALSE);

  g_set_error (error, ML_FLOW_ERROR, ML_FLOW_ERROR_BAD_SETTING,
      "%s = %s: expected %s", s->key, text, expected);
  g_free (text);
  return FALSE;
}

static gboolean
is_number (JsonNode *n)
{
  GType t = JSON_NODE_HOLDS_VALUE (n) ? json_node_get_value_type (n) :
      G_TYPE_INVALID;
  return t == G_TYPE_INT64 || t == G_TYPE_DOUBLE;
}

static gboolean
is_type (JsonNode *n, GType t)
{
  return JSON_NODE_HOLDS_VALUE (n) && json_node_get_value_type (n) == t;
}

gboolean
ml_flow_setting_check (const MLFlowSetting *s, JsonNode *value,
    GError **error)
{
  if (JSON_NODE_HOLDS_NULL (value) && g_str_equal (s->def, "null"))
    return TRUE;
  switch (s->type) {
    case ML_FLOW_SETTING_PICK:{
      GString *known;
      gboolean ok;
      gchar *text;

      if (is_type (value, G_TYPE_STRING))
        for (const MLFlowOption *o = s->options; o->value; o++)
          if (g_str_equal (o->value, json_node_get_string (value)))
            return TRUE;
      known = g_string_new ("one of");
      for (const MLFlowOption *o = s->options; o->value; o++)
        if (!o->later)
          g_string_append_printf (known, "%s %s", o == s->options ? "" : ",",
              o->value);
      text = g_string_free (known, FALSE);
      ok = bad_setting (s, value, text, error);
      g_free (text);
      return ok;
    }
    case ML_FLOW_SETTING_NUMBER:
      if (!is_number (value) || json_node_get_double (value) < s->min ||
          json_node_get_double (value) > s->max || (s->step >= 1 &&
              fmod (json_node_get_double (value), 1.0) != 0)) {
        gchar *text = g_strdup_printf ("a %snumber from %g to %g",
            s->step >= 1 ? "whole " : "", s->min, s->max);
        bad_setting (s, value, text, error);
        g_free (text);
        return FALSE;
      }
      return TRUE;
    case ML_FLOW_SETTING_TEXT:
      return is_type (value, G_TYPE_STRING) ||
          bad_setting (s, value, "a text", error);
    case ML_FLOW_SETTING_ON:
      return is_type (value, G_TYPE_BOOLEAN) ||
          bad_setting (s, value, "true or false", error);
    case ML_FLOW_SETTING_JSON:
    default:
      return TRUE;
  }
}

gboolean
ml_flow_node_configure (MLFlowNode *self, JsonObject *settings,
    GError **error)
{
  MLFlowNodeClass *klass;
  JsonObject *full;
  gboolean ok = TRUE;

  g_return_val_if_fail (ML_IS_FLOW_NODE (self), FALSE);
  klass = ML_FLOW_NODE_GET_CLASS (self);

  if (settings) {
    GList *keys = json_object_get_members (settings);
    for (GList *k = keys; ok && k; k = k->next)
      if (!find_setting (klass->info, k->data)) {
        g_set_error (error, ML_FLOW_ERROR, ML_FLOW_ERROR_UNKNOWN_SETTING,
            "%s has no setting '%s'", klass->info->title,
            (const gchar *) k->data);
        ok = FALSE;
      }
    g_list_free (keys);
    if (!ok)
      return FALSE;
  }

  full = json_object_new ();
  for (const MLFlowSetting *s = klass->info->settings; ok && s && s->key;
      s++) {
    JsonNode *v = settings ? json_object_get_member (settings, s->key) : NULL;

    if (v) {
      ok = ml_flow_setting_check (s, v, error);
      v = json_node_copy (v);
    } else {
      v = json_from_string (s->def, NULL);
      if (!v) {
        g_critical ("%s: default of '%s' is not JSON: %s", klass->info->type,
            s->key, s->def);
        v = json_node_new (JSON_NODE_NULL);
      }
    }
    json_object_set_member (full, s->key, v);
  }
  if (ok && klass->configure) {
    node_lock (self);
    ok = klass->configure (self, full, error);
    node_unlock (self);
  }
  json_object_unref (full);
  return ok;
}

gboolean
ml_flow_node_configure_json (MLFlowNode *self, const gchar *json,
    GError **error)
{
  JsonNode *root = NULL;
  GError *err = NULL;
  gboolean ok;

  if (!json || !*json)
    return ml_flow_node_configure (self, NULL, error);
  root = json_from_string (json, &err);
  if (!root || !JSON_NODE_HOLDS_OBJECT (root)) {
    g_set_error (error, ML_FLOW_ERROR, ML_FLOW_ERROR_BAD_SETTING,
        "settings are not a JSON object%s%s", err ? ": " : "",
        err ? err->message : "");
    g_clear_error (&err);
    g_clear_pointer (&root, json_node_unref);
    return FALSE;
  }
  ok = ml_flow_node_configure (self, json_node_get_object (root), error);
  json_node_unref (root);
  return ok;
}

/* ======================================================================== */
/* running                                                                  */
/* ======================================================================== */

void
ml_flow_node_process (MLFlowNode *self, MLFlowFrame *frame)
{
  MLFlowNodeClass *klass;

  g_return_if_fail (ML_IS_FLOW_NODE (self));
  g_return_if_fail (frame != NULL && frame->meta != NULL);
  klass = ML_FLOW_NODE_GET_CLASS (self);
  g_return_if_fail (klass->process != NULL);

  if (ml_flow_node_info_get_n_ports (klass->info) == 1 &&
      !(klass->info->flags & ML_FLOW_NODE_PICKS_IMAGES))
    ml_flow_frame_pass (frame, 0);
  node_lock (self);
  klass->process (self, frame);
  node_unlock (self);
}

void
ml_flow_node_reset (MLFlowNode *self, guint source_id)
{
  g_return_if_fail (ML_IS_FLOW_NODE (self));
  if (!ML_FLOW_NODE_GET_CLASS (self)->reset)
    return;
  node_lock (self);
  ML_FLOW_NODE_GET_CLASS (self)->reset (self, source_id);
  node_unlock (self);
}

void
ml_flow_node_finish (MLFlowNode *self, MLBatchMeta *late, guint port)
{
  g_return_if_fail (ML_IS_FLOW_NODE (self));
  g_return_if_fail (late != NULL);
  if (!ML_FLOW_NODE_GET_CLASS (self)->finish)
    return;
  node_lock (self);
  ML_FLOW_NODE_GET_CLASS (self)->finish (self, late, port);
  node_unlock (self);
}

gboolean
ml_flow_node_start (MLFlowNode *self, GError **error)
{
  MLFlowNodePrivate *priv = ml_flow_node_get_instance_private (self);
  gboolean ok = TRUE;

  g_return_val_if_fail (ML_IS_FLOW_NODE (self), FALSE);
  g_atomic_int_set (&priv->failed, FALSE);
  if (!ML_FLOW_NODE_GET_CLASS (self)->start)
    return TRUE;
  node_lock (self);
  ok = ML_FLOW_NODE_GET_CLASS (self)->start (self, error);
  node_unlock (self);
  return ok;
}

void
ml_flow_node_stop (MLFlowNode *self)
{
  g_return_if_fail (ML_IS_FLOW_NODE (self));
  if (!ML_FLOW_NODE_GET_CLASS (self)->stop)
    return;
  node_lock (self);
  ML_FLOW_NODE_GET_CLASS (self)->stop (self);
  node_unlock (self);
}

void
ml_flow_node_set_report (MLFlowNode *self, MLFlowNodeReport report,
    gpointer data)
{
  MLFlowNodePrivate *priv = ml_flow_node_get_instance_private (self);

  g_return_if_fail (ML_IS_FLOW_NODE (self));
  g_mutex_lock (&priv->report_lock);
  priv->report = report;
  priv->report_data = data;
  g_mutex_unlock (&priv->report_lock);
}

void
ml_flow_node_set_did (MLFlowNode *self, MLFlowNodeDid did, gpointer data)
{
  MLFlowNodePrivate *priv = ml_flow_node_get_instance_private (self);

  g_return_if_fail (ML_IS_FLOW_NODE (self));
  g_mutex_lock (&priv->report_lock);
  priv->did = did;
  priv->did_data = data;
  g_mutex_unlock (&priv->report_lock);
}

void
ml_flow_node_did (MLFlowNode *self, const gchar *json)
{
  MLFlowNodePrivate *priv = ml_flow_node_get_instance_private (self);

  g_return_if_fail (ML_IS_FLOW_NODE (self));
  g_mutex_lock (&priv->report_lock);
  if (priv->did)
    priv->did (self, json, priv->did_data);
  g_mutex_unlock (&priv->report_lock);
}

static void
report (MLFlowNode *self, gboolean failed, const gchar *code,
    const gchar *text)
{
  MLFlowNodePrivate *priv = ml_flow_node_get_instance_private (self);

  /* the first reason is the one that counts */
  if (failed && !g_atomic_int_compare_and_exchange (&priv->failed, FALSE,
          TRUE))
    return;
  g_mutex_lock (&priv->report_lock);
  if (priv->report)
    priv->report (self, failed, code, text, priv->report_data);
  else
    g_warning ("%s: %s", ml_flow_node_get_info (self)->title, text);
  g_mutex_unlock (&priv->report_lock);
}

void
ml_flow_node_fail (MLFlowNode *self, const gchar *format, ...)
{
  va_list args;
  gchar *text;

  g_return_if_fail (ML_IS_FLOW_NODE (self));
  va_start (args, format);
  text = g_strdup_vprintf (format, args);
  va_end (args);
  report (self, TRUE, "failed", text);
  g_free (text);
}

void
ml_flow_node_warn (MLFlowNode *self, const gchar *format, ...)
{
  va_list args;
  gchar *text;

  g_return_if_fail (ML_IS_FLOW_NODE (self));
  va_start (args, format);
  text = g_strdup_vprintf (format, args);
  va_end (args);
  report (self, FALSE, "warning", text);
  g_free (text);
}

void
ml_flow_node_fail_error (MLFlowNode *self, const GError *error)
{
  g_return_if_fail (ML_IS_FLOW_NODE (self));
  report (self, TRUE, ml_flow_error_code (error, "failed"), error->message);
}

void
ml_flow_node_warn_error (MLFlowNode *self, const GError *error)
{
  g_return_if_fail (ML_IS_FLOW_NODE (self));
  report (self, FALSE, ml_flow_error_code (error, "warning"),
      error->message);
}

gboolean
ml_flow_node_has_failed (MLFlowNode *self)
{
  MLFlowNodePrivate *priv = ml_flow_node_get_instance_private (self);

  g_return_val_if_fail (ML_IS_FLOW_NODE (self), FALSE);
  return g_atomic_int_get (&priv->failed);
}

MLFlowNodeFlags
ml_flow_node_needs (MLFlowNode *self)
{
  MLFlowNodeFlags flags;

  g_return_val_if_fail (ML_IS_FLOW_NODE (self), 0);
  flags = ml_flow_node_get_info (self)->flags;
  if (ML_FLOW_NODE_GET_CLASS (self)->needs) {
    node_lock (self);
    flags |= ML_FLOW_NODE_GET_CLASS (self)->needs (self);
    node_unlock (self);
  }
  return flags;
}

void
ml_flow_values_add (GArray *values, const gchar *name, MLValueType type,
    gboolean on_image)
{
  MLFlowValueInfo v = { g_strdup (name), type, on_image, FALSE, NULL };
  g_array_append_val (values, v);
}

void
ml_flow_values_add_words (GArray *values, const gchar *name,
    const gchar *const *words, gboolean on_image)
{
  MLFlowValueInfo v = { g_strdup (name), ML_VALUE_TEXT, on_image, FALSE,
    words
  };
  g_array_append_val (values, v);
}

void
ml_flow_node_gives (MLFlowNode *self, GArray *values)
{
  g_return_if_fail (ML_IS_FLOW_NODE (self));
  if (!ML_FLOW_NODE_GET_CLASS (self)->gives)
    return;
  node_lock (self);
  ML_FLOW_NODE_GET_CLASS (self)->gives (self, values);
  node_unlock (self);
}

void
ml_flow_node_reads (MLFlowNode *self, GPtrArray *names)
{
  g_return_if_fail (ML_IS_FLOW_NODE (self));
  if (!ML_FLOW_NODE_GET_CLASS (self)->reads)
    return;
  node_lock (self);
  ML_FLOW_NODE_GET_CLASS (self)->reads (self, names);
  node_unlock (self);
}

/* ======================================================================== */
/* what a node reads and marks                                              */
/* ======================================================================== */

void
ml_flow_frame_pass (MLFlowFrame *frame, guint out)
{
  ml_frame_meta_mark (frame->meta, frame->port + out);
}

void
ml_flow_frame_pass_row (MLFlowFrame *frame, MLObjectMeta *row, guint out)
{
  ml_object_meta_mark (row, frame->port + out);
}

void
ml_flow_frame_pass_rows (MLFlowFrame *frame, guint out)
{
  for (guint i = 0; i < frame->rows->len; i++)
    ml_flow_frame_pass_row (frame, g_ptr_array_index (frame->rows, i), out);
}

void
ml_flow_frame_event (MLFlowFrame *frame, MLObjectMeta *row,
    const gchar *what)
{
  if (row)
    ml_object_meta_set_text (row, ML_FLOW_EVENT, frame->port, what, 1.0f);
  else
    ml_frame_meta_set_text (frame->meta, ML_FLOW_EVENT, frame->port, what,
        1.0f);
}

MLRect
ml_flow_rect_to_source (const MLFrameMeta *f, const MLRect *r)
{
  gdouble scale, left, top;

  if (!f->source_width || !f->source_height || !f->pipeline_width ||
      !f->pipeline_height)
    return *r;
  scale = MIN ((gdouble) f->pipeline_width / f->source_width,
      (gdouble) f->pipeline_height / f->source_height);
  left = (f->pipeline_width - f->source_width * scale) / 2;
  top = (f->pipeline_height - f->source_height * scale) / 2;
  return (MLRect) { (gfloat) ((r->left - left) / scale),
    (gfloat) ((r->top - top) / scale), (gfloat) (r->width / scale),
    (gfloat) (r->height / scale)
  };
}

/* What every object has. */
static gboolean
get_built_in (const MLFlowFrame *frame, const MLObjectMeta *o, GQuark name,
    MLValue *v)
{
  static gsize once = 0;
  static GQuark q_name, q_score, q_x, q_y, q_width, q_height, q_id;
  MLRect r;

  if (g_once_init_enter (&once)) {
    q_name = g_quark_from_static_string ("name");
    q_score = g_quark_from_static_string ("score");
    q_x = g_quark_from_static_string ("x");
    q_y = g_quark_from_static_string ("y");
    q_width = g_quark_from_static_string ("width");
    q_height = g_quark_from_static_string ("height");
    q_id = g_quark_from_static_string ("id");
    g_once_init_leave (&once, 1);
  }

  *v = (MLValue) { .name = name, .type = ML_VALUE_NUMBER, .score = 1.0f };
  if (name == q_name) {
    v->type = ML_VALUE_TEXT;
    v->text = o->label;
    v->score = o->confidence;
    return TRUE;
  }
  if (name == q_score) {
    v->number = o->confidence;
    return TRUE;
  }
  if (name == q_id) {
    v->number = (gdouble) o->object_id;
    return o->object_id != ML_UNTRACKED_OBJECT_ID;
  }
  if (name != q_x && name != q_y && name != q_width && name != q_height)
    return FALSE;
  r = ml_flow_rect_to_source (frame->meta, &o->rect);
  v->number = name == q_x ? r.left : name == q_y ? r.top :
      name == q_width ? r.width : r.height;
  return TRUE;
}

/* "text score": the name of the text, 0 if it is no such name. */
static GQuark
score_of (GQuark name)
{
  const gchar *s = g_quark_to_string (name);
  gchar *text;
  GQuark q;

  if (!g_str_has_suffix (s, " score"))
    return 0;
  text = g_strndup (s, strlen (s) - strlen (" score"));
  q = g_quark_try_string (text);
  g_free (text);
  return q;
}

/* On one object (or the frame): the value, or the score of a text. */
static gboolean
get_own (const MLFlowFrame *frame, const MLObjectMeta *o, GQuark name,
    GQuark text, MLValue *v)
{
  if (o ? ml_object_meta_get_value (o, name, frame->upstream, v) :
      ml_frame_meta_get_value (frame->meta, name, frame->upstream, v))
    return TRUE;
  if (!text || !(o ? ml_object_meta_get_value (o, text, frame->upstream, v) :
          ml_frame_meta_get_value (frame->meta, text, frame->upstream, v)) ||
      v->type != ML_VALUE_TEXT || v->score < 0)
    return FALSE;
  *v = (MLValue) { .name = name, .type = ML_VALUE_NUMBER, .node = v->node,
    .score = 1.0f, .number = v->score
  };
  return TRUE;
}

gboolean
ml_flow_frame_get_value (const MLFlowFrame *frame, const MLObjectMeta *row,
    GQuark name, gboolean of_parent, MLValue *value)
{
  GQuark text = score_of (name);

  for (const MLObjectMeta *o = of_parent ? row->parent : row; o;
      o = o->parent)
    if (get_own (frame, o, name, text, value) ||
        get_built_in (frame, o, name, value))
      return TRUE;
  return !of_parent && get_own (frame, NULL, name, text, value);
}

gboolean
ml_flow_frame_get_total (const MLFlowFrame *frame, GQuark name,
    MLValue *value)
{
  const gchar *s = g_quark_to_string (name);
  guint n = 0;

  if (get_own (frame, NULL, name, score_of (name), value))
    return TRUE;
  if (g_str_equal (s, "things"))
    n = frame->rows->len;
  else
    for (guint i = 0; i < frame->rows->len; i++) {
      const MLObjectMeta *o = g_ptr_array_index (frame->rows, i);
      n += g_str_equal (o->label, s);
    }
  *value = (MLValue) { .name = name, .type = ML_VALUE_NUMBER, .score = 1.0f,
    .number = n
  };
  return n > 0 || g_str_equal (s, "things");
}

/* ======================================================================== */
/* registry                                                                 */
/* ======================================================================== */

static GMutex reg_lock;
static GHashTable *registry;    /* name -> GType */

static void
registry_add (GType type)
{
  /* reg_lock held; the class stays: its info is used by name */
  MLFlowNodeClass *klass = g_type_class_ref (type);
  g_hash_table_insert (registry, g_strdup (klass->info->type),
      GSIZE_TO_POINTER (type));
}

static void
ensure_registry (void)
{
  if (registry)
    return;
  registry = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  registry_add (ml_flow_begin_get_type ());
  registry_add (ml_flow_filter_get_type ());
  registry_add (ml_flow_if_get_type ());
  registry_add (ml_flow_zone_get_type ());
  registry_add (ml_flow_line_get_type ());
  registry_add (ml_flow_count_get_type ());
  registry_add (ml_flow_best_get_type ());
  registry_add (ml_flow_python_get_type ());
  registry_add (ml_flow_save_get_type ());
  registry_add (ml_flow_send_get_type ());
}

void
ml_flow_node_register (GType type)
{
  MLFlowNodeClass *klass;

  g_return_if_fail (g_type_is_a (type, ML_TYPE_FLOW_NODE));
  g_return_if_fail (!G_TYPE_IS_ABSTRACT (type));
  klass = g_type_class_ref (type);
  if (!klass->info || !klass->process)
    g_critical ("%s: a node needs info and process", g_type_name (type));
  else {
    g_mutex_lock (&reg_lock);
    ensure_registry ();
    registry_add (type);
    g_mutex_unlock (&reg_lock);
  }
  g_type_class_unref (klass);
}

static gint
cmp_str (gconstpointer a, gconstpointer b)
{
  return g_strcmp0 (*(const gchar **) a, *(const gchar **) b);
}

gchar **
ml_flow_node_list (void)
{
  GPtrArray *out = g_ptr_array_new ();
  GHashTableIter it;
  gpointer k;

  g_mutex_lock (&reg_lock);
  ensure_registry ();
  g_hash_table_iter_init (&it, registry);
  while (g_hash_table_iter_next (&it, &k, NULL))
    g_ptr_array_add (out, g_strdup (k));
  g_mutex_unlock (&reg_lock);
  g_ptr_array_sort (out, cmp_str);
  g_ptr_array_add (out, NULL);
  return (gchar **) g_ptr_array_free (out, FALSE);
}

const MLFlowNodeInfo *
ml_flow_node_find_info (const gchar *name)
{
  const MLFlowNodeInfo *info = NULL;
  GType type;

  g_return_val_if_fail (name != NULL, NULL);
  g_mutex_lock (&reg_lock);
  ensure_registry ();
  type = GPOINTER_TO_SIZE (g_hash_table_lookup (registry, name));
  if (type)
    info = ((MLFlowNodeClass *) g_type_class_peek (type))->info;
  g_mutex_unlock (&reg_lock);
  return info;
}

MLFlowNode *
ml_flow_node_new (const gchar *name, GError **error)
{
  GType type;

  g_return_val_if_fail (name != NULL, NULL);
  g_mutex_lock (&reg_lock);
  ensure_registry ();
  type = GPOINTER_TO_SIZE (g_hash_table_lookup (registry, name));
  g_mutex_unlock (&reg_lock);
  if (!type) {
    gchar **names = ml_flow_node_list ();
    gchar *known = g_strjoinv (", ", names);
    g_set_error (error, ML_FLOW_ERROR, ML_FLOW_ERROR_UNKNOWN_NODE,
        "unknown node '%s' (known: %s)", name, known);
    g_free (known);
    g_strfreev (names);
    return NULL;
  }
  return g_object_new (type, NULL);
}
