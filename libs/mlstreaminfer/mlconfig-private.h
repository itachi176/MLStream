/*
 * Readers of config files (INI, GKeyFile), shared by mlinfer, the built-in
 * backend, tasks and parsers (model config files) and mlstream-app. Not
 * installed.
 *
 * A missing or empty key gives the default. A value that is there but
 * malformed is an error, never the default: running with another threshold
 * than the one in the file is worse than not starting. *error (required,
 * NULL at first) keeps the first one, so that a caller reads all its keys
 * and checks once.
 *
 * GKeyFile has no comments after a value: in "threshold=0.3 ; note" the note
 * is part of the value.
 */
#ifndef __ML_CONFIG_PRIVATE_H__
#define __ML_CONFIG_PRIVATE_H__

#include <glib.h>
#include <string.h>

G_BEGIN_DECLS

static inline void
cfg_bad_value (const gchar *g, const gchar *k, const gchar *v,
    const gchar *expected, GError **error)
{
  if (!*error)
    g_set_error (error, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
        "[%s] %s=%s: expected %s%s", g, k, v, expected, strpbrk (v, ";#") ?
        " (a comment needs a line of its own)" : "");
}

/* Without the spaces around it. kf may be NULL: no config. */
static inline gchar *
cfg_string (GKeyFile *kf, const gchar *g, const gchar *k, const gchar *def)
{
  gchar *v = kf ? g_key_file_get_string (kf, g, k, NULL) : NULL;
  if (v) {
    g_strstrip (v);
    if (*v)
      return v;
    g_free (v);
  }
  return g_strdup (def);
}

static inline gdouble
cfg_double (GKeyFile *kf, const gchar *g, const gchar *k, gdouble def,
    GError **error)
{
  gchar *v = cfg_string (kf, g, k, NULL), *end;
  gdouble d = def;

  if (v) {
    d = g_ascii_strtod (v, &end);
    if (*end) {
      cfg_bad_value (g, k, v, "a number", error);
      d = def;
    }
    g_free (v);
  }
  return d;
}

static inline gint
cfg_int (GKeyFile *kf, const gchar *g, const gchar *k, gint def,
    GError **error)
{
  gchar *v = cfg_string (kf, g, k, NULL);
  gint64 i = def;

  if (v) {
    /* (GKeyFile's own reader takes "4 000 000" for a 4) */
    if (!g_ascii_string_to_signed (v, 10, G_MININT, G_MAXINT, &i, NULL)) {
      cfg_bad_value (g, k, v, "a whole number", error);
      i = def;
    }
    g_free (v);
  }
  return (gint) i;
}

static inline gboolean
cfg_bool (GKeyFile *kf, const gchar *g, const gchar *k, gboolean def,
    GError **error)
{
  gchar *v = cfg_string (kf, g, k, NULL);
  gboolean b = def;

  if (v) {
    GError *e = NULL;
    b = g_key_file_get_boolean (kf, g, k, &e);
    if (e) {
      cfg_bad_value (g, k, v, "true or false", error);
      g_error_free (e);
      b = def;
    }
    g_free (v);
  }
  return b;
}

/* "2;3;5": *n values, NULL if none. (GKeyFile's own reader takes a word in
 * the list for a 0.) */
static inline gint *
cfg_int_list (GKeyFile *kf, const gchar *g, const gchar *k, gsize *n,
    GError **error)
{
  gchar *v = cfg_string (kf, g, k, NULL);
  gchar **items;
  gint *list;

  *n = 0;
  if (!v)
    return NULL;
  items = g_key_file_get_string_list (kf, g, k, n, NULL);
  list = g_new0 (gint, *n);
  for (gsize i = 0; i < *n; i++) {
    gint64 x = 0;
    if (!g_ascii_string_to_signed (g_strstrip (items[i]), 10, G_MININT,
            G_MAXINT, &x, NULL)) {
      cfg_bad_value (g, k, v, "whole numbers separated by ;", error);
      g_clear_pointer (&list, g_free);
      *n = 0;
      break;
    }
    list[i] = (gint) x;
  }
  g_strfreev (items);
  g_free (v);
  return list;
}

G_END_DECLS

#endif /* __ML_CONFIG_PRIVATE_H__ */
