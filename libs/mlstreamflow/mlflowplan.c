/*
 * From the nodes and wires of a flow to one straight chain of elements, and
 * everything that can be wrong with a flow before it runs.
 *
 * The nodes are put in the order of the wires. A wire is a mark on images and
 * objects: a node gets the marks of the output ports wired to it (in-marks)
 * and leaves its own (out-port). Crop has no element: it tells the next model
 * where to look, and what goes into it is what comes out.
 */
#include "mlflow-private.h"

#include <dlfcn.h>
#include <math.h>
#include <string.h>
#include <mlstream/mlutil.h>

#define MAX_PORTS 64
#define MAX_SOURCES ML_MAX_BATCH_SIZE

typedef enum {
  T_UNKNOWN,
  T_SOURCE,
  T_DETECT,
  T_CLASSIFY,
  T_READTEXT,
  T_TRACK,
  T_CROP,
  T_SHOW,
  T_LIGHT,                      /* MLFlowNode, in an mlnode */
} Type;

typedef struct {
  guint from, out;              /* node, its output */
} Input;

/* A model: a config file of ours, with another model file in it if it is the
 * user's own. */
typedef struct {
  gchar *ini, *file, *labels_file;
  gchar **names;                /* NULL: not known before it is loaded */
  gboolean own, any_name;
} Model;

#define NO_CROP -1
#define TWO_CROPS -2
/* mltracker's track-low-thresh */
#define WEAK_SCORE 0.1

typedef struct {
  FlowNode *n;
  Type type;
  const MLFlowNodeInfo *info;
  JsonObject *full;             /* all settings; defaults for wrong ones */
  JsonObject *set;              /* T_LIGHT: what the node gets: those of the
                                 * file and what the flow fills in */
  MLFlowNode *node;             /* T_LIGHT, to ask it */
  GArray *in;                   /* Input */
  gboolean leads_on;            /* a wire starts here */
  gint port;                    /* -1: none */
  gint crop;                    /* node index, or as above */
  gboolean crop_used;
  Model model;
  gboolean primary;             /* model: looks at the image or a region */
  gint gie;                     /* secondary: things of this port, -1: all */
  FlowPlanNode plan;
} Node;

typedef struct {
  MLFlow *flow;
  GPtrArray *issues;
  gboolean failed;
  guint n;
  Node *nodes;
  guint *order;                 /* node indices along the chain */
  gboolean *before;             /* [a * n + b]: b is before a */
  GPtrArray *uris;
  gchar *config_dir;
} Plan;

/* ---- issues --------------------------------------------------------------- */

MLFlowIssue *
ml_flow_issue_new (const gchar *node, const gchar *setting,
    const gchar *code, gboolean warning, const gchar *format, ...)
{
  MLFlowIssue *s = g_new0 (MLFlowIssue, 1);
  va_list args;

  s->node = g_strdup (node);
  s->setting = g_strdup (setting);
  s->code = g_intern_string (code);
  s->warning = warning;
  va_start (args, format);
  s->text = g_strdup_vprintf (format, args);
  va_end (args);
  return s;
}

void
ml_flow_issue_free (gpointer p)
{
  MLFlowIssue *s = p;
  g_free (s->node);
  g_free (s->setting);
  g_free (s->text);
  g_free (s);
}

#define BAD(node, setting, code, ...) \
  G_STMT_START { \
    Node *bad_node_ = (node); \
    p->failed = TRUE; \
    g_ptr_array_add (p->issues, ml_flow_issue_new (bad_node_ ? \
            bad_node_->n->id : NULL, setting, code, FALSE, __VA_ARGS__)); \
  } G_STMT_END
#define WARN(node, code, ...) \
  g_ptr_array_add (p->issues, ml_flow_issue_new ((node)->n->id, NULL, code, \
          TRUE, __VA_ARGS__))

/* ---- settings ------------------------------------------------------------- */

static JsonNode *
get (const Node *x, const gchar *key)
{
  return json_object_get_member (x->full, key);
}

static const gchar *
get_text (const Node *x, const gchar *key)
{
  return json_node_get_string (get (x, key));
}

static gdouble
get_number (const Node *x, const gchar *key)
{
  return json_node_get_double (get (x, key));
}

static gboolean
is_pick (const Node *x, const gchar *key, const gchar *value)
{
  return g_str_equal (get_text (x, key), value);
}

static gboolean
is_text (JsonNode *n)
{
  return n && JSON_NODE_HOLDS_VALUE (n) &&
      json_node_get_value_type (n) == G_TYPE_STRING;
}

/* "at: test 1 ...", "s = 2: ...": the setting an error of a node is about. */
static const gchar *
setting_of (const MLFlowNodeInfo *info, const gchar *text)
{
  for (const MLFlowSetting *s = info->settings; s && s->key; s++) {
    gsize len = strlen (s->key);
    if (g_str_has_prefix (text, s->key) && (text[len] == ':' ||
            text[len] == ' '))
      return s->key;
  }
  return NULL;
}

/* "if: test 1: ..." -> "test 1: ..." */
static const gchar *
without_key (const gchar *key, const gchar *text)
{
  gsize len = key ? strlen (key) : 0;
  return key && text[len] == ':' && text[len + 1] == ' ' ? text + len + 2 :
      text;
}

static void
check_settings (Plan *p, Node *x)
{
  GList *keys = json_object_get_members (x->n->set);
  GError *err = NULL;
  gboolean ok = TRUE;

  for (GList *k = keys; k; k = k->next) {
    const MLFlowSetting *s = x->info->settings;
    while (s && s->key && !g_str_equal (s->key, k->data))
      s++;
    if (!s || !s->key || s->hidden) {
      BAD (x, k->data, "unknown-setting", "%s has no setting '%s'",
          x->info->title, (gchar *) k->data);
      ok = FALSE;
    }
  }
  g_list_free (keys);

  x->full = json_object_new ();
  for (const MLFlowSetting *s = x->info->settings; s && s->key; s++) {
    JsonNode *v = json_object_get_member (x->n->set, s->key);

    if (v && !ml_flow_setting_check (s, v, &err)) {
      BAD (x, s->key, "bad-setting", "%s", err->message);
      g_clear_error (&err);
      v = NULL;
      ok = FALSE;
    }
    for (const MLFlowOption *o = s->options; v && o && o->value; o++)
      if (o->later && g_str_equal (o->value, json_node_get_string (v))) {
        BAD (x, s->key, "not-yet", "'%s' does not work yet", o->label);
        v = NULL;
        ok = FALSE;
        break;
      }
    json_object_set_member (x->full, s->key, v ? json_node_copy (v) :
        json_from_string (s->def, NULL));
  }

  if (x->type != T_LIGHT)
    return;
  x->set = json_object_new ();
  keys = ok ? json_object_get_members (x->n->set) : NULL;
  for (GList *k = keys; k; k = k->next)
    json_object_set_member (x->set, k->data,
        json_node_copy (json_object_get_member (x->n->set, k->data)));
  g_list_free (keys);
  x->node = ml_flow_node_new (x->n->type, NULL);
  if (!ml_flow_node_configure (x->node, ok ? x->n->set : NULL, &err)) {
    if (ok) {
      const gchar *key = setting_of (x->info, err->message);
      BAD (x, key, "bad-setting", "%s", without_key (key, err->message));
      for (const MLFlowSetting *s = x->info->settings; key && s->key; s++)
        if (g_str_equal (s->key, key))
          json_object_set_member (x->full, key, json_from_string (s->def,
                  NULL));
    }
    g_clear_error (&err);
    /* so that it can still be asked, without saying this again */
    json_object_unref (x->set);
    x->set = json_object_new ();
    ml_flow_node_configure (x->node, NULL, NULL);
  }
}

/* ---- Source --------------------------------------------------------------- */

static gchar *
full_path (Plan *p, const gchar *path)
{
  gchar *home = g_str_has_prefix (path, "~/") ?
      g_build_filename (g_get_home_dir (), path + 2, NULL) : NULL;
  gchar *full = g_canonicalize_filename (home ? home : path, p->flow->dir);

  g_free (home);
  return full;
}

