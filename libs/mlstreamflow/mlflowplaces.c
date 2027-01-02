/*
 * Places on the picture (lines, zones, crop areas): points given per source,
 * and where they are on the frame that is being worked on or drawn.
 */
#include "mlstream/mlflownode.h"

typedef struct {
  guint n;
  MLFlowPoint p[];
} Points;

struct _MLFlowPlaces {
  gint refs;
  Points *all;                  /* "*"; NULL: only the sources listed */
  GHashTable *own;              /* source id -> Points* */
};

#define BAD(...) g_set_error (error, ML_FLOW_ERROR, \
    ML_FLOW_ERROR_BAD_SETTING, __VA_ARGS__)

static gboolean
read_coordinate (JsonNode *n, gfloat *out)
{
  GType t = n && JSON_NODE_HOLDS_VALUE (n) ? json_node_get_value_type (n) :
      G_TYPE_INVALID;
  gdouble v;

  if (t != G_TYPE_INT64 && t != G_TYPE_DOUBLE)
    return FALSE;
  v = json_node_get_double (n);
  *out = (gfloat) v;
  return v >= 0.0 && v <= 1.0;
}

static Points *
read_points (const gchar *source, JsonNode *n, guint min, guint max,
    GError **error)
{
  JsonArray *a = JSON_NODE_HOLDS_ARRAY (n) ? json_node_get_array (n) : NULL;
  guint len = a ? json_array_get_length (a) : 0;
  Points *pts;

  if (len < min || len > max) {
    if (min == max)
      BAD ("\"%s\": expected a list of %u points", source, min);
    else
      BAD ("\"%s\": expected a list of %u to %u points", source, min, max);
    return NULL;
  }
  pts = g_malloc0 (sizeof (Points) + len * sizeof (MLFlowPoint));
  pts->n = len;
  for (guint i = 0; i < len; i++) {
    JsonNode *e = json_array_get_element (a, i);
    JsonArray *xy = JSON_NODE_HOLDS_ARRAY (e) ? json_node_get_array (e) :
        NULL;

    if (!xy || json_array_get_length (xy) != 2 ||
        !read_coordinate (json_array_get_element (xy, 0), &pts->p[i].x) ||
        !read_coordinate (json_array_get_element (xy, 1), &pts->p[i].y)) {
      BAD ("\"%s\", point %u: expected [x, y], both from 0 to 1", source,
          i + 1);
      g_free (pts);
      return NULL;
    }
  }
  return pts;
}

MLFlowPlaces *
ml_flow_places_new (JsonNode *at, guint min, guint max, GError **error)
{
  MLFlowPlaces *self;
  GList *keys;
  gboolean ok = TRUE;

  if (!at || !JSON_NODE_HOLDS_OBJECT (at) ||
      json_object_get_size (json_node_get_object (at)) == 0) {
    BAD ("expected points for each source, like {\"*\": [[0.1, 0.5], "
        "[0.9, 0.5]]}");
    return NULL;
  }
  self = g_new0 (MLFlowPlaces, 1);
  self->refs = 1;
  self->own = g_hash_table_new_full (g_direct_hash, g_direct_equal, NULL,
      g_free);
  keys = json_object_get_members (json_node_get_object (at));
  for (GList *k = keys; ok && k; k = k->next) {
    const gchar *name = k->data;
    guint64 id = 0;
    Points *pts;

    if (!g_str_equal (name, "*") && !g_ascii_string_to_unsigned (name, 10, 0,
            G_MAXUINT - 1, &id, NULL)) {
      BAD ("\"%s\": expected \"*\" or the number of a source", name);
      ok = FALSE;
      break;
    }
    pts = read_points (name, json_object_get_member (json_node_get_object
            (at), name), min, max, error);
    if (!pts)
      ok = FALSE;
    else if (g_str_equal (name, "*"))
      self->all = pts;
    else
      g_hash_table_insert (self->own, GUINT_TO_POINTER ((guint) id), pts);
  }
  g_list_free (keys);
  if (!ok)
    g_clear_pointer (&self, ml_flow_places_unref);
  return self;
}

MLFlowPlaces *
ml_flow_places_ref (MLFlowPlaces *self)
{
  g_return_val_if_fail (self != NULL, NULL);
  g_atomic_int_inc (&self->refs);
  return self;
}

void
ml_flow_places_unref (MLFlowPlaces *self)
{
  if (!self || !g_atomic_int_dec_and_test (&self->refs))
    return;
  g_free (self->all);
  g_hash_table_destroy (self->own);
  g_free (self);
}

const MLFlowPoint *
ml_flow_places_get (const MLFlowPlaces *self, guint source_id, guint *n)
{
  const Points *pts;

  g_return_val_if_fail (self != NULL && n != NULL, NULL);
  pts = g_hash_table_lookup (self->own, GUINT_TO_POINTER (source_id));
  if (!pts)
    pts = self->all;
  *n = pts ? pts->n : 0;
  return pts ? pts->p : NULL;
}

MLFlowPoint
ml_flow_point_to_frame (const MLFrameMeta *f, MLFlowPoint p)
{
  guint w, h;
  gdouble x, y;

  ml_frame_meta_get_picture_size (f, &w, &h);
  x = p.x * (gdouble) w;
  y = p.y * (gdouble) h;
  if (f->source_width && f->source_height) {
    gdouble scale = MIN ((gdouble) w / f->source_width,
        (gdouble) h / f->source_height);
    gdouble sw = f->source_width * scale, sh = f->source_height * scale;
    x = (w - sw) / 2 + p.x * sw;
    y = (h - sh) / 2 + p.y * sh;
  }
  if (f->surface_rect.width > 0 && f->surface_rect.height > 0 && w && h) {
    x = f->surface_rect.left + x * f->surface_rect.width / w;
    y = f->surface_rect.top + y * f->surface_rect.height / h;
  }
  return (MLFlowPoint) { (gfloat) x, (gfloat) y };
}
