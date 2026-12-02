#include "mlinferconfig.h"

#include <mlstream/mlbatchmeta.h>

#include <string.h>

#define ERR(...) g_set_error (error, G_KEY_FILE_ERROR, \
    G_KEY_FILE_ERROR_INVALID_VALUE, __VA_ARGS__)

static gchar *
get_string (GKeyFile *kf, const gchar *group, const gchar *key,
    const gchar *def)
{
  gchar *v = g_key_file_get_string (kf, group, key, NULL);
  if (v) {
    g_strstrip (v);
    if (*v)
      return v;
    g_free (v);
  }
  return g_strdup (def);
}

static gint
get_int (GKeyFile *kf, const gchar *group, const gchar *key, gint def)
{
  GError *e = NULL;
  gint v = g_key_file_get_integer (kf, group, key, &e);
  if (e) {
    g_error_free (e);
    return def;
  }
  return v;
}

/* Paths in the file are relative to the file's directory. */
static gchar *
resolve (const gchar *cfg_path, const gchar *p)
{
  gchar *dir, *abs;

  if (!p)
    return NULL;
  if (g_path_is_absolute (p))
    return g_strdup (p);
  dir = g_path_get_dirname (cfg_path);
  abs = g_build_filename (dir, p, NULL);
  g_free (dir);
  return abs;
}

gboolean
ml_infer_config_load (MLInferConfig *cfg, const gchar *path, GError **error)
{
  GKeyFile *kf = g_key_file_new ();
  gchar *s;
  gboolean ok = FALSE;

  memset (cfg, 0, sizeof (*cfg));
  if (!g_key_file_load_from_file (kf, path, G_KEY_FILE_NONE, error))
    goto out;
  cfg->path = g_strdup (path);

  /* [model] */
  cfg->backend = get_string (kf, "model", "backend", "coreml");
  s = get_string (kf, "model", "model-location", NULL);
  if (!s) {
    ERR ("%s: [model] model-location is required", path);
    goto out;
  }
  cfg->model_location = resolve (path, s);
  g_free (s);
  s = get_string (kf, "model", "labels-file", NULL);
  cfg->labels_file = resolve (path, s);
  g_free (s);

  /* [preprocess] */
  s = get_string (kf, "preprocess", "scaling", "letterbox");
  if (g_str_equal (s, "letterbox"))
    cfg->letterbox = TRUE;
  else if (g_str_equal (s, "stretch"))
    cfg->letterbox = FALSE;
  else {
    ERR ("%s: scaling must be letterbox|stretch", path);
    g_free (s);
    goto out;
  }
  g_free (s);
  s = get_string (kf, "preprocess", "scaler", "metal");
  if (g_str_equal (s, "metal"))
    cfg->metal_scaler = TRUE;
  else if (g_str_equal (s, "vt"))
    cfg->metal_scaler = FALSE;
  else {
    ERR ("%s: scaler must be metal|vt", path);
    g_free (s);
    goto out;
  }
  g_free (s);
  cfg->pad_value = (guint8) CLAMP (get_int (kf, "preprocess", "pad-value",
          114), 0, 255);

  /* [inference] */
  cfg->network_type = get_string (kf, "inference", "network-type",
      "detector");
  s = get_string (kf, "inference", "process-mode", "primary");
  if (g_str_equal (s, "primary"))
    cfg->process_mode = ML_PROCESS_PRIMARY;
  else if (g_str_equal (s, "secondary"))
    cfg->process_mode = ML_PROCESS_SECONDARY;
  else {
    ERR ("%s: process-mode must be primary|secondary", path);
    g_free (s);
    goto out;
  }
  g_free (s);

  cfg->interval = (guint) MAX (0, get_int (kf, "inference", "interval", 0));
  cfg->unique_id = get_int (kf, "inference", "unique-id", 1);
  cfg->operate_on_gie_id = get_int (kf, "inference", "operate-on-gie-id", -1);
  cfg->operate_on_class_ids = g_key_file_get_integer_list (kf, "inference",
      "operate-on-class-ids", &cfg->n_operate_on_class_ids, NULL);
  cfg->min_width = (guint) MAX (0, get_int (kf, "inference",
          "input-object-min-width", 0));
  cfg->min_height = (guint) MAX (0, get_int (kf, "inference",
          "input-object-min-height", 0));
  cfg->reinfer_interval = (guint) MAX (0, get_int (kf, "inference",
          "secondary-reinfer-interval", 0));

  cfg->kf = g_key_file_ref (kf);
  ok = TRUE;
out:
  g_key_file_unref (kf);
  if (!ok)
    ml_infer_config_clear (cfg);
  return ok;
}

void
ml_infer_config_clear (MLInferConfig *cfg)
{
  g_free (cfg->path);
  if (cfg->kf)
    g_key_file_unref (cfg->kf);
  g_free (cfg->backend);
  g_free (cfg->model_location);
  g_free (cfg->labels_file);
  g_free (cfg->network_type);
  g_free (cfg->operate_on_class_ids);
  memset (cfg, 0, sizeof (*cfg));
}

gboolean
ml_infer_config_wants_object (const MLInferConfig *cfg, const MLObjectMeta *o)
{
  if (cfg->operate_on_gie_id >= 0 &&
      o->unique_component_id != cfg->operate_on_gie_id)
    return FALSE;
  if (o->rect.width < cfg->min_width || o->rect.height < cfg->min_height ||
      o->rect.width < 1.0f || o->rect.height < 1.0f)
    return FALSE;
  if (!cfg->operate_on_class_ids)
    return TRUE;
  for (gsize i = 0; i < cfg->n_operate_on_class_ids; i++)
    if (cfg->operate_on_class_ids[i] == o->class_id)
      return TRUE;
  return FALSE;
}