static const gchar *
password_for (Plan *p, const gchar *host)
{
  const gchar *pw = g_hash_table_lookup (p->flow->passwords, host);
  gchar *var;

  if (!pw)
    pw = g_hash_table_lookup (p->flow->passwords, "");
  if (pw)
    return pw;
  var = g_strdup_printf ("MLSTREAM_PASSWORD_%s", host);
  for (gchar *c = var; *c; c++)
    if (!g_ascii_isalnum (*c))
      *c = '_';
  pw = g_getenv (var);
  g_free (var);
  return pw ? pw : g_getenv ("MLSTREAM_PASSWORD");
}

/* rtsp://user@host/... -> rtsp://user:password@host/... if there is one. */
static gchar *
with_password (Plan *p, const gchar *url)
{
  const gchar *start = strstr (url, "://") + 3;
  const gchar *end = start + strcspn (start, "/?#");
  const gchar *at = g_strrstr_len (start, end - start, "@");
  gchar *host, *safe, *out;
  const gchar *pw;

  if (!at || memchr (start, ':', at - start))
    return g_strdup (url);
  host = g_strndup (at + 1, end - at - 1);
  if (host[0] != '[' && strchr (host, ':'))
    *strchr (host, ':') = '\0';
  pw = password_for (p, host);
  g_free (host);
  if (!pw)
    return g_strdup (url);
  safe = g_uri_escape_string (pw, NULL, FALSE);
  out = g_strdup_printf ("%.*s:%s%s", (int) (at - url), url, safe, at);
  g_free (safe);
  return out;
}

static void
add_source (Plan *p, Node *x, const gchar *key, const gchar *v,
    gboolean camera)
{
  gchar *path, *uri = NULL, *shown = ml_hide_passwords (v);
  gboolean rtsp = g_str_has_prefix (v, "rtsp://") ||
      g_str_has_prefix (v, "rtsps://");

  if (camera && !rtsp) {
    BAD (x, key, "bad-setting", "'%s': expected an address like "
        "rtsp://192.168.1.20/stream", shown);
  } else if (camera) {
    uri = with_password (p, v);
  } else if (rtsp) {
    BAD (x, key, "bad-setting", "'%s' is a camera: choose from = rtsp",
        shown);
  } else if (strstr (v, "://")) {
    uri = g_strdup (v);
  } else {
    path = full_path (p, v);
    if (g_file_test (path, G_FILE_TEST_IS_REGULAR))
      uri = gst_filename_to_uri (path, NULL);
    else
      BAD (x, key, "bad-setting", "there is no file %s", path);
    g_free (path);
  }
  g_free (shown);
  if (uri)
    g_ptr_array_add (p->uris, uri);
}

static void
check_source (Plan *p, Node *x)
{
  gboolean camera = is_pick (x, "from", "rtsp");
  const gchar *key = camera ? "url" : "v";
  JsonNode *v = get (x, key);
  JsonArray *a;
  guint len;

  if (is_text (v) && camera) {
    add_source (p, x, key, json_node_get_string (v), camera);
    return;
  }
  a = JSON_NODE_HOLDS_ARRAY (v) ? json_node_get_array (v) : NULL;
  len = a ? json_array_get_length (a) : 0;
  if (len == 0 || len > MAX_SOURCES) {
    BAD (x, key, "bad-setting", len ? "%s: at most %d in one flow" :
        "expected a list of %s, 1 to %d", camera ? "addresses" : "files",
        MAX_SOURCES);
    return;
  }
  for (guint i = 0; i < len; i++) {
    JsonNode *e = json_array_get_element (a, i);
    if (is_text (e))
      add_source (p, x, key, json_node_get_string (e), camera);
    else
      BAD (x, key, "bad-setting", "number %u in the list: expected a text",
          i + 1);
  }
}

/* ---- models --------------------------------------------------------------- */

/* Where our config files are: next to this library, however it was
 * installed. */
static gchar *
find_configs (void)
{
  static const gchar *const places[] = {
    "../../configs",            /* build/libs */
    "../share/mlstream/configs",        /* <prefix>/lib */
    "../Resources/configs",     /* an app: Contents/Frameworks */
    NULL
  };
  const gchar *env = g_getenv ("MLSTREAM_CONFIG_DIR");
  Dl_info lib;
  gchar *dir, *out = NULL;

  if (env && *env)
    return g_strdup (env);
  if (!dladdr ((void *) ml_flow_plan, &lib))
    return g_strdup ("configs");
  dir = g_path_get_dirname (lib.dli_fname);
  for (guint i = 0; places[i] && !out; i++) {
    gchar *d = g_build_filename (dir, places[i], NULL);
    gchar *f = g_build_filename (d, "deim_n.ini", NULL);
    if (g_file_test (f, G_FILE_TEST_EXISTS))
      out = g_canonicalize_filename (d, NULL);
    g_free (f);
    g_free (d);
  }
  g_free (dir);
  return out ? out : g_strdup ("configs");
}

static gchar *
beside (const gchar *file, const gchar *path)
{
  gchar *dir = g_path_get_dirname (file);
  gchar *full = g_canonicalize_filename (path, dir);
  g_free (dir);
  return full;
}

static gchar **
read_lines (const gchar *path)
{
  gchar *text, **lines;

  if (!path || !g_file_get_contents (path, &text, NULL, NULL))
    return NULL;
  g_strchomp (text);
  lines = g_strsplit (text, "\n", -1);
  for (gchar **s = lines; *s; s++)
    g_strstrip (*s);
  g_free (text);
  return lines;
}

/* One of our config files: its model must be there. */
static void
use_config (Plan *p, Node *x, const gchar *key, const gchar *ini)
{
  Model *m = &x->model;
  GKeyFile *kf = g_key_file_new ();
  GError *err = NULL;
  gchar *file = NULL, *labels, *full;

  m->ini = g_build_filename (p->config_dir, ini, NULL);
  if (!g_key_file_load_from_file (kf, m->ini, G_KEY_FILE_NONE, &err)) {
    BAD (x, key, "model-missing", "%s: %s (MLSTREAM_CONFIG_DIR is the "
        "directory of the config files)", m->ini, err->message);
    g_error_free (err);
  } else if (!m->own) {
    file = g_key_file_get_string (kf, "model", "model-location", NULL);
    full = beside (m->ini, file ? g_strstrip (file) : "");
    if (!g_file_test (full, G_FILE_TEST_EXISTS))
      BAD (x, key, "model-missing", "the model %s is not there (README: "
          "Exporting models)", full);
    g_free (full);
    labels = m->labels_file ? NULL : g_key_file_get_string (kf, "model",
        "labels-file", NULL);
    full = m->labels_file ? g_strdup (m->labels_file) : labels ?
        beside (m->ini, g_strstrip (labels)) : NULL;
    m->names = read_lines (full);
    g_free (full);
    g_free (labels);
    g_free (file);
  }
  g_key_file_unref (kf);
}

/* {"file": "plate.mlpackage", "kind": "yolo", "labels": "plate.txt"} */
static void
use_own_model (Plan *p, Node *x, JsonObject *o)
{
  static const gchar *const keys[] = { "file", "kind", "labels", NULL };
  gboolean detect = x->type == T_DETECT;
  JsonNode *file = json_object_get_member (o, "file");
  JsonNode *kind = json_object_get_member (o, "kind");
  JsonNode *labels = json_object_get_member (o, "labels");
  const gchar *k = is_text (kind) ? json_node_get_string (kind) : NULL;
  GList *members = json_object_get_members (o);
  Model *m = &x->model;

  m->own = TRUE;
  for (GList *l = members; l; l = l->next)
    if (!g_strv_contains (keys, l->data) || (!detect &&
            g_str_equal (l->data, "kind")))
      BAD (x, "m", "bad-setting", "unknown key '%s' (known: %s)",
          (gchar *) l->data, detect ? "file, kind, labels" :
          "file, labels");
  g_list_free (members);

  if (!is_text (file)) {
    BAD (x, "m", "bad-setting", "file: expected the path of a Core ML "
        "model");
  } else {
    m->file = full_path (p, json_node_get_string (file));
    if (!g_file_test (m->file, G_FILE_TEST_EXISTS))
      BAD (x, "m", "model-missing", "the model %s is not there", m->file);
    else if (!g_str_has_suffix (m->file, ".mlpackage") &&
        !g_str_has_suffix (m->file, ".mlmodel") &&
        !g_str_has_suffix (m->file, ".mlmodelc"))
      BAD (x, "m", "model-kind", "%s is not a Core ML model (.mlpackage, "
          ".mlmodel or .mlmodelc)", m->file);
  }
  if (labels) {
    m->labels_file = is_text (labels) ?
        full_path (p, json_node_get_string (labels)) : NULL;
    m->names = read_lines (m->labels_file);
    if (!m->names)
      BAD (x, "m", "bad-setting", "labels: expected a text file with one "
          "name on each line");
  }
  if (detect && (!k || (!g_str_equal (k, "yolo") &&
              !g_str_equal (k, "detr")))) {
    BAD (x, "m", "model-kind", "kind: expected yolo (YOLOv8, YOLO11) or "
        "detr (RT-DETR, D-FINE, DEIM)");
    return;
  }
  use_config (p, x, "m", !detect ? "yolov8n_cls.ini" :
      g_str_equal (k, "yolo") ? "yolov8n.ini" : "deim_n.ini");
}

