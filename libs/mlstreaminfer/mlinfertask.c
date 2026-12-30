/*
 * MLInferTask: abstract base class and name -> GType registry (the
 * factory). The built-in tasks are in tasks/, one file each.
 */
#include "mlstream/mlinfertask.h"

#include <gst/gst.h>
#include <string.h>

G_DEFINE_ABSTRACT_TYPE (MLInferTask, ml_infer_task, G_TYPE_OBJECT);

static void
ml_infer_task_class_init (MLInferTaskClass *klass)
{
  (void) klass;
}

static void
ml_infer_task_init (MLInferTask *self)
{
  (void) self;
}

gboolean
ml_infer_task_configure (MLInferTask *self, GKeyFile *config,
    const gchar *config_path, GError **error)
{
  g_return_val_if_fail (ML_IS_INFER_TASK (self), FALSE);
  if (!ML_INFER_TASK_GET_CLASS (self)->configure)
    return TRUE;
  return ML_INFER_TASK_GET_CLASS (self)->configure (self, config, config_path,
      error);
}

gboolean
ml_infer_task_process (MLInferTask *self, const MLTensor *outputs,
    guint n_outputs, const MLInferTaskInput *input, GError **error)
{
  g_return_val_if_fail (ML_IS_INFER_TASK (self), FALSE);
  g_return_val_if_fail (ML_INFER_TASK_GET_CLASS (self)->process, FALSE);
  return ML_INFER_TASK_GET_CLASS (self)->process (self, outputs, n_outputs,
      input, error);
}

/* ======================================================================== */
/* registry                                                                 */
/* ======================================================================== */

static GMutex reg_lock;
static GHashTable *registry;    /* name -> GType */

static void
ensure_registry (void)
{
  /* reg_lock held */
  if (registry)
    return;
  registry = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  g_hash_table_insert (registry, g_strdup ("detector"),
      GSIZE_TO_POINTER (ML_TYPE_DETECTOR_TASK));
  g_hash_table_insert (registry, g_strdup ("classifier"),
      GSIZE_TO_POINTER (ML_TYPE_CLASSIFIER_TASK));
  g_hash_table_insert (registry, g_strdup ("ctc"),
      GSIZE_TO_POINTER (ML_TYPE_CTC_TASK));
}

void
ml_infer_task_register (const gchar *name, GType type)
{
  g_return_if_fail (name != NULL);
  g_return_if_fail (g_type_is_a (type, ML_TYPE_INFER_TASK));
  g_mutex_lock (&reg_lock);
  ensure_registry ();
  g_hash_table_insert (registry, g_strdup (name), GSIZE_TO_POINTER (type));
  g_mutex_unlock (&reg_lock);
}

static gint
cmp_str (gconstpointer a, gconstpointer b)
{
  return g_strcmp0 (*(const gchar **) a, *(const gchar **) b);
}

gchar **
ml_infer_task_list (void)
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

MLInferTask *
ml_infer_task_new (const gchar *name, GError **error)
{
  GType type;

  g_mutex_lock (&reg_lock);
  ensure_registry ();
  type = GPOINTER_TO_SIZE (g_hash_table_lookup (registry, name));
  g_mutex_unlock (&reg_lock);
  if (!type || G_TYPE_IS_ABSTRACT (type)) {
    gchar **names = ml_infer_task_list ();
    gchar *known = g_strjoinv (", ", names);
    g_set_error (error, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
        "unknown network-type '%s' (known: %s)", name, known);
    g_free (known);
    g_strfreev (names);
    return NULL;
  }
  return g_object_new (type, NULL);
}
