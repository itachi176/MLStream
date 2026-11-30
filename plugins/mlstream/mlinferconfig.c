#include "mlinferconfig.h"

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

static gdouble
get_double (GKeyFile *kf, const gchar *group, const gchar *key, gdouble def)
{
  GError *e = NULL;
  gdouble v = g_key_file_get_double (kf, group, key, &e);
  if (e) {
    g_error_free (e);
    return def;
  }
  return v;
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

static gboolean
get_bool (GKeyFile *kf, const gchar *group, const gchar *key, gboolean def)
{
  GError *e = NULL;
  gboolean v = g_key_file_get_boolean (kf, group, key, &e);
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
  cfg->compute_units = get_string (kf, "model", "compute-units", "all");
  if (!g_strv_contains ((const gchar *[]) {"all", "ane", "gpu", "cpu", NULL},
          cfg->compute_units)) {
    ERR ("%s: compute-units must be all|ane|gpu|cpu", path);
    goto out;
  }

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
  s = get_string (kf, "inference", "network-type", "detector");
  if (!g_str_equal (s, "detector")) {
    ERR ("%s: network-type '%s' not supported yet (detector only)", path, s);
    g_free (s);
    goto out;
  }
  g_free (s);
  cfg->network_type = ML_NETWORK_DETECTOR;

  s = get_string (kf, "inference", "process-mode", "primary");
  if (!g_str_equal (s, "primary")) {
    ERR ("%s: process-mode '%s' not supported yet (primary only)", path, s);
    g_free (s);
    goto out;
  }
  g_free (s);
  cfg->process_mode = ML_PROCESS_PRIMARY;

  cfg->interval = (guint) MAX (0, get_int (kf, "inference", "interval", 0));
  cfg->unique_id = get_int (kf, "inference", "unique-id", 1);

  /* [parser] */
  cfg->parser = get_string (kf, "parser", "name", "yolo");
  if (!ml_infer_get_detector_parser (cfg->parser)) {
    ERR ("%s: unknown parser '%s'", path, cfg->parser);
    goto out;
  }

  /* [detector] */
  cfg->detector.threshold = get_double (kf, "detector", "threshold", 0.25);
  cfg->detector.nms_iou = get_double (kf, "detector", "nms-iou", 0.45);
  cfg->detector.class_agnostic_nms =
      get_bool (kf, "detector", "class-agnostic-nms", FALSE);
  cfg->detector.max_detections =
      (guint) MAX (0, get_int (kf, "detector", "max-detections", 300));
  cfg->detector.num_classes =
      (guint) MAX (0, get_int (kf, "detector", "num-classes", 0));
  cfg->filter_classes = g_key_file_get_integer_list (kf, "detector",
      "filter-classes", &cfg->n_filter_classes, NULL);

  ok = TRUE;
out:
  g_key_file_free (kf);
  if (!ok)
    ml_infer_config_clear (cfg);
  return ok;
}

void
ml_infer_config_clear (MLInferConfig *cfg)
{
  g_free (cfg->path);
  g_free (cfg->model_location);
  g_free (cfg->labels_file);
  g_free (cfg->compute_units);
  g_free (cfg->parser);
  g_free (cfg->filter_classes);
  memset (cfg, 0, sizeof (*cfg));
}

gboolean
ml_infer_config_keeps_class (const MLInferConfig *cfg, gint class_id)
{
  if (!cfg->filter_classes)
    return TRUE;
  for (gsize i = 0; i < cfg->n_filter_classes; i++)
    if (cfg->filter_classes[i] == class_id)
      return TRUE;
  return FALSE;
}