static gboolean
is_text_model (const Node *x)
{
  JsonNode *m = get (x, "m");
  return is_text (m) && g_str_equal (json_node_get_string (m), "text");
}

static void
check_look (Plan *p, Node *x)
{
  JsonNode *look = get (x, "look");
  JsonArray *a = JSON_NODE_HOLDS_ARRAY (look) ? json_node_get_array (look) :
      NULL;
  gchar **names = x->model.names;

  if (is_text (look) && g_str_equal (json_node_get_string (look), "all"))
    return;
  if (!a || json_array_get_length (a) == 0) {
    BAD (x, "look", "bad-setting", "expected \"all\" or a list of names");
    return;
  }
  for (guint i = 0; i < json_array_get_length (a); i++) {
    JsonNode *e = json_array_get_element (a, i);

    if (!is_text (e)) {
      BAD (x, "look", "bad-setting", "expected \"all\" or a list of names");
      return;
    }
    if (names && !g_strv_contains ((const gchar * const *) names,
            json_node_get_string (e)))
      BAD (x, "look", "bad-setting", "the model does not know '%s', but %s%s",
          json_node_get_string (e), names[0], g_strv_length (names) > 1 ?
          " and others" : "");
  }
}

static void
check_model (Plan *p, Node *x)
{
  JsonNode *m = x->type == T_READTEXT ? NULL : get (x, "m");
  const gchar *name = m && is_text (m) ? json_node_get_string (m) : NULL;

  if (x->type == T_READTEXT) {
    use_config (p, x, "lang", "ppocrv5_rec_en.ini");
  } else if (JSON_NODE_HOLDS_OBJECT (m)) {
    use_own_model (p, x, json_node_get_object (m));
  } else if (x->type == T_CLASSIFY && g_strcmp0 (name, "yolo") == 0) {
    use_config (p, x, "m", "yolov8n_cls.ini");
  } else if (x->type == T_DETECT && g_strcmp0 (name, "deim") == 0) {
    use_config (p, x, "m", "deim_n.ini");
  } else if (x->type == T_DETECT && g_strcmp0 (name, "yolo") == 0) {
    use_config (p, x, "m", "yolov8n.ini");
  } else if (x->type == T_DETECT && g_strcmp0 (name, "plate") == 0) {
    use_config (p, x, "m", "plate.ini");
  } else if (x->type == T_DETECT && g_strcmp0 (name, "text") == 0) {
    x->model.labels_file = g_build_filename (p->config_dir,
        "text_labels.txt", NULL);
    use_config (p, x, "m", "ppocrv5_det.ini");
  } else if (x->type == T_DETECT && (g_strcmp0 (name, "face") == 0 ||
          g_strcmp0 (name, "code") == 0)) {
    BAD (x, "m", "not-yet", "'%s' does not work yet",
        g_str_equal (name, "face") ? "Faces" : "Barcodes");
  } else {
    BAD (x, "m", "bad-setting", x->type == T_DETECT ?
        "expected \"deim\", \"yolo\", \"plate\", \"text\" or {\"file\": ..., "
        "\"kind\": ...}" : "expected \"yolo\" or {\"file\": ...}");
  }
  if (x->type == T_DETECT)
    check_look (p, x);
}

/* A place in the settings: two corners. */
static void
check_crop (Plan *p, Node *x)
{
  MLFlowPlaces *places;
  GError *err = NULL;

  if (!is_pick (x, "of", "area"))
    return;
  places = ml_flow_places_new (get (x, "at"), 2, 2, &err);
  if (!places)
    BAD (x, "at", "bad-setting", "%s", err->message);
  g_clear_error (&err);
  ml_flow_places_unref (places);
}

/* ---- wires ---------------------------------------------------------------- */

static gint
find (Plan *p, const gchar *id)
{
  for (guint i = 0; i < p->n; i++)
    if (g_str_equal (p->nodes[i].n->id, id))
      return (gint) i;
  return -1;
}

static void
read_wires (Plan *p)
{
  for (guint i = 0; i < p->flow->wires->len; i++) {
    FlowWire *w = g_ptr_array_index (p->flow->wires, i);
    gint from = find (p, w->from), to = find (p, w->to);
    Node *a = from >= 0 ? &p->nodes[from] : NULL;
    Node *b = to >= 0 ? &p->nodes[to] : NULL;
    const gchar *const *ports;
    Input in = { (guint) from, 0 };
    gboolean twice = FALSE;

    if (!a || !b) {
      BAD ((Node *) NULL, NULL, "bad-wire", "wire %s to %s: there is no "
          "node \"%s\"", w->from, w->to, a ? w->to : w->from);
      continue;
    }
    if (!a->info || !b->info)
      continue;                 /* said already */
    if (b->type == T_SOURCE) {
      BAD (b, NULL, "bad-wire", "nothing goes into Source (from %s)",
          w->from);
      continue;
    }
    if (a->type == T_SHOW) {
      BAD (a, NULL, "bad-wire", "nothing comes out of Show (to %s)", w->to);
      continue;
    }
    ports = a->info->ports;
    if (ports) {
      while (ports[in.out] && g_strcmp0 (ports[in.out], w->port) != 0)
        in.out++;
      if (!ports[in.out]) {
        gchar *known = g_strjoinv (" or ", (gchar **) ports);
        BAD (a, NULL, "bad-wire", "the wire to %s starts at %s of %s, not at "
            "\"%s\"", w->to, known, a->info->title, w->port ? w->port : "");
        g_free (known);
        continue;
      }
    } else if (w->port) {
      BAD (a, NULL, "bad-wire", "%s has one output: write \"%s\", not "
          "\"%s:%s\"", a->info->title, w->from, w->from, w->port);
      continue;
    }
    for (guint k = 0; k < b->in->len; k++) {
      Input *q = &g_array_index (b->in, Input, k);
      twice |= q->from == in.from && q->out == in.out;
    }
    if (!twice)
      g_array_append_val (b->in, in);
    a->leads_on = TRUE;
  }
}

/* The chain: every node after those wired to it, else as in the file. Show
 * comes last: mltiler changes boxes and repeats pictures. */
static gboolean
sort_nodes (Plan *p)
{
  gboolean *done = g_new0 (gboolean, p->n);
  guint n = 0, n_others = 0;

  for (guint i = 0; i < p->n; i++)
    n_others += p->nodes[i].type != T_SHOW;
  while (n < p->n) {
    gint next = -1;
    for (guint i = 0; i < p->n && next < 0; i++) {
      gboolean ready = !done[i] && (p->nodes[i].type != T_SHOW ||
          n >= n_others);
      for (guint k = 0; ready && k < p->nodes[i].in->len; k++)
        ready = done[g_array_index (p->nodes[i].in, Input, k).from];
      if (ready)
        next = (gint) i;
    }
    if (next < 0)
      break;
    done[next] = TRUE;
    p->order[n++] = (guint) next;
  }
  if (n < p->n) {
    GString *who = g_string_new (NULL);
    for (guint i = 0; i < p->n; i++)
      if (!done[i] && p->nodes[i].type != T_SHOW)
        g_string_append_printf (who, "%s%s", who->len ? ", " : "",
            p->nodes[i].n->id);
    BAD ((Node *) NULL, NULL, "loop", "the wires go round in a circle: %s",
        who->str);
    g_string_free (who, TRUE);
  }
  g_free (done);
  return n == p->n;
}

