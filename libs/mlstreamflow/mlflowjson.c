/*
 * JSON texts of a flow: settings for elements, and what nodes put out.
 */
#include "mlflow-private.h"

#include <math.h>
#include <string.h>

void
ml_flow_json_append_number (GString *s, gdouble v)
{
  gchar buf[G_ASCII_DTOSTR_BUF_SIZE];

  g_string_append (s, isfinite (v) ? g_ascii_formatd (buf, sizeof (buf),
          "%.10g", v) : "null");
}

void
ml_flow_json_append_string (GString *s, const gchar *text)
{
  g_string_append_c (s, '"');
  for (const gchar *p = text; *p; p++) {
    if (*p == '"' || *p == '\\')
      g_string_append_printf (s, "\\%c", *p);
    else if (*p == '\n')
      g_string_append (s, "\\n");
    else if (*p == '\t')
      g_string_append (s, "\\t");
    else if ((guchar) *p < 0x20)
      g_string_append_printf (s, "\\u%04x", (guint) (guchar) *p);
    else
      g_string_append_c (s, *p);
  }
  g_string_append_c (s, '"');
}

static void append_node (GString *s, JsonNode *n);

static void
append_object (GString *s, JsonObject *o)
{
  GList *keys = json_object_get_members (o);

  g_string_append_c (s, '{');
  for (GList *k = keys; k; k = k->next) {
    if (k != keys)
      g_string_append_c (s, ',');
    ml_flow_json_append_string (s, k->data);
    g_string_append_c (s, ':');
    append_node (s, json_object_get_member (o, k->data));
  }
  g_string_append_c (s, '}');
  g_list_free (keys);
}

static void
append_node (GString *s, JsonNode *n)
{
  GType t;

  if (JSON_NODE_HOLDS_OBJECT (n)) {
    append_object (s, json_node_get_object (n));
  } else if (JSON_NODE_HOLDS_ARRAY (n)) {
    JsonArray *a = json_node_get_array (n);
    g_string_append_c (s, '[');
    for (guint i = 0; i < json_array_get_length (a); i++) {
      if (i)
        g_string_append_c (s, ',');
      append_node (s, json_array_get_element (a, i));
    }
    g_string_append_c (s, ']');
  } else if (JSON_NODE_HOLDS_NULL (n)) {
    g_string_append (s, "null");
  } else if ((t = json_node_get_value_type (n)) == G_TYPE_STRING) {
    ml_flow_json_append_string (s, json_node_get_string (n));
  } else if (t == G_TYPE_BOOLEAN) {
    g_string_append (s, json_node_get_boolean (n) ? "true" : "false");
  } else if (t == G_TYPE_INT64) {
    g_string_append_printf (s, "%" G_GINT64_FORMAT, json_node_get_int (n));
  } else {
    ml_flow_json_append_number (s, json_node_get_double (n));
  }
}

gchar *
ml_flow_json_text (JsonNode *node)
{
  GString *s = g_string_new (NULL);
  append_node (s, node);
  return g_string_free (s, FALSE);
}

gchar *
ml_flow_json_object_text (JsonObject *object)
{
  GString *s = g_string_new (NULL);
  append_object (s, object);
  return g_string_free (s, FALSE);
}

/* ---- rows ----------------------------------------------------------------- */

/* Scores are floats: 0.97, not 0.97000002861. */
static gdouble
short_number (gdouble v)
{
  return round (v * 1e4) / 1e4;
}

static void
add_value (JsonObject *o, const MLValue *v)
{
  const gchar *name = g_quark_to_string (v->name);

  if (name[0] == '.')           /* between nodes */
    return;
  if (v->type == ML_VALUE_NUMBER) {
    json_object_set_double_member (o, name, v->number);
  } else if (v->type == ML_VALUE_TEXT) {
    gchar *score = g_strconcat (name, " score", NULL);
    gchar *text = g_utf8_make_valid (v->text, -1);
    json_object_set_string_member (o, name, text);
    if (v->score >= 0)
      json_object_set_double_member (o, score, short_number (v->score));
    g_free (text);
    g_free (score);
  }
}

static JsonArray *
box_of (const MLFrameMeta *frame, const MLObjectMeta *row, gboolean raw)
{
  MLRect r = ml_flow_rect_to_source (frame, raw && row->detector_rect.width >
      0 ? &row->detector_rect : &row->rect);
  JsonArray *a = json_array_new ();

  json_array_add_int_element (a, (gint64) lroundf (r.left));
  json_array_add_int_element (a, (gint64) lroundf (r.top));
  json_array_add_int_element (a, (gint64) lroundf (r.width));
  json_array_add_int_element (a, (gint64) lroundf (r.height));
  return a;
}

static void
add_name (JsonObject *o, const MLObjectMeta *row, gboolean id)
{
  gchar *name = g_utf8_make_valid (row->label, -1);

  json_object_set_string_member (o, "name", name);
  g_free (name);
  if (id && row->object_id != ML_UNTRACKED_OBJECT_ID)
    json_object_set_int_member (o, "id", (gint64) row->object_id);
}

JsonObject *
ml_flow_json_values (const MLFrameMeta *frame, const MLObjectMeta *row,
    guint64 nodes, gboolean id, gboolean raw)
{
  JsonObject *o = json_object_new ();
  guint n = row ? ml_object_meta_get_num_values (row) :
      ml_frame_meta_get_num_values (frame);

  if (row) {
    add_name (o, row, id);
    json_object_set_array_member (o, "box", box_of (frame, row, raw));
    json_object_set_double_member (o, "score",
        short_number (row->confidence));
  }
  for (guint i = 0; i < n; i++) {
    MLValue v;
    if ((row ? ml_object_meta_get_nth_value (row, i, &v) :
            ml_frame_meta_get_nth_value (frame, i, &v)) &&
        (ML_PORT_MASK (v.node) & nodes))
      add_value (o, &v);
  }
  if (row && row->parent) {
    JsonObject *p = json_object_new ();
    add_name (p, row->parent, id);
    json_object_set_object_member (o, "parent", p);
  }
  return o;
}
