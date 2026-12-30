#include "mlinferconfig.h"

#include "mlconfig-private.h"

#include <mlstream/mlbatchmeta.h>

#include <string.h>

#define ERR(...) g_set_error (error, G_KEY_FILE_ERROR, \
    G_KEY_FILE_ERROR_INVALID_VALUE, __VA_ARGS__)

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
  GError *err = NULL;           /* first malformed value */
  gchar *s;
  gboolean ok = FALSE;

  memset (cfg, 0, sizeof (*cfg));
  if (!g_key_file_load_from_file (kf, path, G_KEY_FILE_NONE, error))
    goto out;
  cfg->path = g_strdup (path);

  /* [model] */
  cfg->backend = cfg_string (kf, "model", "backend", "coreml");
  s = cfg_string (kf, "model", "model-location", NULL);
  if (!s) {
    ERR ("%s: [model] model-location is required", path);
    goto out;
  }
  cfg->model_location = resolve (path, s);
  g_free (s);
  s = cfg_string (kf, "model", "labels-file", NULL);
  cfg->labels_file = resolve (path, s);
  g_free (s);

  /* [preprocess] */
  s = cfg_string (kf, "preprocess", "scaling", "letterbox");
  cfg->letterbox = g_str_equal (s, "letterbox");
  if (!cfg->letterbox && !g_str_equal (s, "stretch"))
    cfg_bad_value ("preprocess", "scaling", s, "letterbox or stretch", &err);
  g_free (s);
  s = cfg_string (kf, "preprocess", "scaler", "metal");
  cfg->metal_scaler = g_str_equal (s, "metal");
  if (!cfg->metal_scaler && !g_str_equal (s, "vt"))
    cfg_bad_value ("preprocess", "scaler", s, "metal or vt", &err);
  g_free (s);
  cfg->pad_value = (guint8) CLAMP (cfg_int (kf, "preprocess", "pad-value",
          114, &err), 0, 255);

  /* [inference] */
  cfg->network_type = cfg_string (kf, "inference", "network-type",
      "detector");
  s = cfg_string (kf, "inference", "process-mode", "primary");
  cfg->process_mode = g_str_equal (s, "secondary") ? ML_PROCESS_SECONDARY :
      ML_PROCESS_PRIMARY;
  if (cfg->process_mode == ML_PROCESS_PRIMARY && !g_str_equal (s, "primary"))
    cfg_bad_value ("inference", "process-mode", s, "primary or secondary",
        &err);
  g_free (s);

  cfg->interval = (guint) MAX (0, cfg_int (kf, "inference", "interval", 0,
          &err));
  cfg->unique_id = cfg_int (kf, "inference", "unique-id", 1, &err);
  cfg->operate_on_gie_id = cfg_int (kf, "inference", "operate-on-gie-id", -1,
      &err);
  cfg->operate_on_class_ids = cfg_int_list (kf, "inference",
      "operate-on-class-ids", &cfg->n_operate_on_class_ids, &err);
  cfg->min_width = (guint) MAX (0, cfg_int (kf, "inference",
          "input-object-min-width", 0, &err));
  cfg->min_height = (guint) MAX (0, cfg_int (kf, "inference",
          "input-object-min-height", 0, &err));
  cfg->reinfer_interval = (guint) MAX (0, cfg_int (kf, "inference",
          "secondary-reinfer-interval", 0, &err));
  if (err) {
    g_propagate_error (error, err);
    goto out;
  }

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