#define BEFORE(a, b) p->before[(a) * p->n + (b)]

static void
number_ports (Plan *p)
{
  guint port = 0, needed = 0;

  for (guint k = 0; k < p->n; k++) {
    Node *x = &p->nodes[p->order[k]];
    guint n_ports = x->type == T_CROP || x->type == T_SHOW ? 0 :
        ml_flow_node_info_get_n_ports (x->info);

    needed += n_ports;
    x->port = n_ports && port + n_ports <= MAX_PORTS ? (gint) port : -1;
    port += n_ports;
  }
  if (needed > MAX_PORTS)
    BAD ((Node *) NULL, NULL, "too-big", "%u outputs in this flow: at most "
        "%d", needed, MAX_PORTS);
}

/* What is before each node, and which marks it gets. */
static void
follow_wires (Plan *p)
{
  for (guint k = 0; k < p->n; k++) {
    guint i = p->order[k];
    Node *x = &p->nodes[i];

    for (guint w = 0; w < x->in->len; w++) {
      Input *in = &g_array_index (x->in, Input, w);
      Node *a = &p->nodes[in->from];

      BEFORE (i, in->from) = TRUE;
      for (guint j = 0; j < p->n; j++)
        BEFORE (i, j) |= BEFORE (in->from, j);
      x->plan.in |= a->type == T_CROP ? a->plan.in : a->port < 0 ? 0 :
          ML_PORT_MASK (a->port + in->out);
    }
    for (guint j = 0; j < p->n; j++) {
      Node *a = &p->nodes[j];
      if (!BEFORE (i, j))
        continue;
      for (guint o = 0; a->port >= 0 &&
          o < ml_flow_node_info_get_n_ports (a->info); o++)
        x->plan.upstream |= ML_PORT_MASK (a->port + o);
      x->plan.has_id |= a->type == T_TRACK;
    }
    x->plan.has_id |= x->type == T_TRACK;
    x->plan.id = x->n->id;
    x->plan.info = x->info;
    x->plan.port = x->port;
    if (x->type == T_CROP)
      x->plan.out = x->plan.in;
    for (guint o = 0; x->port >= 0 &&
        o < ml_flow_node_info_get_n_ports (x->info); o++)
      x->plan.out |= ML_PORT_MASK (x->port + o);
  }
}

static gboolean
is_model (const Node *x)
{
  return x->type == T_DETECT || x->type == T_CLASSIFY ||
      x->type == T_READTEXT;
}

static gboolean
has_before (Plan *p, guint i, Type type)
{
  for (guint j = 0; j < p->n; j++)
    if (BEFORE (i, j) && p->nodes[j].type == type)
      return TRUE;
  return FALSE;
}

/* The Crop that the pictures come through, looking back to the last model. */
static gint
find_crop (Plan *p, const Node *x)
{
  gint crop = NO_CROP;

  for (guint k = 0; k < x->in->len; k++) {
    guint from = g_array_index (x->in, Input, k).from;
    const Node *a = &p->nodes[from];
    gint c = a->type == T_CROP ? (gint) from : a->type == T_SOURCE ||
        is_model (a) ? NO_CROP : find_crop (p, a);

    if (k > 0 && c != crop)
      return TWO_CROPS;
    crop = c;
  }
  return crop;
}

static gboolean
is_detect (const Node *x)
{
  return x->type == T_DETECT;
}

/* Those nodes of a kind with the fewest wires to x. */
static GArray *
nearest (Plan *p, guint i, gboolean (*is_kind) (const Node *))
{
  GArray *found = g_array_new (FALSE, FALSE, sizeof (guint));
  GArray *now = g_array_new (FALSE, FALSE, sizeof (guint));
  gboolean *seen = g_new0 (gboolean, p->n);

  g_array_append_val (now, i);
  while (now->len && !found->len) {
    GArray *next = g_array_new (FALSE, FALSE, sizeof (guint));
    for (guint k = 0; k < now->len; k++) {
      Node *x = &p->nodes[g_array_index (now, guint, k)];
      for (guint w = 0; w < x->in->len; w++) {
        guint from = g_array_index (x->in, Input, w).from;
        if (seen[from])
          continue;
        seen[from] = TRUE;
        g_array_append_val (next, from);
        if (is_kind (&p->nodes[from]))
          g_array_append_val (found, from);
      }
    }
    g_array_unref (now);
    now = next;
  }
  g_array_unref (now);
  g_free (seen);
  return found;
}

/* Classify and Read text: whose things to look at. */
static void
choose_things (Plan *p, guint i)
{
  Node *x = &p->nodes[i];
  const gchar *on = get_text (x, "on");
  GArray *near;
  guint all = 0;

  x->gie = -1;
  if (*on) {
    gint d = find (p, on);
    if (d < 0 || p->nodes[d].type != T_DETECT || !BEFORE (i, d))
      BAD (x, "on", "bad-setting", "'%s' is not a Detect before this node",
          on);
    else
      x->gie = p->nodes[d].port;
    return;
  }
  near = nearest (p, i, is_detect);
  for (guint j = 0; j < p->n; j++)
    all += BEFORE (i, j) && p->nodes[j].type == T_DETECT;
  if (near->len == 1)
    x->gie = p->nodes[g_array_index (near, guint, 0)].port;
  else if (near->len < all)
    BAD (x, "on", "bad-setting", "choose a Detect: %s and %s are equally "
        "near", p->nodes[g_array_index (near, guint, 0)].n->id,
        p->nodes[g_array_index (near, guint, 1)].n->id);
  g_array_unref (near);
}

static void
place_model (Plan *p, guint i)
{
  Node *x = &p->nodes[i], *crop;
  gboolean area, things = has_before (p, i, T_DETECT);

  x->crop = find_crop (p, x);
  if (x->crop == TWO_CROPS) {
    BAD (x, NULL, "two-crops", "images come through different Crop nodes, or "
        "with and without one: use a %s for each", x->info->title);
    x->crop = NO_CROP;
  }
  crop = x->crop >= 0 ? &p->nodes[x->crop] : NULL;
  area = crop && is_pick (crop, "of", "area");
  if (x->type == T_DETECT) {
    x->primary = !crop || area;
    x->gie = -1;
  } else {
    x->primary = x->type == T_CLASSIFY && (area || !things) &&
        !*get_text (x, "on");
    if (!x->primary && things)
      choose_things (p, i);
  }
  if (crop && (!area || x->primary))
    crop->crop_used = TRUE;
  else
    x->crop = NO_CROP;
}

/* ---- what nodes need ------------------------------------------------------ */

static void
check_needs (Plan *p, guint i)
{
  Node *x = &p->nodes[i];
  gboolean things = has_before (p, i, T_DETECT);
  MLFlowNodeFlags flags = x->type == T_LIGHT ? ml_flow_node_needs (x->node) :
      x->info->flags;

  if (!things && (flags & ML_FLOW_NODE_NEEDS_THINGS ||
          (x->type == T_CROP && is_pick (x, "of", "each"))))
    BAD (x, NULL, "needs-things", "%s works on things: put a Detect before "
        "it", x->info->title);
  if ((flags & ML_FLOW_NODE_NEEDS_ID) && !has_before (p, i,
          T_TRACK))
    BAD (x, NULL, "needs-id", "%s must know each thing again: put a Track "
        "before it", x->info->title);
  if ((flags & ML_FLOW_NODE_NEEDS_TEXT) && !has_before (p, i,
          T_READTEXT))
    BAD (x, NULL, "needs-text", "%s works on text: put a Read text before "
        "it", x->info->title);
}

