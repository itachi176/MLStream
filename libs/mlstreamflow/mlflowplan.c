/*
 * From the nodes and wires of a flow to one straight chain of elements, and
 * everything that can be wrong with a flow before it runs.
 *
 * The nodes are put in the order of the wires. A wire is a mark on images and
 * objects: a node gets the marks of the output ports wired to it (in-marks)
 * and leaves its own (out-port). Crop has no element: it tells the next model
 * where to look, and what goes into it is what comes out. Nor has a node that is
 * switched off.
 */
#include "mlflow-private.h"

#include <dlfcn.h>
#include <errno.h>
#include <math.h>
#include <string.h>
#include <unistd.h>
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
  T_OFF,                        /* switched off: what comes in goes out */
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
  gint only;                    /* a test of this source; -1: all run */
  gchar *config_dir;
} Plan;

/* ---- issues --------------------------------------------------------------- */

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
/* A better repair for what was said last. */
#define FIX(what, value, ...) \
  ml_flow_issue_set_fix (g_ptr_array_index (p->issues, p->issues->len - 1), \
      what, value, __VA_ARGS__, NULL)

static JsonNode *
text_node (const gchar *text)
{
  return json_node_init_string (json_node_alloc (), text);
}

/* Use `value` (taken) for this setting; `say`: what an app calls it. */
static void
fix_value (Plan *p, const gchar *setting, JsonNode *value, const gchar *say)
{
  FIX ("value", value, "setting", setting, say ? "say" : NULL, say);
}

/* The same with every text `from` in it replaced. */
static JsonNode *
with_other_text (JsonNode *n, const gchar *from, const gchar *to)
{
  JsonNode *out;

  if (JSON_NODE_HOLDS_ARRAY (n)) {
    JsonArray *a = json_node_get_array (n), *b = json_array_new ();
    for (guint i = 0; i < json_array_get_length (a); i++)
      json_array_add_element (b, with_other_text (json_array_get_element (a,
                  i), from, to));
    out = json_node_new (JSON_NODE_ARRAY);
    json_node_take_array (out, b);
  } else if (JSON_NODE_HOLDS_OBJECT (n)) {
    JsonObject *o = json_node_get_object (n), *b = json_object_new ();
    GList *keys = json_object_get_members (o);
    for (GList *k = keys; k; k = k->next)
      json_object_set_member (b, k->data, with_other_text
          (json_object_get_member (o, k->data), from, to));
    g_list_free (keys);
    out = json_node_new (JSON_NODE_OBJECT);
    json_node_take_object (out, b);
  } else if (JSON_NODE_HOLDS_VALUE (n) && json_node_get_value_type (n) ==
      G_TYPE_STRING && g_str_equal (json_node_get_string (n), from)) {
    out = text_node (to);
  } else {
    out = json_node_copy (n);
  }
  return out;
}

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

/* The nearest value that is allowed. */
static void
fix_setting (Plan *p, const MLFlowSetting *s, JsonNode *v)
{
  GType type = JSON_NODE_HOLDS_VALUE (v) ? json_node_get_value_type (v) :
      G_TYPE_INVALID;

  if (s->type == ML_FLOW_SETTING_NUMBER && (type == G_TYPE_INT64 ||
          type == G_TYPE_DOUBLE)) {
    gdouble n = CLAMP (json_node_get_double (v), s->min, s->max);
    GString *say = g_string_new (NULL);

    if (s->step >= 1)
      n = round (n);
    ml_flow_json_append_number (say, n);
    fix_value (p, s->key, json_from_string (say->str, NULL), say->str);
    g_string_free (say, TRUE);
  } else if (s->type != ML_FLOW_SETTING_TEXT &&
      s->type != ML_FLOW_SETTING_JSON) {
    fix_value (p, s->key, json_node_new (JSON_NODE_NULL), NULL);
  }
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
      fix_value (p, k->data, json_node_new (JSON_NODE_NULL), NULL);
      ok = FALSE;
    }
  }
  g_list_free (keys);

  x->full = json_object_new ();
  for (const MLFlowSetting *s = x->info->settings; s && s->key; s++) {
    JsonNode *v = json_object_get_member (x->n->set, s->key);

    if (v && !ml_flow_setting_check (s, v, &err)) {
      BAD (x, s->key, "bad-setting", "%s", err->message);
      fix_setting (p, s, v);
      g_clear_error (&err);
      v = NULL;
      ok = FALSE;
    }
    for (const MLFlowOption *o = s->options; v && is_text (v) && o &&
        o->value; o++)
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
password_for (Plan *p, const gchar *user, gsize len, const gchar *host)
{
  /* "me%40home" is the name "me@home" */
  gchar *plain = g_uri_unescape_segment (user, user + len, NULL);
  gchar *both = plain ? g_strdup_printf ("%s@%s", plain, host) :
      g_strdup_printf ("%.*s@%s", (gint) len, user, host), *var;
  const gchar *pw = g_hash_table_lookup (p->flow->passwords, both);

  g_free (plain);
  g_free (both);
  if (!pw)
    pw = g_hash_table_lookup (p->flow->passwords, host);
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
  pw = password_for (p, start, (gsize) (at - start), host);
  g_free (host);
  if (!pw)
    return g_strdup (url);
  safe = g_uri_escape_string (pw, NULL, FALSE);
  out = g_strdup_printf ("%.*s:%s%s", (int) (at - url), url, safe, at);
  g_free (safe);
  return out;
}

static void
missing_file (Plan *p, Node *x, const gchar *key, const gchar *what,
    const gchar *name, const gchar *path)
{
  BAD (x, key, "file-missing", "%s %s", what, path);
  FIX ("file", NULL, "setting", key, "old", name);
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
      missing_file (p, x, key, "there is no file", v, path);
    g_free (path);
  }
  g_free (shown);
  if (uri)
    g_ptr_array_add (p->uris, uri);
}

