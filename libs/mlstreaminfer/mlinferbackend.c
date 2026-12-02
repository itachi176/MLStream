/*
 * MLInferBackend: abstract base class and name -> GType registry.
 */
#include "mlstream/mlinferbackend.h"

#include <gst/gst.h>
#include <string.h>

G_DEFINE_ABSTRACT_TYPE (MLInferBackend, ml_infer_backend, G_TYPE_OBJECT);

static void
ml_infer_backend_class_init (MLInferBackendClass *klass)
{
  (void) klass;
}

static void
ml_infer_backend_init (MLInferBackend *self)
{
  (void) self;
}

gboolean
ml_infer_backend_load (MLInferBackend *self, const gchar *model_path,
    GKeyFile *config, GError **error)
{
  g_return_val_if_fail (ML_IS_INFER_BACKEND (self), FALSE);
  g_return_val_if_fail (ML_INFER_BACKEND_GET_CLASS (self)->load, FALSE);
  return ML_INFER_BACKEND_GET_CLASS (self)->load (self, model_path, config,
      error);
}

void
ml_infer_backend_get_input_info (MLInferBackend *self, MLInferInputInfo *info)
{
  g_return_if_fail (ML_IS_INFER_BACKEND (self));
  memset (info, 0, sizeof (*info));
  if (ML_INFER_BACKEND_GET_CLASS (self)->get_input_info)
    ML_INFER_BACKEND_GET_CLASS (self)->get_input_info (self, info);
}

const gchar *const *
ml_infer_backend_get_labels (MLInferBackend *self)
{
  g_return_val_if_fail (ML_IS_INFER_BACKEND (self), NULL);
  if (ML_INFER_BACKEND_GET_CLASS (self)->get_labels)
    return ML_INFER_BACKEND_GET_CLASS (self)->get_labels (self);
  return NULL;
}

gboolean
ml_infer_backend_predict (MLInferBackend *self, const CVPixelBufferRef *inputs,
    guint n, MLInferOutputFunc func, gpointer user_data, GError **error)
{
  g_return_val_if_fail (ML_IS_INFER_BACKEND (self), FALSE);
  g_return_val_if_fail (ML_INFER_BACKEND_GET_CLASS (self)->predict, FALSE);
  return ML_INFER_BACKEND_GET_CLASS (self)->predict (self, inputs, n, func,
      user_data, error);
}

/* ---- registry ----------------------------------------------------------- */

static GMutex reg_lock;
static GHashTable *registry;    /* name -> GType */

void
ml_infer_backend_register (const gchar *name, GType type)
{
  g_return_if_fail (name != NULL);
  g_return_if_fail (g_type_is_a (type, ML_TYPE_INFER_BACKEND));
  g_mutex_lock (&reg_lock);
  if (!registry)
    registry = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  g_hash_table_insert (registry, g_strdup (name), GSIZE_TO_POINTER (type));
  g_mutex_unlock (&reg_lock);
}

MLInferBackend *
ml_infer_backend_new (const gchar *name, GError **error)
{
  GType type = 0;

  g_mutex_lock (&reg_lock);
  if (registry)
    type = GPOINTER_TO_SIZE (g_hash_table_lookup (registry, name));
  g_mutex_unlock (&reg_lock);
  if (!type || G_TYPE_IS_ABSTRACT (type)) {
    gchar **names = ml_infer_backend_list ();
    gchar *known = g_strjoinv (", ", names);
    g_set_error (error, GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_SETTINGS,
        "unknown backend '%s' (known: %s)", name, known);
    g_free (known);
    g_strfreev (names);
    return NULL;
  }
  return g_object_new (type, NULL);
}

static gint
cmp_str (gconstpointer a, gconstpointer b)
{
  return g_strcmp0 (*(const gchar **) a, *(const gchar **) b);
}

gchar **
ml_infer_backend_list (void)
{
  GPtrArray *out = g_ptr_array_new ();
  GHashTableIter it;
  gpointer k;

  g_mutex_lock (&reg_lock);
  if (registry) {
    g_hash_table_iter_init (&it, registry);
    while (g_hash_table_iter_next (&it, &k, NULL))
      g_ptr_array_add (out, g_strdup (k));
  }
  g_mutex_unlock (&reg_lock);
  g_ptr_array_sort (out, cmp_str);
  g_ptr_array_add (out, NULL);
  return (gchar **) g_ptr_array_free (out, FALSE);
}