/* A thing has one id, so only one Track can see it. */
static void
check_tracks (Plan *p)
{
  for (guint a = 0; a < p->n; a++) {
    guint i = p->order[a];
    if (p->nodes[i].type != T_TRACK)
      continue;
    for (guint b = 0; b < a; b++) {
      guint j = p->order[b];
      gint shared = -1;

      if (p->nodes[j].type != T_TRACK)
        continue;
      for (guint d = 0; d < p->n && shared < 0; d++)
        if (p->nodes[d].type == T_DETECT && p->nodes[d].primary &&
            BEFORE (i, d) && BEFORE (j, d))
          shared = (gint) d;
      if (shared >= 0)
        BAD (&p->nodes[i], NULL, "track-twice", "the things of %s already "
            "get their ids from %s", p->nodes[shared].n->id,
            p->nodes[j].n->id);
    }
  }
}

/* ---- names of values ------------------------------------------------------ */

static const gchar *const row_names[] = { "name", "score", "x", "y",
  "width", "height", "id", NULL
};
/* Save writes these about each row, too. */
static const gchar *const line_names[] = { "time", "video_time", "source",
  "image", "box", "parent", "picture", NULL
};

static void
value_info_clear (gpointer v)
{
  g_free (((MLFlowValueInfo *) v)->name);
}

static GArray *
values_of (Node *x)
{
  GArray *v = g_array_new (FALSE, FALSE, sizeof (MLFlowValueInfo));

  g_array_set_clear_func (v, value_info_clear);
  if (x->type == T_CLASSIFY || x->type == T_READTEXT)
    ml_flow_values_add (v, get_text (x, "name"), ML_VALUE_TEXT, x->primary);
  else if (x->type == T_LIGHT)
    ml_flow_node_gives (x->node, v);
  return v;
}

static gboolean
has_value (GArray *values, const gchar *name, gboolean on_image_only)
{
  gsize len = strlen (name);

  for (guint i = 0; i < values->len; i++) {
    MLFlowValueInfo *v = &g_array_index (values, MLFlowValueInfo, i);
    gsize n = strlen (v->name);
    if (on_image_only && !v->on_image)
      continue;
    if (g_str_equal (v->name, name) || (v->groups && len > n + 1 &&
            g_str_has_prefix (name, v->name) && name[n] == ' ') || (v->type == ML_VALUE_TEXT &&
            len == n + strlen (" score") && g_str_has_prefix (name, v->name)
            && g_str_equal (name + n, " score")))
      return TRUE;
  }
  return FALSE;
}

/* "car" in an If: how many of them. */
static gboolean
is_name_of_thing (Plan *p, guint i, const gchar *name)
{
  for (guint j = 0; j < p->n; j++) {
    Node *d = &p->nodes[j];
    if (BEFORE (i, j) && d->type == T_DETECT && (!d->model.names ||
            g_strv_contains ((const gchar * const *) d->model.names, name)))
      return TRUE;
  }
  return FALSE;
}

static gboolean
has_setting (const Node *x, const gchar *key)
{
  for (const MLFlowSetting *s = x->info->settings; s && s->key; s++)
    if (g_str_equal (s->key, key))
      return TRUE;
  return FALSE;
}

/* The setting that says which values a node reads. */
static const gchar *
reads_key (const Node *x)
{
  static const gchar *const keys[] = { "if", "by", "what" };

  for (guint i = 0; i < G_N_ELEMENTS (keys); i++)
    if (has_setting (x, keys[i]))
      return keys[i];
  return NULL;
}

/* A name that a node may give to a value; says so if not. */
static gboolean
check_name (Plan *p, guint i, GPtrArray *gives, const gchar *name)
{
  Node *x = &p->nodes[i];
  const gchar *key = has_setting (x, "name") ? "name" :
      has_setting (x, "gives") ? "gives" : NULL;

  if (!*name || *name == '.') {
    BAD (x, key, "bad-setting", *name ? "a name does not begin with a dot" :
        "expected a name");
    return FALSE;
  }
  if (g_strv_contains (row_names, name) || g_str_equal (name, "things") ||
      g_strv_contains (line_names, name)) {
    BAD (x, key, "name-twice", "'%s' is there already: every thing or image "
        "has it", name);
    return FALSE;
  }
  for (guint j = 0; j < p->n; j++)
    if (BEFORE (i, j) && has_value (g_ptr_array_index (gives, j), name,
            FALSE)) {
      BAD (x, key, "name-twice", "%s already makes a value '%s'",
          p->nodes[j].n->id, name);
      return FALSE;
    }
  return TRUE;
}

static void
check_values (Plan *p)
{
  GPtrArray *gives = g_ptr_array_new_with_free_func ((GDestroyNotify)
      g_array_unref);

  for (guint i = 0; i < p->n; i++)
    g_ptr_array_add (gives, values_of (&p->nodes[i]));
  for (guint k = 0; k < p->n; k++) {
    guint i = p->order[k];
    Node *x = &p->nodes[i];
    GArray *mine = g_ptr_array_index (gives, i);
    GPtrArray *reads = g_ptr_array_new_with_free_func (g_free);
    gboolean image = (x->info->flags & ML_FLOW_NODE_ABOUT_IMAGE) != 0;

    /* the names of one node are made of one setting: say it once */
    for (guint m = 0; m < mine->len; m++)
      if (!check_name (p, i, gives, g_array_index (mine, MLFlowValueInfo,
                  m).name))
        break;

    if (x->type == T_LIGHT)
      ml_flow_node_reads (x->node, reads);
    for (guint r = 0; r < reads->len; r++) {
      const gchar *name = g_ptr_array_index (reads, r);
      gboolean ok = image ? g_str_equal (name, "things") ||
          is_name_of_thing (p, i, name) : g_str_equal (name, "id") ?
          has_before (p, i, T_TRACK) : g_strv_contains (row_names, name) &&
          has_before (p, i, T_DETECT);

      for (guint j = 0; j < p->n && !ok; j++)
        ok = BEFORE (i, j) && has_value (g_ptr_array_index (gives, j), name,
            image);
      if (!ok)
        BAD (x, reads_key (x), "unknown-value", "no node before this one makes %s "
            "'%s'%s", image ? "a number of the image called" : "a value",
            name, g_str_equal (name, "id") ? ": put a Track before it" : "");
    }
    g_ptr_array_unref (reads);
  }
  g_ptr_array_unref (gives);
}

/* ---- what the flow fills in ------------------------------------------------ */

static gboolean
makes_text (const Node *x)
{
  return x->type == T_CLASSIFY || x->type == T_READTEXT;
}

/* Best of what: what the nearest model says. */
static void
choose_what (Plan *p, guint i)
{
  Node *x = &p->nodes[i];
  GArray *near;

  if (*get_text (x, "what") || !x->in->len)
    return;
  near = nearest (p, i, makes_text);
  if (near->len == 1)
    json_object_set_string_member (x->set, "what", get_text (&p->nodes
            [g_array_index (near, guint, 0)], "name"));
  else
    BAD (x, "what", "bad-setting", near->len ? "choose a value: %s and %s "
        "are equally near" : "choose a value: there is no Read text or "
        "Classify before it", near->len ? p->nodes[g_array_index (near,
                guint, 0)].n->id : "", near->len ? p->nodes[g_array_index
            (near, guint, 1)].n->id : "");
  g_array_unref (near);
}

/* How long the Track before it keeps a lost id. */
static void
fill_age (Plan *p, guint i)
{
  for (guint j = 0; j < p->n; j++)
    if (BEFORE (i, j) && p->nodes[j].type == T_TRACK)
      json_object_set_int_member (p->nodes[i].set, "age", MAX ((gint64)
              get_number (&p->nodes[j], "age"),
              json_object_get_int_member_with_default (p->nodes[i].set,
                  "age", 0)));
}

/* A file that belongs to one node. */
static void
fill_file (Plan *p, guint i)
{
  Node *x = &p->nodes[i];
  gchar *path = full_path (p, get_text (x, "file"));

  json_object_set_string_member (x->set, "file", path);
  for (guint j = 0; j < i; j++) {
    const Node *o = &p->nodes[j];
    if (o->set && has_setting (o, "file") && g_str_equal (path,
            json_object_get_string_member_with_default (o->set, "file", "")))
      BAD (x, "file", "bad-setting", "%s writes to this file, too",
          o->n->id);
  }
  g_free (path);
}