/* What was said since there were `from` issues is about source i. Of one that
 * does not run nothing is said: a test of the others works. */
static void
issues_of_source (Plan *p, guint from, guint i, gboolean failed)
{
  if (p->only >= 0 && i != (guint) p->only) {
    g_ptr_array_set_size (p->issues, (gint) from);
    p->failed = failed;
    if (p->uris->len == i)      /* it keeps its number */
      g_ptr_array_add (p->uris, g_strdup (""));
  }
  for (guint k = from; k < p->issues->len; k++)
    ((MLFlowIssue *) g_ptr_array_index (p->issues, k))->source = (gint) i;
}

/* What a camera can have for itself: the settings that are for cameras only. */
static const MLFlowSetting *
find_camera_setting (const Node *x, const gchar *key)
{
  for (const MLFlowSetting *s = x->info->settings; s && s->key; s++)
    if (g_str_equal (s->key, key))
      return g_strcmp0 (s->only, "from=rtsp") == 0 ? s : NULL;
  return NULL;
}

/* {"url": "rtsp://...", "net": "tcp"}: a camera with a connection of its own.
 * For what it does not say the settings of the node are right. */
static void
check_camera (Plan *p, Node *x, const gchar *key, guint i, JsonObject *o)
{
  JsonNode *url = json_object_get_member (o, "url");
  GList *keys = json_object_get_members (o);

  for (GList *k = keys; k; k = k->next) {
    const MLFlowSetting *s = find_camera_setting (x, k->data);
    GError *err = NULL;

    if (g_str_equal (k->data, "url"))
      continue;
    if (!s) {
      BAD (x, key, "bad-setting", "camera %u has no setting '%s'", i + 1,
          (gchar *) k->data);
    } else if (!ml_flow_setting_check (s, json_object_get_member (o,
                k->data), &err)) {
      BAD (x, key, "bad-setting", "camera %u: %s", i + 1, err->message);
      g_error_free (err);
    }
  }
  g_list_free (keys);
  if (is_text (url))
    add_source (p, x, key, json_node_get_string (url), TRUE);
  else
    BAD (x, key, "bad-setting", "camera %u: expected its address as \"url\"",
        i + 1);
}

/* A setting of camera i: its own, or that of the node. */
static JsonNode *
get_of_camera (const Node *x, guint i, const gchar *key)
{
  JsonNode *v = get (x, "url");

  if (JSON_NODE_HOLDS_ARRAY (v)) {
    JsonNode *e = json_array_get_element (json_node_get_array (v), i);
    if (JSON_NODE_HOLDS_OBJECT (e) &&
        json_object_has_member (json_node_get_object (e), key))
      return json_object_get_member (json_node_get_object (e), key);
  }
  return get (x, key);
}

