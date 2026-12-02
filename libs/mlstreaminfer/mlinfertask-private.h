/*
 * Internal to libmlstreaminfer: helpers shared by the built-in tasks
 * (the files in tasks/). Not installed.
 */
#ifndef __ML_INFER_TASK_PRIVATE_H__
#define __ML_INFER_TASK_PRIVATE_H__

#include "mlstream/mlinfertask.h"

#include <gst/gst.h>

G_BEGIN_DECLS

#define CFG_ERR(...) g_set_error (error, G_KEY_FILE_ERROR, \
    G_KEY_FILE_ERROR_INVALID_VALUE, __VA_ARGS__)

static inline gdouble
cfg_double (GKeyFile *kf, const gchar *g, const gchar *k, gdouble def)
{
  GError *e = NULL;
  gdouble v = g_key_file_get_double (kf, g, k, &e);
  if (e) {
    g_error_free (e);
    return def;
  }
  return v;
}

static inline gint
cfg_int (GKeyFile *kf, const gchar *g, const gchar *k, gint def)
{
  GError *e = NULL;
  gint v = g_key_file_get_integer (kf, g, k, &e);
  if (e) {
    g_error_free (e);
    return def;
  }
  return v;
}

static inline gboolean
cfg_bool (GKeyFile *kf, const gchar *g, const gchar *k, gboolean def)
{
  GError *e = NULL;
  gboolean v = g_key_file_get_boolean (kf, g, k, &e);
  if (e) {
    g_error_free (e);
    return def;
  }
  return v;
}

static inline gchar *
cfg_string (GKeyFile *kf, const gchar *g, const gchar *k, const gchar *def)
{
  gchar *v = g_key_file_get_string (kf, g, k, NULL);
  if (v) {
    g_strstrip (v);
    if (*v)
      return v;
    g_free (v);
  }
  return g_strdup (def);
}

static inline const gchar *
label_at (const gchar *const *labels, gint class_id)
{
  if (!labels || class_id < 0)
    return NULL;
  for (gint i = 0; labels[i]; i++)
    if (i == class_id)
      return labels[i];
  return NULL;
}

G_END_DECLS

#endif /* __ML_INFER_TASK_PRIVATE_H__ */