static void
add_name (JsonArray *to, const gchar *name)
{
  for (guint i = 0; i < json_array_get_length (to); i++)
    if (g_str_equal (json_array_get_string_element (to, i), name))
      return;
  json_array_add_string_element (to, name);
}

/* The values that can be on a row that comes in. */
static void
fill_columns (Plan *p, guint i)
{
  JsonArray *columns = json_array_new (), *groups = json_array_new ();

  for (guint k = 0; k < p->n; k++) {
    guint j = p->order[k];
    GArray *v;

    if (!BEFORE (i, j))
      continue;
    v = values_of (&p->nodes[j]);
    for (guint m = 0; m < v->len; m++) {
      const MLFlowValueInfo *a = &g_array_index (v, MLFlowValueInfo, m);
      gchar *score = g_strconcat (a->name, " score", NULL);

      add_name (columns, a->name);
      if (makes_text (&p->nodes[j]))
        add_name (columns, score);
      if (a->groups)
        add_name (groups, a->name);
      g_free (score);
    }
    g_array_unref (v);
  }
  json_object_set_array_member (p->nodes[i].set, "columns", columns);
  json_object_set_array_member (p->nodes[i].set, "groups", groups);
}

/* Settings that people do not write; `test`: nothing is saved or sent. */
static void
fill_in (Plan *p, gboolean test)
{
  for (guint k = 0; k < p->n; k++) {
    guint i = p->order[k];
    Node *x = &p->nodes[i];
    GError *err = NULL;

    if (x->type != T_LIGHT)
      continue;
    if (has_setting (x, "what"))
      choose_what (p, i);
    if (has_setting (x, "age"))
      fill_age (p, i);
    if (has_setting (x, "file"))
      fill_file (p, i);
    if (has_setting (x, "columns"))
      fill_columns (p, i);
    if (has_setting (x, "folder") && p->flow->dir)
      json_object_set_string_member (x->set, "folder", p->flow->dir);
    if (has_setting (x, "dry") && test)
      json_object_set_boolean_member (x->set, "dry", TRUE);
    if (!ml_flow_node_configure (x->node, x->set, &err)) {
      const gchar *key = setting_of (x->info, err->message);
      BAD (x, key, "bad-setting", "%s", without_key (key, err->message));
      g_clear_error (&err);
    }
  }
}

static void
check_effects (Plan *p)
{
  for (guint k = 0; k < p->n; k++) {
    Node *x = &p->nodes[p->order[k]];

    if (x->type == T_CROP && !x->crop_used)
      WARN (x, "no-effect", "no model looks at this: put %s after it",
          is_pick (x, "of", "area") ? "a Detect or Classify" :
          "a Detect, Classify or Read text");
    else if (!x->leads_on && !(x->info->flags & ML_FLOW_NODE_IS_OUTPUT))
      WARN (x, "no-effect", "nobody sees what comes out of %s",
          x->info->title);
  }
}

/* ---- elements ------------------------------------------------------------- */

static void
flow_element_free (gpointer p)
{
  FlowElement *e = p;
  g_free (e->factory);
  g_free (e->name);
  g_ptr_array_unref (e->props);
  g_free (e);
}

static FlowElement *
element (GPtrArray *to, const gchar *factory, const Node *x,
    const gchar *more, gint node)
{
  FlowElement *e = g_new0 (FlowElement, 1);

  e->factory = g_strdup (factory);
  e->name = g_strconcat (x->n->id, more, NULL);
  e->props = g_ptr_array_new_with_free_func (g_free);
  e->node = node;
  g_ptr_array_add (to, e);
  return e;
}

static void G_GNUC_PRINTF (3, 4)
set (FlowElement *e, const gchar *prop, const gchar *format, ...)
{
  va_list args;

  g_ptr_array_add (e->props, g_strdup (prop));
  va_start (args, format);
  g_ptr_array_add (e->props, g_strdup_vprintf (format, args));
  va_end (args);
}

static void
set_marks (FlowElement *e, const Node *x)
{
  if (x->plan.in)
    set (e, "in-marks", "%" G_GUINT64_FORMAT, x->plan.in);
  if (x->port >= 0)
    set (e, "out-port", "%d", x->port);
}

static void
set_number (FlowElement *e, const gchar *prop, gdouble v)
{
  gchar buf[G_ASCII_DTOSTR_BUF_SIZE];
  set (e, prop, "%s", g_ascii_formatd (buf, sizeof (buf), "%.10g", v));
}

static JsonObject *
group (JsonObject *root, const gchar *name)
{
  JsonObject *g = json_object_new ();
  json_object_set_object_member (root, name, g);
  return g;
}

/* Is a Track wired right to this Detect? */
static gboolean
feeds_track (const Plan *p, const Node *x)
{
  if (x->type != T_DETECT || !x->primary || x->port < 0)
    return FALSE;
  for (guint i = 0; i < p->n; i++)
    if (p->nodes[i].type == T_TRACK && (p->nodes[i].plan.in &
            ML_PORT_MASK (x->port)) && is_pick (&p->nodes[i], "how",
            "ByteTrack"))
      return TRUE;
  return FALSE;
}

/* All things that come to this Track have one box, whatever they are: a van
 * that is a car on one image and a truck on the next is one thing. */
static gboolean
is_one_box (Plan *p, guint track)
{
  for (guint i = 0; i < p->n; i++)
    if (BEFORE (track, i) && p->nodes[i].type == T_DETECT &&
        !is_pick (&p->nodes[i], "twin", "one"))
      return FALSE;
  return TRUE;
}

static void
add_model (GPtrArray *chain, Plan *p, const Node *x, gint index)
{
  FlowElement *e = element (chain, "mlinfer", x, NULL, index);
  JsonObject *root = json_object_new ();
  JsonObject *model = group (root, "model"), *infer = group (root,
      "inference"), *task = group (root, x->type == T_DETECT ? "detector" :
      x->type == T_CLASSIFY ? "classifier" : "ctc");
  const Model *m = &x->model;
  const Node *crop = x->crop >= 0 ? &p->nodes[x->crop] : NULL;
  gchar *text;

  e->queue = TRUE;
  json_object_set_string_member (model, "compute-units",
      get_text (x, "chip"));
  if (m->own)
    json_object_set_string_member (model, "model-location", m->file);
  if (m->labels_file)
    json_object_set_string_member (model, "labels-file", m->labels_file);
  else if (m->own)
    json_object_set_null_member (model, "labels-file");

  json_object_set_int_member (infer, "unique-id", x->port);
  json_object_set_string_member (infer, "process-mode", x->primary ?
      "primary" : "secondary");
  if (!x->primary) {
    json_object_set_int_member (infer, "operate-on-gie-id", x->gie);
    json_object_set_null_member (infer, "operate-on-class-ids");
  }
  if (feeds_track (p, x) && get_number (x, "s") > WEAK_SCORE) {
    /* Less sure boxes are not a result of this node, but keep the id of a
     * thing that is half hidden. */
    json_object_set_double_member (task, "threshold", WEAK_SCORE);
    set_number (e, "mark-threshold", get_number (x, "s"));
  } else {
    json_object_set_double_member (task, "threshold", get_number (x, "s"));
  }

  if (x->type == T_DETECT) {
    JsonNode *n = get (x, "n"), *look = get (x, "look");

    json_object_set_int_member (task, "max-detections",
        (gint64) get_number (x, "most"));
    if (is_pick (x, "twin", "one") && !is_text_model (x)) {
      json_object_set_double_member (task, "nms-iou", get_number (x, "nms"));
      json_object_set_boolean_member (task, "class-agnostic-nms", TRUE);
    }
    if (m->own)
      json_object_set_null_member (task, "num-classes");
    if (JSON_NODE_HOLDS_ARRAY (look))
      json_object_set_member (task, "filter-class-names",
          json_node_copy (look));
    set (e, "interval", "%d", (JSON_NODE_HOLDS_NULL (n) ? x->primary ? 1 : 5 :
            (gint) json_node_get_double (n)) - 1);
  } else {
    json_object_set_int_member (infer, "input-object-min-width",
        (gint64) get_number (x, "small"));
    json_object_set_int_member (infer, "input-object-min-height",
        (gint64) get_number (x, "small"));
    json_object_set_int_member (infer, "secondary-reinfer-interval",
        (gint64) get_number (x, "re"));
    if (x->type == T_READTEXT)
      json_object_set_string_member (infer, "text-rows",
          get_text (x, "rows"));
    set (e, "value-name", "%s", get_text (x, "name"));
  }

  set (e, "config-file", "%s", m->ini);
  text = ml_flow_json_object_text (root);
  set (e, "overrides", "%s", text);
  g_free (text);
  json_object_unref (root);
  if (crop && is_pick (crop, "of", "area")) {
    text = ml_flow_json_text (get (crop, "at"));
    set (e, "roi", "%s", text);
    g_free (text);
  } else if (crop) {
    set_number (e, "crop-pad", get_number (crop, "pad"));
  }
  set_marks (e, x);
}