static void
check_source (Plan *p, Node *x)
{
  gboolean camera = is_pick (x, "from", "rtsp");
  const gchar *key = camera ? "url" : "v";
  JsonNode *v = get (x, key);
  JsonArray *a;
  guint len;

  if (!camera && g_strcmp0 (json_object_get_string_member_with_default
          (x->n->set, "from", "file"), "file") != 0)
    return;                     /* said already */
  if (is_text (v) && camera) {
    add_source (p, x, key, json_node_get_string (v), camera);
    return;
  }
  a = JSON_NODE_HOLDS_ARRAY (v) ? json_node_get_array (v) : NULL;
  len = a ? json_array_get_length (a) : 0;
  if (a && len == 0) {
    BAD (x, key, "empty", camera ? "type the address of a camera" :
        "choose a video");
    return;
  }
  if (len == 0 || len > MAX_SOURCES) {
    BAD (x, key, "bad-setting", len ?
        "%s: at most %d in one flow" : "expected a list of %s, 1 to %d",
        camera ? "addresses" : "files", MAX_SOURCES);
    return;
  }
  for (guint i = 0; i < len; i++) {
    JsonNode *e = json_array_get_element (a, i);
    guint said = p->issues->len;
    gboolean failed = p->failed;

    if (is_text (e))
      add_source (p, x, key, json_node_get_string (e), camera);
    else if (camera && JSON_NODE_HOLDS_OBJECT (e))
      check_camera (p, x, key, i, json_node_get_object (e));
    else
      BAD (x, key, "bad-setting", "number %u in the list: expected a text",
          i + 1);
    issues_of_source (p, said, i, failed);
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

/* Where models can be besides the place that our config files name: in the
 * directories of MLSTREAM_MODEL_PATH (a:b:c). Without it: where the guide of
 * an app puts them, which has none in it. */
static gchar *
elsewhere (const gchar *path)
{
  const gchar *env = g_getenv ("MLSTREAM_MODEL_PATH");
  gchar *name = g_path_get_basename (path), *out = NULL;
  gchar *standard = g_build_filename (g_get_home_dir (), "Library",
      "Application Support", "MLStream", "models", NULL);
  gchar **places = g_strsplit (env ? env : standard, ":", -1);

  for (gchar **s = places; *s && !out; s++) {
    gchar *f = g_build_filename (*s, name, NULL);
    if (**s && g_file_test (f, G_FILE_TEST_EXISTS))
      out = g_steal_pointer (&f);
    g_free (f);
  }
  g_strfreev (places);
  g_free (standard);
  g_free (name);
  return out;
}

/* The command that gets the model of this config file. */
static gchar *
how_to_get (Plan *p, const gchar *ini)
{
  static const struct { const gchar *ini, *script, *args; } all[] = {
    {"deim_n.ini", "export_deim.sh", ""},
    {"yolov8n.ini", "export_yolo.sh", ""},
    {"yolov8n_cls.ini", "export_yolo.sh", " yolov8n-cls"},
    {"plate.ini", "export_plate.sh", ""},
    {"ppocrv5_det.ini", "export_ppocr.sh", ""},
    {"ppocrv5_rec_en.ini", "export_ppocr.sh", ""},
  };

  for (guint i = 0; i < G_N_ELEMENTS (all); i++)
    if (g_str_equal (all[i].ini, ini)) {
      gchar *dir = g_path_get_dirname (p->config_dir);
      gchar *file = g_build_filename (dir, "tools", all[i].script, NULL);
      gchar *quoted = strpbrk (file, " '\"\\$`&()") ? g_shell_quote (file) :
          g_strdup (file);
      gchar *out = g_strconcat (quoted, all[i].args, NULL);

      g_free (quoted);
      g_free (file);
      g_free (dir);
      return out;
    }
  return NULL;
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
    FIX ("guide", NULL, "about", "app", NULL);
    g_error_free (err);
  } else if (!m->own) {
    file = g_key_file_get_string (kf, "model", "model-location", NULL);
    full = beside (m->ini, file ? g_strstrip (file) : "");
    if (!g_file_test (full, G_FILE_TEST_EXISTS) &&
        !(m->file = elsewhere (full))) {
      gchar *name = g_path_get_basename (full), *run = how_to_get (p, ini);

      BAD (x, key, "model-missing", "%s is not there. To get it: %s", name,
          run ? run : "see \"Exporting models\" in docs/REFERENCE.md");
      FIX ("guide", NULL, "about", "models", run ? "run" : NULL, run);
      g_free (run);
      g_free (name);
    }
    g_free (full);
    labels = m->labels_file ? NULL : g_key_file_get_string (kf, "model",
        "labels-file", NULL);
    if (labels) {
      full = beside (m->ini, g_strstrip (labels));
      if (!g_file_test (full, G_FILE_TEST_EXISTS))
        m->labels_file = elsewhere (full);
      m->names = read_lines (m->labels_file ? m->labels_file : full);
      g_free (full);
    } else {
      m->names = read_lines (m->labels_file);
    }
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
    BAD (x, "m", file ? "bad-setting" : "empty", "file: expected the path "
        "of a Core ML model");
  } else {
    m->file = full_path (p, json_node_get_string (file));
    if (!g_file_test (m->file, G_FILE_TEST_EXISTS))
      missing_file (p, x, "m", "there is no model", json_node_get_string
          (file), m->file);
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
    if (m->labels_file && !g_file_test (m->labels_file, G_FILE_TEST_EXISTS))
      missing_file (p, x, "m", "labels: there is no file",
          json_node_get_string (labels), m->labels_file);
    else if (!m->names)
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
    BAD (x, "look", a ? "empty" : "bad-setting", "expected \"all\" or a list "
        "of names");
    return;
  }
  for (guint i = 0; i < json_array_get_length (a); i++) {
    JsonNode *e = json_array_get_element (a, i);

    if (!is_text (e)) {
      BAD (x, "look", "bad-setting", "expected \"all\" or a list of names");
      return;
    }
    if (names && !g_strv_contains ((const gchar * const *) names,
            json_node_get_string (e))) {
      const gchar *name = json_node_get_string (e);
      const gchar *near = ml_flow_nearest_name (name,
          (const gchar * const *) names);

      BAD (x, "look", "bad-setting", "the model does not know '%s', but %s%s",
          name, near ? near : names[0], g_strv_length (names) > 1 ?
          " and others" : "");
      if (near)
        fix_value (p, "look", with_other_text (look, name, near), near);
    }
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
    BAD (x, "at", JSON_NODE_HOLDS_NULL (get (x, "at")) ? "empty" :
        "bad-setting", "%s", err->message);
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
fix_wire (Plan *p, const FlowWire *w)
{
  JsonNode *n = json_node_new (JSON_NODE_ARRAY);
  JsonArray *a = json_array_new ();
  gchar *from = w->port ? g_strconcat (w->from, ":", w->port, NULL) :
      g_strdup (w->from);

  json_array_add_string_element (a, from);
  json_array_add_string_element (a, w->to);
  json_node_take_array (n, a);
  FIX ("remove", n, NULL);
  g_free (from);
}

/* Is there a way along the wires? */
static gboolean
leads_to (const Plan *p, guint from, guint to, gboolean *seen)
{
  const Node *b = &p->nodes[to];

  if (from == to)
    return TRUE;
  if (seen[to])
    return FALSE;
  seen[to] = TRUE;
  for (guint k = 0; k < b->in->len; k++)
    if (leads_to (p, from, g_array_index (b->in, Input, k).from, seen))
      return TRUE;
  return FALSE;
}

static gboolean
is_way (const Plan *p, guint from, guint to)
{
  gboolean *seen = g_new0 (gboolean, p->n);
  gboolean way = leads_to (p, from, to, seen);

  g_free (seen);
  return way;
}

/* Where a wire from this node starts: "a" or "a:yes". */
static gchar *
first_end (const Node *x)
{
  return x->info->ports ? g_strconcat (x->n->id, ":", x->info->ports[0],
      NULL) : g_strdup (x->n->id);
}

static gboolean
is_show (const Node *x)
{
  return x->info && g_str_equal (x->info->type, "show");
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
      fix_wire (p, w);
      continue;
    }
    if (!a->info || !b->info)
      continue;                 /* said already */
    if (g_str_equal (b->info->type, "source")) {
      BAD (b, NULL, "bad-wire", "nothing goes into Source (from %s)",
          w->from);
      fix_wire (p, w);
      continue;
    }
    if (is_show (a)) {
      BAD (a, NULL, "bad-wire", "nothing comes out of Show (to %s)", w->to);
      fix_wire (p, w);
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
        fix_wire (p, w);
        g_free (known);
        continue;
      }
    } else if (w->port) {
      BAD (a, NULL, "bad-wire", "%s has one output: write \"%s\", not "
          "\"%s:%s\"", a->info->title, w->from, w->from, w->port);
      fix_wire (p, w);
      continue;
    }
    for (guint k = 0; k < b->in->len; k++) {
      Input *q = &g_array_index (b->in, Input, k);
      twice |= q->from == in.from && q->out == in.out;
    }
    if (!twice)
      g_array_append_val (b->in, in);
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
      if (!done[i] && !is_show (&p->nodes[i]))
        g_string_append_printf (who, "%s%s", who->len ? ", " : "",
            p->nodes[i].n->id);
    BAD ((Node *) NULL, NULL, "loop", "the wires go round in a circle: %s",
        who->str);
    for (guint i = p->flow->wires->len; i-- > 0;) {
      FlowWire *w = g_ptr_array_index (p->flow->wires, i);
      gint from = find (p, w->from), to = find (p, w->to);

      if (from >= 0 && to >= 0 && is_way (p, (guint) to, (guint) from)) {
        fix_wire (p, w);
        break;
      }
    }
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
    guint n_ports = x->type == T_CROP || x->type == T_SHOW ||
        x->type == T_OFF ? 0 : ml_flow_node_info_get_n_ports (x->info);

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
      x->plan.in |= a->type == T_CROP || a->type == T_OFF ? a->plan.in : a->port < 0 ? 0 :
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
    if (x->type == T_CROP || x->type == T_OFF)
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
    if (d < 0 || p->nodes[d].type != T_DETECT || !BEFORE (i, d)) {
      BAD (x, "on", "bad-setting", "'%s' is not a Detect before this node",
          on);
      fix_value (p, "on", json_node_new (JSON_NODE_NULL), NULL);
    } else
      x->gie = p->nodes[d].port;
    return;
  }
  near = nearest (p, i, is_detect);
  for (guint j = 0; j < p->n; j++)
    all += BEFORE (i, j) && p->nodes[j].type == T_DETECT;
  if (near->len == 1)
    x->gie = p->nodes[g_array_index (near, guint, 0)].port;
  else if (near->len < all) {
    const gchar *first = p->nodes[g_array_index (near, guint, 0)].n->id;

    BAD (x, "on", "choose-one", "choose a Detect: %s and %s are equally "
        "near", first, p->nodes[g_array_index (near, guint, 1)].n->id);
    fix_value (p, "on", text_node (first), first);
  }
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

/* A Track on another branch that follows the things of this node: a second one
 * would be too much. -1: none. */
static gint
other_track (Plan *p, guint i)
{
  for (guint j = 0; j < p->n; j++) {
    if (p->nodes[j].type != T_TRACK || BEFORE (j, i))
      continue;
    for (guint d = 0; d < p->n; d++)
      if (p->nodes[d].type == T_DETECT && p->nodes[d].primary &&
          BEFORE (i, d) && BEFORE (j, d))
        return (gint) j;
  }
  return -1;
}

static void
fix_needs (Plan *p, guint i, const gchar *type)
{
  gint track = g_str_equal (type, "track") ? other_track (p, i) : -1;

  for (guint j = 0; j < p->n; j++)
    if (BEFORE (i, j) && p->nodes[j].type == T_OFF &&
        g_str_equal (p->nodes[j].n->type, type)) {
      FIX ("on", NULL, "node", p->nodes[j].n->id);
      return;
    }
  if (track >= 0)
    FIX ("wire", NULL, "from", p->nodes[track].n->id, "to", p->nodes[i].n->id);
  else
    FIX ("add", NULL, "type", type, "before", p->nodes[i].n->id);
}

static void
check_needs (Plan *p, guint i)
{
  Node *x = &p->nodes[i];
  gboolean things = has_before (p, i, T_DETECT);
  MLFlowNodeFlags flags = x->type == T_LIGHT ? ml_flow_node_needs (x->node) :
      x->info->flags;

  if (x->type == T_OFF)
    return;
  if (!things && (flags & ML_FLOW_NODE_NEEDS_THINGS ||
          (x->type == T_CROP && is_pick (x, "of", "each")))) {
    BAD (x, NULL, "needs-things", "%s works on things: put a Detect before "
        "it", x->info->title);
    fix_needs (p, i, "detect");
  }
  if ((flags & ML_FLOW_NODE_NEEDS_ID) && !has_before (p, i,
          T_TRACK)) {
    BAD (x, NULL, "needs-id", "%s must know each thing again: put a Track "
        "before it", x->info->title);
    fix_needs (p, i, "track");
  }
  if ((flags & ML_FLOW_NODE_NEEDS_TEXT) && !has_before (p, i,
          T_READTEXT)) {
    BAD (x, NULL, "needs-text", "%s works on text: put a Read text before "
        "it", x->info->title);
    fix_needs (p, i, "readtext");
  }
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

static gboolean
makes_text (const Node *x)
{
  return x->type == T_CLASSIFY || x->type == T_READTEXT;
}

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
  if (makes_text (x))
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

static gboolean
is_taken (Plan *p, guint i, GPtrArray *gives, const gchar *name,
    const gchar **by)
{
  for (guint j = 0; j < p->n; j++)
    if (BEFORE (i, j) && has_value (g_ptr_array_index (gives, j), name,
            FALSE)) {
      *by = p->nodes[j].n->id;
      return TRUE;
    }
  return FALSE;
}

static gboolean
is_built_in (const gchar *name)
{
  return g_strv_contains (row_names, name) || g_str_equal (name, "things") ||
      g_strv_contains (line_names, name);
}

/* "label 2", or "count2" after a Count of each kind: "count ..." is always the
 * count of one of them. */
static void
fix_name (Plan *p, guint i, GPtrArray *gives, const gchar *key,
    const gchar *name)
{
  const gchar *by, *gap;
  gchar *other;

  if (g_strcmp0 (key, "name") != 0)
    return;
  other = g_strdup_printf ("%s ?", name);
  gap = is_taken (p, i, gives, other, &by) ? "" : " ";
  for (guint k = 2; k == 2 || is_taken (p, i, gives, other, &by); k++) {
    g_free (other);
    other = g_strdup_printf ("%s%s%u", name, gap, k);
  }
  fix_value (p, key, text_node (other), other);
  g_free (other);
}

/* A name that a node may give to a value; says so if not. */
static gboolean
check_name (Plan *p, guint i, GPtrArray *gives, const gchar *name)
{
  Node *x = &p->nodes[i];
  const gchar *key = has_setting (x, "name") ? "name" :
      has_setting (x, "gives") ? "gives" : NULL;
  const gchar *by;

  if (!*name || *name == '.') {
    BAD (x, key, *name ? "bad-setting" : "empty", *name ? "a name does not begin with a dot" :
        "expected a name");
    return FALSE;
  }
  if (is_built_in (name)) {
    BAD (x, key, "name-twice", "'%s' is there already: every thing or image "
        "has it", name);
    fix_name (p, i, gives, key, name);
    return FALSE;
  }
  if (is_taken (p, i, gives, name, &by)) {
    BAD (x, key, "name-twice", "%s already makes a value '%s'", by, name);
    fix_name (p, i, gives, key, name);
    return FALSE;
  }
  return TRUE;
}

/* ---- what there is before a node ------------------------------------------ */

static const gchar *
type_name (MLValueType type)
{
  return type == ML_VALUE_NUMBER ? "number" : type == ML_VALUE_TEXT ?
      "text" : NULL;
}

static JsonObject *
add_value (JsonArray *to, const gchar *name, const gchar *type,
    gboolean on_image, const gchar *from, gboolean groups)
{
  JsonObject *o = json_object_new ();

  json_object_set_string_member (o, "name", name);
  json_object_set_string_member (o, "type", type);
  json_object_set_string_member (o, "of", on_image ? "image" : "row");
  if (from)
    json_object_set_string_member (o, "from", from);
  if (groups)
    json_object_set_boolean_member (o, "groups", TRUE);
  json_array_add_object_element (to, o);
  return o;
}

static void
add_values_of (Plan *p, JsonArray *to, guint i, GArray *values,
    gboolean on_image_only)
{
  for (guint m = 0; m < values->len; m++) {
    const MLFlowValueInfo *v = &g_array_index (values, MLFlowValueInfo, m);
    JsonObject *o;

    if (!type_name (v->type) || *v->name == '.' || (on_image_only &&
            !v->on_image))
      continue;
    o = add_value (to, v->name, type_name (v->type), v->on_image,
        p->nodes[i].n->id, v->groups);
    if (v->words) {
      JsonArray *words = json_array_new ();
      for (const gchar *const *w = v->words; *w; w++)
        json_array_add_string_element (words, *w);
      json_object_set_array_member (o, "words", words);
    }
    if (makes_text (&p->nodes[i])) {
      gchar *score = g_strconcat (v->name, " score", NULL);
      add_value (to, score, "number", v->on_image, p->nodes[i].n->id, FALSE);
      g_free (score);
    }
  }
}

/* The values that node i may use: what check_values () accepts. */
static JsonArray *
values_before (Plan *p, guint i, GPtrArray *gives)
{
  const Node *x = &p->nodes[i];
  gboolean image = (x->info->flags & ML_FLOW_NODE_ABOUT_IMAGE) != 0;
  JsonArray *a = json_array_new ();

  if (image)
    add_value (a, "things", "number", TRUE, NULL, FALSE);
  for (const gchar *const *s = row_names; !image && *s && has_before (p, i,
          T_DETECT); s++)
    if (!g_str_equal (*s, "id") || has_before (p, i, T_TRACK))
      add_value (a, *s, g_str_equal (*s, "name") ? "text" : "number", FALSE,
          NULL, FALSE);
  for (guint k = 0; k < p->n; k++)
    if (BEFORE (i, p->order[k]))
      add_values_of (p, a, p->order[k], g_ptr_array_index (gives,
              p->order[k]), image);
  return a;
}

static const gchar *
nearest_value (Plan *p, guint i, GPtrArray *gives, const gchar *name)
{
  JsonArray *a = values_before (p, i, gives);
  GPtrArray *names = g_ptr_array_new ();
  const gchar *near;

  for (guint k = 0; k < json_array_get_length (a); k++)
    g_ptr_array_add (names, (gpointer) g_intern_string
        (json_object_get_string_member (json_array_get_object_element (a, k),
                "name")));
  g_ptr_array_add (names, NULL);
  near = ml_flow_nearest_name (name, (const gchar *const *) names->pdata);
  g_ptr_array_unref (names);
  json_array_unref (a);
  return near;
}

/* The names of the things that a Detect finds: all that its model knows, or
 * only those it looks for. NULL: not known before the model is loaded. */
static JsonNode *
names_of (const Node *x, gboolean all)
{
  JsonNode *look = get (x, "look"), *n;
  JsonArray *a;

  if (!all && JSON_NODE_HOLDS_ARRAY (look))
    return json_node_copy (look);
  if (!x->model.names)
    return json_node_new (JSON_NODE_NULL);
  a = json_array_new ();
  for (gchar **s = x->model.names; *s; s++)
    if (**s)
      json_array_add_string_element (a, *s);
  n = json_node_new (JSON_NODE_ARRAY);
  json_node_take_array (n, a);
  return n;
}

static JsonArray *
kinds_before (Plan *p, guint i, gboolean and_this)
{
  static const struct {
    Type type;
    const gchar *name;
  } kinds[] = { {T_DETECT, "things"}, {T_TRACK, "id"}, {T_READTEXT, "text"} };
  JsonArray *a = json_array_new ();

  for (guint k = 0; k < G_N_ELEMENTS (kinds); k++)
    if (has_before (p, i, kinds[k].type) || (and_this &&
            p->nodes[i].type == kinds[k].type))
      json_array_add_string_element (a, kinds[k].name);
  return a;
}

static void
tell_about (Plan *p, guint i, GPtrArray *gives, JsonObject *about)
{
  const Node *x = &p->nodes[i];
  JsonObject *o = json_object_new ();
  JsonArray *own = json_array_new (), *things = json_array_new ();

  json_object_set_array_member (o, "before", kinds_before (p, i, FALSE));
  json_object_set_array_member (o, "after", kinds_before (p, i, TRUE));
  json_object_set_array_member (o, "values", values_before (p, i, gives));
  add_values_of (p, own, i, g_ptr_array_index (gives, i), FALSE);
  json_object_set_array_member (o, "gives", own);
  for (guint k = 0; k < p->n; k++) {
    const Node *d = &p->nodes[p->order[k]];
    JsonObject *t;

    if (!BEFORE (i, p->order[k]) || d->type != T_DETECT)
      continue;
    t = json_object_new ();
    json_object_set_string_member (t, "from", d->n->id);
    json_object_set_member (t, "names", names_of (d, FALSE));
    json_array_add_object_element (things, t);
  }
  json_object_set_array_member (o, "things", things);
  if (x->type == T_DETECT)
    json_object_set_member (o, "labels", names_of (x, TRUE));
  json_object_set_object_member (about, x->n->id, o);
}

static void
check_values (Plan *p, JsonObject *about)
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
      if (ok)
        continue;
      BAD (x, reads_key (x), "unknown-value", "no node before this one makes "
          "%s '%s'%s", image ? "a number of the image called" : "a value",
          name, g_str_equal (name, "id") ? ": put a Track before it" : "");
      if (g_str_equal (name, "id")) {
        fix_needs (p, i, "track");
      } else if (reads_key (x)) {
        const gchar *near = nearest_value (p, i, gives, name);
        if (near)
          fix_value (p, reads_key (x), with_other_text (get (x,
                      reads_key (x)), name, near), near);
      }
    }
    g_ptr_array_unref (reads);
  }
  for (guint i = 0; about && i < p->n; i++)
    tell_about (p, i, gives, about);
  g_ptr_array_unref (gives);
}

