/*
 * Internal to libmlstreaminfer: helpers shared by the built-in tasks
 * (the files in tasks/). Not installed.
 */
#ifndef __ML_INFER_TASK_PRIVATE_H__
#define __ML_INFER_TASK_PRIVATE_H__

#include "mlconfig-private.h"
#include "mlstream/mlinfertask.h"

#include <gst/gst.h>

G_BEGIN_DECLS

#define CFG_ERR(...) g_set_error (error, G_KEY_FILE_ERROR, \
    G_KEY_FILE_ERROR_INVALID_VALUE, __VA_ARGS__)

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

/* parsers/db.c: check its [parser] keys once, when the config is loaded (the
 * parser reads them for every frame). */
gboolean ml_db_check_config (GKeyFile *kf, GError **error);

G_END_DECLS

#endif /* __ML_INFER_TASK_PRIVATE_H__ */