static void
add_track (GPtrArray *chain, Plan *p, const Node *x, gint index)
{
  FlowElement *e = element (chain, "mltracker", x, NULL, index);
  gchar *how = g_ascii_strdown (get_text (x, "how"), -1);

  set (e, "algorithm", "%s", how);
  g_free (how);
  set_number (e, "max-age", get_number (x, "age"));
  set_number (e, "min-hits", get_number (x, "hits"));
  set_number (e, "match-iou", get_number (x, "iou"));
  set_number (e, "new-track-thresh", get_number (x, "born"));
  if (is_one_box (p, (guint) (x - p->nodes)))
    set (e, "class-agnostic", "true");
  set_marks (e, x);
}

static void
add_light (GPtrArray *chain, const Node *x, gint index)
{
  FlowElement *e = element (chain, "mlnode", x, NULL, index);
  gchar *text = ml_flow_json_object_text (x->set);

  set (e, "type", "%s", x->n->type);
  set (e, "settings", "%s", text);
  g_free (text);
  if (x->plan.upstream)
    set (e, "upstream", "%" G_GUINT64_FORMAT, x->plan.upstream);
  set_marks (e, x);
}

/* Lines and zones before Show, for mlosd. */
static gchar *
shapes_text (Plan *p, guint show)
{
  JsonArray *a = json_array_new ();
  JsonNode *n = json_node_new (JSON_NODE_ARRAY);
  gchar *text;

  for (guint k = 0; k < p->n; k++) {
    guint i = p->order[k];
    Node *x = &p->nodes[i];
    JsonObject *o;

    if (!BEFORE (show, i) || !x->info->shape)
      continue;
    o = json_object_new ();
    json_object_set_string_member (o, "type", x->info->shape);
    json_object_set_member (o, "name", json_node_copy (get (x, "name")));
    json_object_set_member (o, "at", json_node_copy (get (x, "at")));
    json_array_add_object_element (a, o);
  }
  json_node_take_array (n, a);
  text = ml_flow_json_text (n);
  json_node_unref (n);
  return text;
}

static void
picture_size (const Node *source, guint *w, guint *h)
{
  gboolean small = is_pick (source, "size", "720p");
  gboolean big = is_pick (source, "size", "4K");

  *w = small ? 1280 : big ? 3840 : 1920;
  *h = small ? 720 : big ? 2160 : 1080;
}

static void
add_show (GPtrArray *show, Plan *p, guint i, const Node *source, gint index)
{
  const Node *x = &p->nodes[i];
  FlowElement *e = element (show, "mltiler", x, "-GRID", index);
  guint64 seen = x->plan.upstream;
  guint w, h;
  gchar *shapes;

  picture_size (source, &w, &h);
  set (e, "width", "%u", MIN (w, 1920));
  set (e, "height", "%u", MIN (h, 1080));

  e = element (show, "mlosd", x, NULL, index);
  set (e, "display-bbox", "%s", json_node_get_boolean (get (x, "draw")) ?
      "true" : "false");
  set (e, "display-text", "%s", json_node_get_boolean (get (x, "draw")) ?
      "true" : "false");
  set (e, "display-values", "true");
  set (e, "display-fps", "%s", json_node_get_boolean (get (x, "fps")) ?
      "true" : "false");
  set_number (e, "border-width", get_number (x, "thick"));
  shapes = shapes_text (p, i);
  if (!g_str_equal (shapes, "[]"))
    set (e, "shapes", "%s", shapes);
  g_free (shapes);
  for (guint j = 0; j < p->n; j++)
    if (p->nodes[j].info->flags & ML_FLOW_NODE_FOR_SHOW)
      seen |= ML_PORT_MASK (p->nodes[j].port);
  if (seen)
    set (e, "upstream", "%" G_GUINT64_FORMAT, seen);
  set_marks (e, x);
}

static void
add_source_elements (FlowPlan *out, Plan *p, const Node *x, gint only)
{
  FlowElement *e;
  guint w, h;

  out->live = is_pick (x, "from", "rtsp");
  out->loop = !out->live && is_pick (x, "end", "loop");
  out->n_sources = p->uris->len;
  for (guint i = 0; i < p->uris->len; i++) {
    gchar *more;

    if (only >= 0 && i != (guint) only)
      continue;
    more = g_strdup_printf ("-IN%u", i);
    e = element (out->sources, "mlurisrcbin", x, more, 0);
    g_free (more);
    e->source = i;
    set (e, "uri", "%s", (gchar *) g_ptr_array_index (p->uris, i));
    if (!out->live)
      continue;
    if (!is_pick (x, "net", "auto"))
      set (e, "rtsp-protocols", "%s", get_text (x, "net"));
    set_number (e, "latency", get_number (x, "late"));
    set_number (e, "reconnect-interval", get_number (x, "again"));
  }

  picture_size (x, &w, &h);
  e = element (out->chain, "mlstreammux", x, "-MUX", 0);
  set (e, "batch-size", "%u", out->sources->len);
  set (e, "width", "%u", w);
  set (e, "height", "%u", h);
  set (e, "enable-padding", "true");
  /* What the models see must not depend on a Show at the end, which would
   * have it changed to BGRA. */
  e = element (out->chain, "capsfilter", x, "-FORMAT", 0);
  set (e, "caps", "video/x-raw(memory:MLPixelBuffer),format=NV12");
  e = element (out->chain, "mlnode", x, "-BEGIN", 0);
  set (e, "type", "begin");
  set (e, "out-port", "%d", x->port);
}

static FlowPlan *
build (Plan *p, gint only)
{
  FlowPlan *out = g_new0 (FlowPlan, 1);
  const Node *source = &p->nodes[p->order[0]];

  for (guint k = 0; source->type != T_SOURCE; k++)
    source = &p->nodes[p->order[k]];
  out->nodes = g_array_new (FALSE, FALSE, sizeof (FlowPlanNode));
  out->sources = g_ptr_array_new_with_free_func (flow_element_free);
  out->chain = g_ptr_array_new_with_free_func (flow_element_free);
  out->show = g_ptr_array_new_with_free_func (flow_element_free);
  for (guint k = 0; k < p->n; k++) {
    Node *x = &p->nodes[p->order[k]];
    FlowPlanNode n = x->plan;

    n.id = g_strdup (n.id);
    n.is_model = is_model (x);
    g_array_append_val (out->nodes, n);
    if (x->type == T_SOURCE) {
      out->chain_source = (gint) k;
      add_source_elements (out, p, x, only);
      for (guint i = 0; i < out->sources->len; i++)
        ((FlowElement *) g_ptr_array_index (out->sources, i))->node =
            (gint) k;
      for (guint i = 0; i < out->chain->len; i++)
        ((FlowElement *) g_ptr_array_index (out->chain, i))->node =
            (gint) k;
    } else if (is_model (x)) {
      add_model (out->chain, p, x, (gint) k);
    } else if (x->type == T_TRACK) {
      add_track (out->chain, p, x, (gint) k);
    } else if (x->type == T_LIGHT) {
      add_light (out->chain, x, (gint) k);
    } else if (x->type == T_SHOW) {
      add_show (out->show, p, p->order[k], source, (gint) k);
    }
  }
  return out;
}

void
ml_flow_plan_free (FlowPlan *plan)
{
  for (guint i = 0; i < plan->nodes->len; i++)
    g_free (g_array_index (plan->nodes, FlowPlanNode, i).id);
  g_array_unref (plan->nodes);
  g_ptr_array_unref (plan->sources);
  g_ptr_array_unref (plan->chain);
  g_ptr_array_unref (plan->show);
  g_free (plan);
}