/* ---- what the flow fills in ------------------------------------------------ */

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
  else if (near->len) {
    const Node *first = &p->nodes[g_array_index (near, guint, 0)];

    BAD (x, "what", "choose-one", "choose a value: %s and %s are equally "
        "near", first->n->id, p->nodes[g_array_index (near, guint,
                1)].n->id);
    fix_value (p, "what", text_node (get_text (first, "name")),
        get_text (first, "name"));
  } else {
    BAD (x, "what", "empty", "choose a value: there is no Read text or "
        "Classify before it");
  }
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

/* "a.csv" -> "a_2.csv" */
static void
fix_file (Plan *p, const gchar *file)
{
  const gchar *dot = strrchr (file, '.');
  gchar *other = NULL;
  gboolean taken = TRUE;

  for (guint k = 2; dot && taken; k++) {
    g_free (other);
    other = g_strdup_printf ("%.*s_%u%s", (gint) (dot - file), file, k, dot);
    taken = FALSE;
    for (guint i = 0; i < p->n; i++) {
      JsonNode *f = json_object_get_member (p->nodes[i].n->set, "file");
      taken |= is_text (f) && g_str_equal (json_node_get_string (f), other);
    }
  }
  if (other)
    fix_value (p, "file", text_node (other), other);
  g_free (other);
}

/* Before the models are loaded, not after. */
static void
check_place (Plan *p, Node *x, const gchar *path)
{
  gchar *dir = g_path_get_dirname (path);
  gboolean there = g_file_test (path, G_FILE_TEST_EXISTS);

  if (!g_file_test (dir, G_FILE_TEST_IS_DIR)) {
    BAD (x, "file", "folder-missing", "there is no folder %s", dir);
    FIX ("folder", NULL, "path", dir);
  } else if (g_file_test (path, G_FILE_TEST_IS_DIR)) {
    BAD (x, "file", "cannot-write", "%s is a folder", path);
  } else if (access (there ? path : dir, W_OK) != 0) {
    BAD (x, "file", "cannot-write", "cannot write %s: %s", there ? path :
        dir, g_strerror (errno));
  }
  g_free (dir);
}

/* A file that belongs to one node. */
static void
fill_file (Plan *p, guint i, gboolean test)
{
  Node *x = &p->nodes[i];
  gchar *path = full_path (p, get_text (x, "file"));
  gboolean twice = FALSE;

  json_object_set_string_member (x->set, "file", path);
  for (guint j = 0; j < i; j++) {
    const Node *o = &p->nodes[j];
    if (o->set && has_setting (o, "file") && g_str_equal (path,
            json_object_get_string_member_with_default (o->set, "file", ""))) {
      BAD (x, "file", "bad-setting", "%s writes to this file, too",
          o->n->id);
      fix_file (p, get_text (x, "file"));
      twice = TRUE;
    }
  }
  /* a test writes nothing */
  if (!test && !twice && *get_text (x, "file"))
    check_place (p, x, path);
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

static void
check_python (Plan *p, Node *x)
{
  gchar *python = ml_flow_find_python ();

  if (!python)
    BAD (x, NULL, "python-missing", "there is no Python 3 on this Mac");
  g_free (python);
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
      fill_file (p, i, test);
    if (g_str_equal (x->info->type, "python"))
      check_python (p, x);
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

/* Show what comes out of it. */
static void
fix_end (Plan *p, const Node *x)
{
  gchar *from = first_end (x);

  for (guint i = 0; i < p->n; i++)
    if (is_show (&p->nodes[i])) {
      FIX ("wire", NULL, "from", from, "to", p->nodes[i].n->id);
      g_free (from);
      return;
    }
  FIX ("add", NULL, "type", "show", "after", from);
  g_free (from);
}

/* A wire starts here, and not only to what is switched off. */
static gboolean
leads_on (const Plan *p, guint i)
{
  for (guint j = 0; j < p->n; j++) {
    const Node *x = &p->nodes[j];
    for (guint k = 0; k < x->in->len; k++)
      if (g_array_index (x->in, Input, k).from == i && (x->type != T_OFF ||
              leads_on (p, j)))
        return TRUE;
  }
  return FALSE;
}

static void
check_effects (Plan *p)
{
  for (guint k = 0; k < p->n; k++) {
    Node *x = &p->nodes[p->order[k]];

    if (x->type == T_CROP && !x->crop_used) {
      WARN (x, "no-effect", "no model looks at this: put %s after it",
          is_pick (x, "of", "area") ? "a Detect or Classify" :
          "a Detect, Classify or Read text");
      FIX ("add", NULL, "type", "detect", "after", x->n->id);
    } else if (x->type != T_OFF && !leads_on (p, p->order[k]) &&
        !(x->info->flags & ML_FLOW_NODE_IS_OUTPUT)) {
      WARN (x, "no-effect", "nobody sees what comes out of %s",
          x->info->title);
      fix_end (p, x);
    }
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
  if (m->file)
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

    if (!BEFORE (show, i) || x->type == T_OFF || !x->info->shape)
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
  guint w, h, columns = 1, rows;
  gchar *shapes;

  picture_size (source, &w, &h);
  w = MIN (w, 1920);
  h = MIN (h, 1080);
  /* as mltiler does it; each video keeps its shape, also in a grid of 2 x 1 */
  while (columns * columns < p->uris->len)
    columns++;
  rows = (MAX (p->uris->len, 1) + columns - 1) / columns;
  set (e, "width", "%u", w);
  set (e, "height", "%u", h / columns * rows);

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
    if (p->nodes[j].port >= 0 && p->nodes[j].info->flags &
        ML_FLOW_NODE_FOR_SHOW)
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
    const gchar *net;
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
    net = json_node_get_string (get_of_camera (x, i, "net"));
    if (!g_str_equal (net, "auto"))
      set (e, "rtsp-protocols", "%s", net);
    set_number (e, "latency",
        json_node_get_double (get_of_camera (x, i, "late")));
    set_number (e, "reconnect-interval",
        json_node_get_double (get_of_camera (x, i, "again")));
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
    if (x->type == T_CROP) {
      n.cuts = TRUE;
      n.pad = get_number (x, "pad") / 100;
      if (is_pick (x, "of", "area"))
        n.area = ml_flow_places_new (get (x, "at"), 2, 2, NULL);
    }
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
  for (guint i = 0; i < plan->nodes->len; i++) {
    g_free (g_array_index (plan->nodes, FlowPlanNode, i).id);
    ml_flow_places_unref (g_array_index (plan->nodes, FlowPlanNode, i).area);
  }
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
    if (x->n->off) {            /* whatever is wrong with it */
      x->type = T_OFF;
      if (g_str_equal (x->info->type, "source")) {
        BAD (x, NULL, "no-source", "the Source is switched off");
        FIX ("on", NULL, "node", x->n->id);
        n_sources++;
      }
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

/* From the last node before it that is not behind it. */
static void
fix_input (Plan *p, guint i)
{
  gint from = -1;

  for (guint k = 1; k < p->n && from < 0; k++) {
    guint j = (i + p->n - k) % p->n;
    if (p->nodes[j].info && !is_show (&p->nodes[j]) && !is_way (p, i, j))
      from = (gint) j;
  }
  if (from >= 0) {
    gchar *end = first_end (&p->nodes[from]);
    FIX ("wire", NULL, "from", end, "to", p->nodes[i].n->id);
    g_free (end);
  }
}

static void
check_flow (Plan *p, gboolean test, JsonObject *about)
{
  gboolean complete = TRUE;

  check_nodes (p);
  read_wires (p);
  for (guint i = 0; i < p->n; i++) {
    Node *x = &p->nodes[i];
    gboolean wired = FALSE;

    complete &= x->info != NULL;
    if (!x->info || x->type == T_SOURCE || x->type == T_OFF || x->in->len)
      continue;
    /* a wrong wire has been said */
    for (guint k = 0; k < p->flow->wires->len; k++)
      wired |= g_str_equal (((FlowWire *) g_ptr_array_index (p->flow->wires,
                  k))->to, x->n->id);
    if (!wired) {
      BAD (x, NULL, "no-input", "no wire goes into this node");
      fix_input (p, i);
    }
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
  check_values (p, about);
  check_effects (p);
}

FlowPlan *
ml_flow_plan (MLFlow *flow, gint only_source, GPtrArray *issues,
    JsonObject *about)
{
  Plan p = { .flow = flow, .issues = issues, .n = flow->nodes->len,
    .only = only_source
  };
  FlowPlan *out = NULL;

  p.nodes = g_new0 (Node, p.n + 1);
  p.order = g_new0 (guint, p.n + 1);
  p.before = g_new0 (gboolean, p.n * p.n + 1);
  p.uris = g_ptr_array_new_with_free_func (g_free);
  p.config_dir = find_configs ();
  check_flow (&p, only_source >= 0, about);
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