/* ---- all of it ------------------------------------------------------------ */

static Type
type_of (const gchar *type)
{
  static const gchar *const names[] = { "source", "detect", "classify",
    "readtext", "track", "crop", "show"
  };

  for (guint i = 0; i < G_N_ELEMENTS (names); i++)
    if (g_str_equal (names[i], type))
      return T_SOURCE + i;
  return ml_flow_find_type (type) ? T_LIGHT : T_UNKNOWN;
}

static void
check_nodes (Plan *p)
{
  guint n_sources = 0, n_shows = 0;

  for (guint i = 0; i < p->n; i++) {
    Node *x = &p->nodes[i];

    x->n = g_ptr_array_index (p->flow->nodes, i);
    x->in = g_array_new (FALSE, FALSE, sizeof (Input));
    x->port = x->crop = -1;
    x->type = type_of (x->n->type);
    x->info = ml_flow_find_type (x->n->type);
    if (!x->info) {
      if (ml_flow_type_is_planned (x->n->type))
        BAD (x, NULL, "not-yet", "the node '%s' does not work yet",
            x->n->type);
      else
        BAD (x, NULL, "unknown-node", "there is no node '%s'", x->n->type);
      continue;
    }
    check_settings (p, x);
    if (x->type == T_SOURCE && n_sources++)
      BAD (x, NULL, "many-sources", "one Source in a flow: it can hold up to "
          "%d videos or cameras", MAX_SOURCES);
    else if (x->type == T_SOURCE)
      check_source (p, x);
    else if (x->type == T_SHOW && n_shows++)
      BAD (x, NULL, "many-shows", "one Show in a flow: wire everything into "
          "it");
    else if (is_model (x))
      check_model (p, x);
    else if (x->type == T_CROP)
      check_crop (p, x);
  }
  if (!n_sources)
    BAD ((Node *) NULL, NULL, "no-source", "a flow begins with a Source");
}

static void
check_flow (Plan *p, gboolean test)
{
  gboolean complete = TRUE;

  check_nodes (p);
  read_wires (p);
  for (guint i = 0; i < p->n; i++) {
    Node *x = &p->nodes[i];
    gboolean wired = FALSE;

    complete &= x->info != NULL;
    if (!x->info || x->type == T_SOURCE || x->in->len)
      continue;
    /* a wrong wire has been said */
    for (guint k = 0; k < p->flow->wires->len; k++)
      wired |= g_str_equal (((FlowWire *) g_ptr_array_index (p->flow->wires,
                  k))->to, x->n->id);
    if (!wired)
      BAD (x, NULL, "no-input", "no wire goes into this node");
  }
  /* What follows would only repeat this. */
  if (!complete || !sort_nodes (p))
    return;
  number_ports (p);
  follow_wires (p);
  for (guint k = 0; k < p->n; k++) {
    guint i = p->order[k];
    if (is_model (&p->nodes[i]))
      place_model (p, i);
    if (p->nodes[i].in->len)
      check_needs (p, i);
  }
  check_tracks (p);
  fill_in (p, test);
  check_values (p);
  check_effects (p);
}

FlowPlan *
ml_flow_plan (MLFlow *flow, gint only_source, GPtrArray *issues)
{
  Plan p = { .flow = flow, .issues = issues, .n = flow->nodes->len };
  FlowPlan *out = NULL;

  p.nodes = g_new0 (Node, p.n + 1);
  p.order = g_new0 (guint, p.n + 1);
  p.before = g_new0 (gboolean, p.n * p.n + 1);
  p.uris = g_ptr_array_new_with_free_func (g_free);
  p.config_dir = find_configs ();
  check_flow (&p, only_source >= 0);
  if (!p.failed && only_source >= (gint) p.uris->len) {
    p.failed = TRUE;
    g_ptr_array_add (issues, ml_flow_issue_new (NULL, NULL, "bad-setting",
            FALSE, "test: there is no source %d", only_source));
  }
  if (!p.failed)
    out = build (&p, only_source);

  for (guint i = 0; i < p.n; i++) {
    Node *x = &p.nodes[i];
    g_clear_pointer (&x->full, json_object_unref);
    g_clear_pointer (&x->set, json_object_unref);
    g_clear_object (&x->node);
    g_array_unref (x->in);
    g_free (x->model.ini);
    g_free (x->model.file);
    g_free (x->model.labels_file);
    g_strfreev (x->model.names);
  }
  g_free (p.nodes);
  g_free (p.order);
  g_free (p.before);
  g_ptr_array_unref (p.uris);
  g_free (p.config_dir);
  return out;
}

/* ---- as a pipeline description -------------------------------------------- */

static gboolean
is_plain (const gchar *v)
{
  return *v && strspn (v, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVW"
      "XYZ0123456789_-+./:") == strlen (v);
}

static void
append_quoted (GString *s, const gchar *v)
{
  g_string_append_c (s, '"');
  for (; *v; v++) {
    if (*v == '"' || *v == '\\')
      g_string_append_c (s, '\\');
    g_string_append_c (s, *v);
  }
  g_string_append_c (s, '"');
}

static void
append_element (GString *s, const FlowElement *e)
{
  if (s->len)
    g_string_append (s, e->queue ? " ! queue max-size-buffers=4 ! " : " ! ");
  g_string_append_printf (s, "%s name=%s", e->factory, e->name);
  for (guint i = 0; i < e->props->len; i += 2) {
    const gchar *v = g_ptr_array_index (e->props, i + 1);

    g_string_append_printf (s, " %s=", (gchar *) g_ptr_array_index (e->props,
            i));
    if (is_plain (v))
      g_string_append (s, v);
    else
      append_quoted (s, v);
  }
}

gchar *
ml_flow_plan_text (const FlowPlan *plan, MLFlowShow show, const gchar *path,
    gboolean fast)
{
  GString *s = g_string_new (NULL);
  /* Videos at their own speed. Cameras set the speed themselves, and
   * pictures that waited for a slow model are late, but the newest there
   * are. */
  const gchar *sync = fast || plan->live ? "false" : "true";
  const FlowElement *mux = g_ptr_array_index (plan->chain, 0);

  for (guint i = 0; i < plan->chain->len; i++)
    append_element (s, g_ptr_array_index (plan->chain, i));
  g_string_append (s, " ! queue max-size-buffers=4");
  if (show == ML_FLOW_SHOW_NOTHING || plan->show->len == 0) {
    g_string_append_printf (s, " ! fakesink name=END sync=false async=%s",
        plan->live ? "false" : "true");
  } else {
    for (guint i = 0; i < plan->show->len; i++)
      append_element (s, g_ptr_array_index (plan->show, i));
    switch (show) {
      case ML_FLOW_SHOW_PICTURES:
        g_string_append_printf (s, " ! fakesink name=END sync=%s "
            "signal-handoffs=true", sync);
        break;
      case ML_FLOW_SHOW_FILE:
        g_string_append_printf (s, " ! mldownload ! videoconvert ! "
            "video/x-raw,format=NV12 ! vtenc_h264 realtime=true "
            "allow-frame-reordering=false bitrate=8000 ! h264parse ! %s ! "
            "filesink name=END location=", path &&
            g_str_has_suffix (path, ".mov") ? "qtmux" : "mp4mux");
        append_quoted (s, path ? path : "");
        break;
      default:
        g_string_append_printf (s, " ! mldownload ! videoconvert ! "
            "osxvideosink name=END sync=%s max-lateness=-1", sync);
        break;
    }
  }
  /* Cameras: the oldest pictures go when the models cannot keep up. */
  for (guint i = 0; i < plan->sources->len; i++) {
    const FlowElement *e = g_ptr_array_index (plan->sources, i);
    GString *q = g_string_new (NULL);

    append_element (q, e);
    g_string_append_printf (s, "  %s ! queue%s ! %s.sink_%u", q->str,
        plan->live ? " leaky=downstream max-size-buffers=2 max-size-time=0 "
        "max-size-bytes=0" : "", mux->name, e->source);
    g_string_free (q, TRUE);
  }
  return g_string_free (s, FALSE);
}
