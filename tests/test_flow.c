/*
 * MLFlow: reading, checking (a test for every code), and running flows. The
 * nodes here need no model; what does is skipped when models/ is empty.
 */
#include <glib/gstdio.h>
#include <gst/gst.h>
#include <json-glib/json-glib.h>
#include <signal.h>
#include <string.h>
#include <mlstream/mlflow.h>
#include <mlstream/mlflownode.h>

static gchar *tmp;              /* clip.mp4, configs of models not there */
static gchar *models;           /* configs of the real ones, or NULL */

/* ---- nodes for the tests --------------------------------------------------- */

/* "maker" puts a thing on every image, as wide as `wide` says, with the value
 * "size", and counts the images in "number". "needy": see its flags. */
typedef struct {
  MLFlowNode parent;
  gint wide, n;
  gchar *name;
} Maker;
typedef MLFlowNodeClass MakerClass;
GType maker_get_type (void);
G_DEFINE_TYPE (Maker, maker, ML_TYPE_FLOW_NODE);

static const MLFlowSetting maker_settings[] = {
  {"wide", "Wide", ML_FLOW_SETTING_NUMBER, "50", 1, 1000, 1},
  {"name", "Name", ML_FLOW_SETTING_TEXT, "\"size\""},
  {NULL}
};
static const MLFlowNodeInfo maker_info = {
  "maker", "Maker", "Makes a thing", NULL, maker_settings
};

static gboolean
maker_configure (MLFlowNode *node, JsonObject *set, GError **error)
{
  Maker *self = (Maker *) node;

  (void) error;
  self->wide = (gint) json_object_get_int_member (set, "wide");
  g_free (self->name);
  self->name = g_strdup (json_object_get_string_member (set, "name"));
  return TRUE;
}

static void
maker_process (MLFlowNode *node, MLFlowFrame *f)
{
  Maker *self = (Maker *) node;
  MLObjectMeta *o = ml_batch_meta_acquire_object (f->meta->batch);

  o->rect = (MLRect) { 10, 20, (gfloat) self->wide, 40 };
  o->confidence = 0.7f;
  ml_object_meta_set_label (o, "thing");
  ml_frame_meta_add_object (f->meta, o);
  ml_object_meta_set_number (o, g_quark_from_string (self->name), f->port,
      self->wide);
  ml_object_meta_set_text (o, g_quark_from_string ("word"), f->port,
      "say \"a\"\n", 0.9f);
  ml_frame_meta_set_number (f->meta, g_quark_from_string ("number"), f->port,
      ++self->n);
  ml_flow_frame_pass_row (f, o, 0);
}

static void
maker_reset (MLFlowNode *node, guint source)
{
  (void) source;
  ((Maker *) node)->n = 0;
}

static void
maker_gives (MLFlowNode *node, GArray *values)
{
  ml_flow_values_add (values, ((Maker *) node)->name, ML_VALUE_NUMBER, FALSE);
  ml_flow_values_add (values, "word", ML_VALUE_TEXT, FALSE);
  ml_flow_values_add (values, "number", ML_VALUE_NUMBER, TRUE);
}

static void
maker_finalize (GObject *o)
{
  g_free (((Maker *) o)->name);
  G_OBJECT_CLASS (maker_parent_class)->finalize (o);
}

static void
maker_class_init (MakerClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = maker_finalize;
  klass->info = &maker_info;
  klass->configure = maker_configure;
  klass->process = maker_process;
  klass->reset = maker_reset;
  klass->gives = maker_gives;
}

static void
maker_init (Maker *self)
{
  (void) self;
}

#define NEEDY(name, Name, flag) \
  typedef MLFlowNode Name; \
  typedef MLFlowNodeClass Name##Class; \
  GType name##_get_type (void); \
  G_DEFINE_TYPE (Name, name, ML_TYPE_FLOW_NODE); \
  static const MLFlowNodeInfo name##_info = { \
    #name, #Name, "", NULL, NULL, NULL, flag \
  }; \
  static void name##_process (MLFlowNode *n, MLFlowFrame *f) \
  { (void) n; ml_flow_frame_pass_rows (f, 0); } \
  static void name##_class_init (Name##Class *k) \
  { k->info = &name##_info; k->process = name##_process; } \
  static void name##_init (Name *n) { (void) n; }

/* Fails (n even) or warns on its third image, as failures[n / 2] says; 100:
 * takes 14 s for it. */
typedef struct {
  MLFlowNode parent;
  guint n, images;
} Breaks;
typedef MLFlowNodeClass BreaksClass;
GType breaks_get_type (void);
G_DEFINE_TYPE (Breaks, breaks, ML_TYPE_FLOW_NODE);
static const MLFlowSetting breaks_settings[] = {
  {"n", "N", ML_FLOW_SETTING_NUMBER, "0", 0, 100, 1},
  {NULL}
};
static const MLFlowNodeInfo breaks_info = {
  .type = "breaks", .title = "Breaks", .say = "",
  .settings = breaks_settings
};
static void breaks_process (MLFlowNode *node, MLFlowFrame *f);

static gboolean
breaks_configure (MLFlowNode *node, JsonObject *set, GError **error)
{
  (void) error;
  ((Breaks *) node)->n = (guint) json_object_get_int_member (set, "n");
  return TRUE;
}

static void
breaks_class_init (BreaksClass *k)
{
  k->info = &breaks_info;
  k->configure = breaks_configure;
  k->process = breaks_process;
}

static void
breaks_init (Breaks *self)
{
  (void) self;
}

NEEDY (needid, NeedId, ML_FLOW_NODE_NEEDS_ID)
NEEDY (needtext, NeedText, ML_FLOW_NODE_NEEDS_TEXT)
NEEDY (needthings, NeedThings, ML_FLOW_NODE_NEEDS_THINGS)

/* Takes 40 ms for an image. */
typedef MLFlowNode Slow;
typedef MLFlowNodeClass SlowClass;
GType slow_get_type (void);
G_DEFINE_TYPE (Slow, slow, ML_TYPE_FLOW_NODE);
static const MLFlowNodeInfo slow_info = { "slow", "Slow", "", NULL, NULL };

static void
slow_process (MLFlowNode *n, MLFlowFrame *f)
{
  (void) n;
  (void) f;
  g_usleep (40000);
}

static void
slow_class_init (SlowClass *k)
{
  k->info = &slow_info;
  k->process = slow_process;
}

static void
slow_init (Slow *n)
{
  (void) n;
}

/* ---- reading --------------------------------------------------------------- */

static MLFlow *
flow_new (const gchar *format, ...) G_GNUC_PRINTF (1, 2);

/* ' for ". */
static MLFlow *
flow_new (const gchar *format, ...)
{
  va_list args;
  gchar *json;
  GError *err = NULL;
  MLFlow *flow;

  va_start (args, format);
  json = g_strdup_vprintf (format, args);
  va_end (args);
  g_strdelimit (json, "'", '"');
  flow = ml_flow_new_from_json (json, tmp, &err);
  g_assert_no_error (err);
  g_assert_nonnull (flow);
  g_free (json);
  return flow;
}

static void
test_bad_files (void)
{
  static const struct {
    const gchar *json, *say;
  } bad[] = {
    {"{", "not JSON"},
    {"[]", "not a flow file"},
    {"{'nodes': []}", "version: expected 1"},
    {"{'version': 2, 'nodes': []}", "knows version 1"},
    {"{'version': 1}", "nodes: expected a list"},
    {"{'version': 1, 'nodes': [], 'wire': []}", "unknown key \"wire\""},
    {"{'version': 1, 'nodes': [], 'wires': {}}", "wires: expected a list"},
    {"{'version': 1, 'nodes': [3]}", "node 1: expected"},
    {"{'version': 1, 'nodes': [{'id': 'A', 'type': 'show'}]}",
        "small letters"},
    {"{'version': 1, 'nodes': [{'id': 'a b', 'type': 'show'}]}",
        "small letters"},
    {"{'version': 1, 'nodes': [{'id': 'a'}]}", "type: expected"},
    {"{'version': 1, 'nodes': [{'id': 'a', 'type': 'show', 'x': 1}]}",
        "unknown key \"x\""},
    {"{'version': 1, 'nodes': [{'id': 'a', 'type': 'show', 'set': []}]}",
        "set: expected"},
    {"{'version': 1, 'nodes': [{'id': 'a', 'type': 'show'}, "
        "{'id': 'a', 'type': 'show'}]}", "two nodes"},
    {"{'version': 1, 'nodes': [], 'wires': [['a']]}", "wire 1: expected"},
    {"{'version': 1, 'nodes': [], 'wires': [['a', 2]]}", "wire 1: expected"},
  };

  for (guint i = 0; i < G_N_ELEMENTS (bad); i++) {
    gchar *json = g_strdelimit (g_strdup (bad[i].json), "'", '"');
    GError *err = NULL;
    MLFlow *flow = ml_flow_new_from_json (json, NULL, &err);

    g_assert_null (flow);
    g_assert_error (err, ML_FLOW_ERROR, ML_FLOW_ERROR_BAD_FILE);
    if (!strstr (err->message, bad[i].say))
      g_error ("%s: %s", bad[i].json, err->message);
    g_error_free (err);
    g_free (json);
  }
  {
    GError *err = NULL;
    g_assert_null (ml_flow_new_from_file ("/not/there.json", &err));
    g_assert_nonnull (err);
    g_error_free (err);
  }
}

/* ---- checking --------------------------------------------------------------- */

/* "node.setting:code node:code ..." in order; warnings begin with ~. */
static gchar *
issues_of (MLFlow *flow)
{
  GPtrArray *issues = ml_flow_check (flow);
  GString *s = g_string_new (NULL);

  for (guint i = 0; i < issues->len; i++) {
    MLFlowIssue *x = g_ptr_array_index (issues, i);
    g_test_message ("%s: %s", x->code, x->text);
    g_assert_cmpstr (x->text, !=, "");
    g_string_append_printf (s, "%s%s%s%s%s:%s", s->len ? " " : "",
        x->warning ? "~" : "", x->node ? x->node : "",
        x->setting ? "." : "", x->setting ? x->setting : "", x->code);
  }
  g_ptr_array_unref (issues);
  return g_string_free (s, FALSE);
}

#define SRC "{'id': 'in', 'type': 'source', 'set': {'v': ['clip.mp4']}}"
#define NODE(id, type) "{'id': '" id "', 'type': '" type "'}"
#define SET(id, type, set) "{'id': '" id "', 'type': '" type "', 'set': {" \
    set "}}"
#define OFF(id, type, set) "{'id': '" id "', 'type': '" type \
    "', 'off': true, 'set': {" set "}}"
#define FLOW(nodes, wires) "{'version': 1, 'nodes': [" nodes "], 'wires': [" \
    wires "]}"

static const struct {
  const gchar *name, *json, *issues;
} checks[] = {
  /* clean ones */
  {"ok", FLOW (SRC "," NODE ("car", "detect") "," NODE ("track", "track") ","
        NODE ("out", "show"), "['in', 'car'], ['car', 'track'], "
        "['track', 'out']"), ""},
  {"ok-plate", FLOW (SRC "," NODE ("car", "detect") "," NODE ("t", "track")
        "," SET ("cut", "crop", "'pad': 5") ","
        SET ("find", "detect", "'m': 'text'") "," NODE ("read", "readtext")
        "," SET ("good", "filter", "'if': [{'f': 'text score', 'op': '>=', "
            "'v': 0.8}, {'f': 'id', 'op': '>=', 'v': 1}]") ","
        NODE ("out", "show"), "['in', 'car'], ['car', 't'], ['t', 'cut'], "
        "['cut', 'find'], ['find', 'read'], ['read', 'good'], "
        "['good', 'out'], ['t', 'out']"), ""},
  {"ok-if", FLOW (SRC "," NODE ("car", "detect") ","
        SET ("any", "if", "'if': [{'f': 'things', 'op': '>=', 'v': 1}, "
            "{'f': 'dog', 'op': '>=', 'v': 1}]") "," NODE ("out", "show"),
        "['in', 'car'], ['car', 'any'], ['any:yes', 'out']"), ""},
  {"ok-order", FLOW (NODE ("out", "show") "," NODE ("car", "detect") "," SRC,
        "['car', 'out'], ['in', 'car']"), ""},
  {"ok-whole-image", FLOW (SRC "," NODE ("what", "classify") ","
        SET ("i", "if", "'if': [{'f': 'label', 'op': '=', 'v': 'cat'}]") ","
        NODE ("out", "show"), "['in', 'what'], ['what', 'i'], "
        "['i:no', 'out']"), ""},
  {"ok-two-tracks", FLOW (SRC "," NODE ("a", "detect") "," NODE ("b",
            "detect") "," NODE ("ta", "track") "," NODE ("tb", "track") ","
        NODE ("out", "show"), "['in', 'a'], ['in', 'b'], ['a', 'ta'], "
        "['b', 'tb'], ['ta', 'out'], ['tb', 'out']"), ""},

  /* a flow as a whole */
  {"no-source", FLOW (NODE ("car", "detect"), ""),
        ":no-source car:no-input ~car:no-effect"},
  {"many-sources", FLOW (SRC "," SET ("in2", "source", "'v': ['clip.mp4']")
        "," NODE ("out", "show"), "['in', 'out'], ['in2', 'out']"),
        "in2:many-sources"},
  {"many-shows", FLOW (SRC "," NODE ("a", "show") "," NODE ("b", "show"),
        "['in', 'a'], ['in', 'b']"), "b:many-shows"},
  {"loop", FLOW (SRC "," NODE ("a", "filter") "," NODE ("b", "filter"),
        "['in', 'a'], ['a', 'b'], ['b', 'a']"), ":loop"},
  {"no-input", FLOW (SRC "," NODE ("a", "detect") "," NODE ("out", "show"),
        "['in', 'out']"), "a:no-input ~a:no-effect"},
  {"unknown-node", FLOW (SRC "," NODE ("a", "magic"), "['in', 'a']"),
        "a:unknown-node"},
  {"begin", FLOW (SRC "," NODE ("a", "begin"), "['in', 'a']"),
        "a:unknown-node"},
  {"not-yet-node", FLOW (SRC "," NODE ("a", "pose"), "['in', 'a']"),
        "a:not-yet"},

  /* wires */
  {"wire-nowhere", FLOW (SRC "," NODE ("out", "show"), "['in', 'out'], "
        "['in', 'x']"), ":bad-wire"},
  {"wire-into-source", FLOW (SRC "," NODE ("a", "filter"), "['in', 'a'], "
        "['a', 'in']"), "in:bad-wire ~a:no-effect"},
  {"wire-out-of-show", FLOW (SRC "," NODE ("out", "show") ","
        NODE ("a", "filter"), "['in', 'out'], ['out', 'a']"),
        "out:bad-wire ~a:no-effect"},
  {"wire-no-port", FLOW (SRC "," NODE ("i", "if") "," NODE ("out", "show"),
        "['in', 'i'], ['i', 'out']"), "i:bad-wire ~i:no-effect"},
  {"wire-bad-port", FLOW (SRC "," NODE ("i", "if") "," NODE ("out", "show"),
        "['in', 'i'], ['i:maybe', 'out']"), "i:bad-wire ~i:no-effect"},
  {"wire-port-of-one", FLOW (SRC "," NODE ("out", "show"),
        "['in:yes', 'out']"), "in:bad-wire ~in:no-effect"},

  /* what nodes need */
  {"needs-things-track", FLOW (SRC "," NODE ("t", "track") ","
        NODE ("out", "show"), "['in', 't'], ['t', 'out']"),
        "t:needs-things"},
  {"needs-things-read", FLOW (SRC "," NODE ("r", "readtext") ","
        NODE ("out", "show"), "['in', 'r'], ['r', 'out']"),
        "r:needs-things"},
  {"needs-things-crop", FLOW (SRC "," NODE ("c", "crop") ","
        NODE ("d", "detect") "," NODE ("out", "show"),
        "['in', 'c'], ['c', 'd'], ['d', 'out']"), "c:needs-things"},
  {"needs-things", FLOW (SRC "," NODE ("n", "needthings") ","
        NODE ("out", "show"), "['in', 'n'], ['n', 'out']"),
        "n:needs-things"},
  /* a Detect in another branch does not help */
  {"needs-things-branch", FLOW (SRC "," NODE ("d", "detect") ","
        NODE ("t", "track") "," NODE ("out", "show"),
        "['in', 'd'], ['in', 't'], ['d', 'out'], ['t', 'out']"),
        "t:needs-things"},
  {"needs-id", FLOW (SRC "," NODE ("d", "detect") "," NODE ("n", "needid")
        "," NODE ("out", "show"), "['in', 'd'], ['d', 'n'], ['n', 'out']"),
        "n:needs-id"},
  {"needs-text", FLOW (SRC "," NODE ("d", "detect") ","
        NODE ("n", "needtext") "," NODE ("out", "show"),
        "['in', 'd'], ['d', 'n'], ['n', 'out']"), "n:needs-text"},

  /* names and ids */
  {"track-twice", FLOW (SRC "," NODE ("d", "detect") "," NODE ("a", "track")
        "," NODE ("b", "track") "," NODE ("out", "show"),
        "['in', 'd'], ['d', 'a'], ['a', 'b'], ['b', 'out']"),
        "b:track-twice"},
  {"track-twice-branches", FLOW (SRC "," NODE ("d", "detect") ","
        NODE ("a", "track") "," NODE ("b", "track") "," NODE ("out", "show"),
        "['in', 'd'], ['d', 'a'], ['d', 'b'], ['a', 'out'], ['b', 'out']"),
        "b:track-twice"},
  {"name-twice", FLOW (SRC "," NODE ("a", "maker") "," NODE ("b", "classify")
        "," SET ("c", "classify", "") "," NODE ("out", "show"),
        "['in', 'a'], ['a', 'b'], ['b', 'c'], ['c', 'out']"),
        "c.name:name-twice"},
  {"name-of-thing", FLOW (SRC "," SET ("b", "classify", "'name': 'score'")
        "," NODE ("out", "show"), "['in', 'b'], ['b', 'out']"),
        "b.name:name-twice"},
  {"no-name", FLOW (SRC "," SET ("b", "classify", "'name': ''")
        "," NODE ("out", "show"), "['in', 'b'], ['b', 'out']"),
        "b.name:empty"},
  {"unknown-value", FLOW (SRC "," NODE ("d", "detect") ","
        SET ("f", "filter", "'if': [{'f': 'text', 'op': '=', 'v': 'A'}]") ","
        NODE ("out", "show"), "['in', 'd'], ['d', 'f'], ['f', 'out']"),
        "f.if:unknown-value"},
  {"unknown-value-id", FLOW (SRC "," NODE ("d", "detect") ","
        SET ("f", "filter", "'if': [{'f': 'id', 'op': '=', 'v': 3}]") ","
        NODE ("out", "show"), "['in', 'd'], ['d', 'f'], ['f', 'out']"),
        "f.if:unknown-value"},
  {"unknown-value-later", FLOW (SRC "," NODE ("d", "detect") ","
        SET ("f", "filter", "'if': [{'f': 'label', 'op': '=', 'v': 'A'}]")
        "," NODE ("c", "classify") "," NODE ("out", "show"),
        "['in', 'd'], ['d', 'f'], ['f', 'c'], ['c', 'out']"),
        "f.if:unknown-value"},
  /* If is about images: the label of each thing is none */
  {"unknown-value-image", FLOW (SRC "," NODE ("d", "detect") ","
        NODE ("c", "classify") ","
        SET ("i", "if", "'if': [{'f': 'label', 'op': '=', 'v': 'A'}]") ","
        NODE ("out", "show"), "['in', 'd'], ['d', 'c'], ['c', 'i'], "
        "['i:yes', 'out']"), "i.if:unknown-value"},
  {"unknown-value-class", FLOW (SRC "," NODE ("d", "detect") ","
        SET ("i", "if", "'if': [{'f': 'zebra', 'op': '>=', 'v': 1}]") ","
        NODE ("out", "show"), "['in', 'd'], ['d', 'i'], ['i:yes', 'out']"),
        "i.if:unknown-value"},

  /* settings */
  {"unknown-setting", FLOW (SRC "," SET ("d", "detect", "'conf': 0.5") ","
        NODE ("out", "show"), "['in', 'd'], ['d', 'out']"),
        "d.conf:unknown-setting"},
  {"bad-number", FLOW (SRC "," SET ("d", "detect", "'s': 2, 'most': 1.5") ","
        NODE ("out", "show"), "['in', 'd'], ['d', 'out']"),
        "d.s:bad-setting d.most:bad-setting"},
  {"bad-pick", FLOW (SRC "," SET ("d", "detect", "'chip': 'tpu'") ","
        NODE ("out", "show"), "['in', 'd'], ['d', 'out']"),
        "d.chip:bad-setting"},
  {"bad-look", FLOW (SRC "," SET ("d", "detect", "'look': ['car', 'zebra']")
        "," NODE ("out", "show"), "['in', 'd'], ['d', 'out']"),
        "d.look:bad-setting"},
  {"bad-look-type", FLOW (SRC "," SET ("d", "detect", "'look': 'car'") ","
        NODE ("out", "show"), "['in', 'd'], ['d', 'out']"),
        "d.look:bad-setting"},
  {"bad-rule", FLOW (SRC "," SET ("f", "filter", "'if': [{'f': 'score'}]")
        "," NODE ("out", "show"), "['in', 'f'], ['f', 'out']"),
        "f.if:bad-setting"},
  {"bad-model-name", FLOW (SRC "," SET ("d", "detect", "'m': 'best'") ","
        NODE ("out", "show"), "['in', 'd'], ['d', 'out']"),
        "d.m:bad-setting"},
  {"bad-area", FLOW (SRC "," SET ("c", "crop", "'of': 'area'") ","
        NODE ("d", "detect") "," NODE ("out", "show"),
        "['in', 'c'], ['c', 'd'], ['d', 'out']"), "c.at:empty"},
  {"bad-on", FLOW (SRC "," NODE ("d", "detect") ","
        SET ("r", "readtext", "'on': 'in'") "," NODE ("out", "show"),
        "['in', 'd'], ['d', 'r'], ['r', 'out']"), "r.on:bad-setting"},
  {"no-file", FLOW (SET ("in", "source", "'v': ['nothing.mp4']") ","
        NODE ("out", "show"), "['in', 'out']"), "in.v:file-missing"},
  {"no-files", FLOW (SET ("in", "source", "'v': []") "," NODE ("out",
            "show"), "['in', 'out']"), "in.v:empty"},
  {"no-url", FLOW (SET ("in", "source", "'from': 'rtsp', 'url': ['me']") ","
        NODE ("out", "show"), "['in', 'out']"), "in.url:bad-setting"},
  {"camera-own-value", FLOW (SET ("in", "source", "'from': 'rtsp', 'url': "
            "['rtsp://a/b', {'url': 'rtsp://a/c', 'late': -1}]") ","
        NODE ("out", "show"), "['in', 'out']"), "in.url:bad-setting"},
  {"camera-own-unknown", FLOW (SET ("in", "source", "'from': 'rtsp', 'url': "
            "[{'url': 'rtsp://a/c', 'size': '4K'}]") ","
        NODE ("out", "show"), "['in', 'out']"), "in.url:bad-setting"},
  {"camera-no-address", FLOW (SET ("in", "source", "'from': 'rtsp', 'url': "
            "[{'net': 'tcp'}]") "," NODE ("out", "show"), "['in', 'out']"),
        "in.url:bad-setting"},
  {"file-own", FLOW (SET ("in", "source", "'v': [{'url': 'a.mp4'}]") ","
        NODE ("out", "show"), "['in', 'out']"), "in.v:bad-setting"},
  {"camera-as-file", FLOW (SET ("in", "source", "'v': ['rtsp://a/b']") ","
        NODE ("out", "show"), "['in', 'out']"), "in.v:bad-setting"},
  {"not-yet", FLOW (SET ("in", "source", "'from': 'cam'") ","
        NODE ("out", "show"), "['in', 'out']"),
        "in.from:not-yet"},
  {"not-yet-model", FLOW (SRC "," SET ("d", "detect", "'m': 'face'") ","
        NODE ("out", "show"), "['in', 'd'], ['d', 'out']"), "d.m:not-yet"},

  /* models */
  {"model-missing", FLOW (SRC "," SET ("d", "detect", "'m': 'yolo'") ","
        NODE ("out", "show"), "['in', 'd'], ['d', 'out']"),
        "d.m:model-missing"},
  {"model-missing-own", FLOW (SRC "," SET ("d", "detect", "'m': {'file': "
            "'x.mlpackage', 'kind': 'yolo'}") "," NODE ("out", "show"),
        "['in', 'd'], ['d', 'out']"), "d.m:file-missing"},
  {"model-kind", FLOW (SRC "," SET ("d", "detect", "'m': {'file': "
            "'fake.mlpackage'}") "," NODE ("out", "show"),
        "['in', 'd'], ['d', 'out']"), "d.m:model-kind"},
  {"model-kind-file", FLOW (SRC "," SET ("d", "detect", "'m': {'file': "
            "'clip.mp4', 'kind': 'detr'}") "," NODE ("out", "show"),
        "['in', 'd'], ['d', 'out']"), "d.m:model-kind"},
  {"model-own", FLOW (SRC "," SET ("d", "detect", "'m': {'file': "
            "'fake.mlpackage', 'kind': 'detr'}, 'look': ['anything']") ","
        NODE ("out", "show"), "['in', 'd'], ['d', 'out']"), ""},

  /* Crop */
  {"no-effect-crop", FLOW (SRC "," NODE ("d", "detect") ","
        NODE ("c", "crop") "," NODE ("out", "show"),
        "['in', 'd'], ['d', 'c'], ['c', 'out']"), "~c:no-effect"},
  {"no-effect", FLOW (SRC "," NODE ("d", "detect") "," NODE ("out", "show"),
        "['in', 'd'], ['in', 'out']"), "~d:no-effect"},
  {"crop-through-filter", FLOW (SRC "," NODE ("d", "detect") ","
        NODE ("c", "crop") "," NODE ("f", "filter") "," NODE ("k", "classify")
        "," NODE ("out", "show"), "['in', 'd'], ['d', 'c'], ['c', 'f'], "
        "['f', 'k'], ['k', 'out']"), ""},
  {"two-crops", FLOW (SRC "," NODE ("d", "detect") "," NODE ("c", "crop")
        "," NODE ("k", "classify") "," NODE ("out", "show"),
        "['in', 'd'], ['d', 'c'], ['c', 'k'], ['d', 'k'], ['k', 'out']"),
        "k:two-crops ~c:no-effect"},
  {"which-detect", FLOW (SRC "," NODE ("d", "detect") "," NODE ("a",
            "detect") "," NODE ("b", "detect") "," NODE ("r", "readtext") ","
        NODE ("out", "show"), "['in', 'd'], ['d', 'a'], ['d', 'b'], "
        "['a', 'r'], ['b', 'r'], ['r', 'out']"), "r.on:choose-one"},

  /* counting and saving */
  {"ok-cars", FLOW (SRC "," SET ("car", "detect", "'look': ['car']") ","
        NODE ("t", "track") "," NODE ("gate", "line") ","
        NODE ("yard", "zone") "," NODE ("n", "count") "," NODE ("cut", "crop")
        "," SET ("find", "detect", "'m': 'text'") "," NODE ("read",
            "readtext") "," SET ("best", "best", "'when': 'line'") ","
        SET ("csv", "save", "'file': 'plates.csv', 'pictures': 'thing'") ","
        NODE ("post", "send") "," NODE ("out", "show"),
        "['in', 'car'], ['car', 't'], ['t', 'gate'], ['gate', 'yard'], "
        "['yard', 'n'], ['gate', 'cut'], ['cut', 'find'], ['find', 'read'], "
        "['read', 'best'], ['best', 'csv'], ['best', 'post'], ['n', 'out']"),
        ""},
  {"ok-values", FLOW (SRC "," NODE ("d", "detect") "," NODE ("a", "zone") ","
        NODE ("n", "count") ","
        SET ("i", "if", "'if': [{'f': 'in Area 1', 'op': '>=', 'v': 1}, "
            "{'f': 'count car', 'op': '>=', 'v': 1}, "
            "{'f': 'count', 'op': '>=', 'v': 1}]") ","
        SET ("f", "filter", "'if': [{'f': 'Area 1', 'op': '=', 'v': "
            "'inside'}]") "," NODE ("out", "show"),
        "['in', 'd'], ['d', 'a'], ['a', 'n'], ['n', 'i'], ['i:yes', 'f'], "
        "['f', 'out']"), ""},
  {"ok-python", FLOW (SRC "," SET ("p", "python", "'gives': [{'name': 'big', "
            "'type': 'number'}]") ","
        SET ("f", "filter", "'if': [{'f': 'big', 'op': '=', 'v': 1}]") ","
        SET ("s", "save", "'file': 'a.jsonl'"),
        "['in', 'p'], ['p', 'f'], ['f', 's']"), ""},
  {"needs-id-line", FLOW (SRC "," NODE ("d", "detect") ","
        NODE ("l", "line") "," NODE ("out", "show"),
        "['in', 'd'], ['d', 'l'], ['l', 'out']"), "l:needs-id"},
  {"needs-id-count", FLOW (SRC "," NODE ("d", "detect") ","
        NODE ("now", "count") "," SET ("n", "count", "'over': 'min', "
            "'name': 'cars'") "," NODE ("out", "show"),
        "['in', 'd'], ['d', 'now'], ['now', 'n'], ['n', 'out']"),
        "n:needs-id"},
  {"unknown-value-by", FLOW (SRC "," NODE ("d", "detect") ","
        SET ("n", "count", "'by': 'label'") "," NODE ("out", "show"),
        "['in', 'd'], ['d', 'n'], ['n', 'out']"), "n.by:unknown-value"},
  {"unknown-value-count", FLOW (SRC "," NODE ("d", "detect") ","
        SET ("n", "count", "'by': 'all'") ","
        SET ("i", "if", "'if': [{'f': 'count car', 'op': '=', 'v': 1}]") ","
        NODE ("out", "show"), "['in', 'd'], ['d', 'n'], ['n', 'i'], "
        "['i:yes', 'out']"), "i.if:unknown-value"},
  {"unknown-value-what", FLOW (SRC "," NODE ("d", "detect") ","
        NODE ("t", "track") "," SET ("b", "best", "'what': 'plate'") ","
        NODE ("s", "save"), "['in', 'd'], ['d', 't'], ['t', 'b'], "
        "['b', 's']"), "b.what:unknown-value"},
  {"best-of-nothing", FLOW (SRC "," NODE ("d", "detect") ","
        NODE ("t", "track") "," NODE ("b", "best") "," NODE ("s", "save"),
        "['in', 'd'], ['d', 't'], ['t', 'b'], ['b', 's']"),
        "b.what:empty"},
  {"best-of-two", FLOW (SRC "," NODE ("d", "detect") ","
        NODE ("t", "track") "," NODE ("k", "classify") ","
        SET ("m", "classify", "'name': 'color'") "," NODE ("b", "best") ","
        NODE ("s", "save"), "['in', 'd'], ['d', 't'], ['t', 'k'], "
        "['t', 'm'], ['k', 'b'], ['m', 'b'], ['b', 's']"),
        "b.what:choose-one"},
  {"best-of-nearest", FLOW (SRC "," NODE ("d", "detect") ","
        NODE ("t", "track") "," NODE ("k", "classify") ","
        SET ("m", "classify", "'name': 'color'") "," NODE ("b", "best") ","
        NODE ("s", "save"), "['in', 'd'], ['d', 't'], ['t', 'k'], "
        "['k', 'm'], ['m', 'b'], ['b', 's']"), ""},
  {"name-twice-zone", FLOW (SRC "," NODE ("d", "detect") ","
        NODE ("a", "zone") "," NODE ("b", "zone") "," NODE ("out", "show"),
        "['in', 'd'], ['d', 'a'], ['a', 'b'], ['b', 'out']"),
        "b.name:name-twice"},
  /* "count 2" would be the count of things called "2" */
  {"name-twice-count", FLOW (SRC "," NODE ("d", "detect") ","
        NODE ("a", "count") "," NODE ("b", "count") "," NODE ("out", "show"),
        "['in', 'd'], ['d', 'a'], ['a', 'b'], ['b', 'out']"),
        "b.name:name-twice"},
  {"name-twice-python", FLOW (SRC "," SET ("p", "python", "'gives': "
            "[{'name': 'box', 'type': 'number'}]") "," NODE ("out", "show"),
        "['in', 'p'], ['p', 'out']"), "p.gives:name-twice"},
  {"name-dot", FLOW (SRC "," NODE ("d", "detect") ","
        SET ("a", "zone", "'name': '.a'") "," NODE ("out", "show"),
        "['in', 'd'], ['d', 'a'], ['a', 'out']"), "a.name:bad-setting"},
  {"hidden-settings", FLOW (SRC "," SET ("s", "save", "'columns': ['a'], "
            "'dry': true"), "['in', 's']"),
        "s.columns:unknown-setting s.dry:unknown-setting"},
  {"same-file", FLOW (SRC "," SET ("a", "save", "'file': 'x.csv'") ","
        SET ("b", "save", "'file': './y/../x.csv'") ","
        SET ("c", "save", "'file': 'z.csv'"),
        "['in', 'a'], ['in', 'b'], ['in', 'c']"), "b.file:bad-setting"},
  {"bad-file", FLOW (SRC "," SET ("a", "save", "'file': 'x.xls'"),
        "['in', 'a']"), "a.file:bad-setting"},
  {"bad-address", FLOW (SRC "," SET ("a", "send", "'to': 'me@x.com'"),
        "['in', 'a']"), "a.to:bad-setting"},
  {"bad-line", FLOW (SRC "," NODE ("d", "detect") "," NODE ("t", "track") ","
        SET ("l", "line", "'at': {'*': [[0, 0]]}") "," NODE ("out", "show"),
        "['in', 'd'], ['d', 't'], ['t', 'l'], ['l', 'out']"),
        "l.at:bad-setting"},
  {"no-folder", FLOW (SRC "," SET ("s", "save", "'file': 'no/x.csv'"),
        "['in', 's']"), "s.file:folder-missing"},
  {"no-right", FLOW (SRC "," SET ("s", "save", "'file': '/x.csv'"),
        "['in', 's']"), "s.file:cannot-write"},
  {"no-labels", FLOW (SRC "," SET ("d", "detect", "'m': {'file': "
            "'fake.mlpackage', 'kind': 'yolo', 'labels': 'no.txt'}") ","
        NODE ("out", "show"), "['in', 'd'], ['d', 'out']"),
        "d.m:file-missing"},

  /* switched off */
  {"off", FLOW (SRC "," NODE ("d", "detect") "," OFF ("f", "filter",
            "'if': 7") "," NODE ("t", "track") "," NODE ("out", "show"),
        "['in', 'd'], ['d', 'f'], ['f', 't'], ['t', 'out']"), ""},
  {"off-if", FLOW (SRC "," NODE ("d", "detect") "," OFF ("i", "if", "")
        "," NODE ("t", "track") "," NODE ("out", "show"), "['in', 'd'], "
        "['d', 'i'], ['i:yes', 't'], ['i:no', 'out'], ['t', 'out']"), ""},
  {"off-detect", FLOW (SRC "," OFF ("d", "detect", "") ","
        NODE ("t", "track") "," NODE ("out", "show"),
        "['in', 'd'], ['d', 't'], ['t', 'out']"), "t:needs-things"},
  {"off-source", FLOW (OFF ("in", "source", "") "," NODE ("out", "show"),
        "['in', 'out']"), "in:no-source"},
  {"off-show", FLOW (SRC "," NODE ("d", "detect") "," OFF ("out", "show",
            ""), "['in', 'd'], ['d', 'out']"), "~d:no-effect"},
};

/* What a program can do about the first issue. */
static const struct {
  const gchar *name, *json, *fix;
} fixes[] = {
  {"source", FLOW (NODE ("out", "show"), ""),
        "{'do':'add','type':'source'}"},
  {"detect", FLOW (SRC "," NODE ("t", "track") "," NODE ("out", "show"),
        "['in', 't'], ['t', 'out']"),
        "{'do':'add','type':'detect','before':'t'}"},
  {"switch-on", FLOW (SRC "," OFF ("d", "detect", "") "," NODE ("t",
            "track") "," NODE ("out", "show"),
        "['in', 'd'], ['d', 't'], ['t', 'out']"), "{'do':'on','node':'d'}"},
  {"look", FLOW (SRC "," SET ("d", "detect", "'look': ['dgo', 'car']")
        "," NODE ("out", "show"), "['in', 'd'], ['d', 'out']"),
        "{'do':'value','setting':'look','say':'dog',"
        "'value':['dog','car']}"},
  {"number", FLOW (SRC "," SET ("d", "detect", "'s': 7") ","
        NODE ("out", "show"), "['in', 'd'], ['d', 'out']"),
        "{'do':'value','setting':'s','say':'1','value':1}"},
  {"no-setting", FLOW (SRC "," SET ("d", "detect", "'colour': 7") ","
        NODE ("out", "show"), "['in', 'd'], ['d', 'out']"),
        "{'do':'value','setting':'colour','value':null}"},
  {"value", FLOW (SRC "," NODE ("d", "detect") "," NODE ("r", "readtext")
        "," SET ("f", "filter", "'if': [{'f': 'txt', 'op': '=', 'v': 'A'}]")
        "," NODE ("out", "show"),
        "['in', 'd'], ['d', 'r'], ['r', 'f'], ['f', 'out']"),
        "{'do':'value','setting':'if','say':'text',"
        "'value':[{'f':'text','op':'=','v':'A'}]}"},
  {"name", FLOW (SRC "," NODE ("d", "detect") "," NODE ("a", "zone") ","
        NODE ("b", "zone") "," NODE ("out", "show"),
        "['in', 'd'], ['d', 'a'], ['a', 'b'], ['b', 'out']"),
        "{'do':'value','setting':'name','say':'Area 1 2',"
        "'value':'Area 1 2'}"},
  {"file", FLOW (SET ("in", "source", "'v': ['nothing.mp4']") ","
        NODE ("out", "show"), "['in', 'out']"),
        "{'do':'file','setting':'v','old':'nothing.mp4'}"},
  {"same-file", FLOW (SRC "," SET ("a", "save", "'file': 'x.csv'") ","
        SET ("b", "save", "'file': 'x.csv'"), "['in', 'a'], ['in', 'b']"),
        "{'do':'value','setting':'file','say':'x_2.csv','value':'x_2.csv'}"},
  /* a second Track would be one too many */
  {"other-track", FLOW (SRC "," NODE ("d", "detect") "," NODE ("t", "track")
        "," NODE ("l", "line") "," NODE ("out", "show"), "['in', 'd'], "
        "['d', 't'], ['d', 'l'], ['t', 'out'], ['l', 'out']"),
        "{'do':'wire','from':'t','to':'l'}"},
  {"choose", FLOW (SRC "," NODE ("d", "detect") "," NODE ("a", "detect")
        "," NODE ("b", "detect") "," NODE ("r", "readtext") ","
        NODE ("out", "show"), "['in', 'd'], ['d', 'a'], ['d', 'b'], "
        "['a', 'r'], ['b', 'r'], ['r', 'out']"),
        "{'do':'value','setting':'on','say':'a','value':'a'}"},
  {"loop", FLOW (SRC "," NODE ("a", "filter") "," NODE ("b", "filter") ","
        NODE ("out", "show"),
        "['in', 'a'], ['a', 'b'], ['b', 'a'], ['b', 'out']"),
        "{'do':'remove','wire':['b','a']}"},
  {"bad-wire", FLOW (SRC "," NODE ("out", "show"),
        "['in', 'out'], ['in', 'x']"), "{'do':'remove','wire':['in','x']}"},
  {"input", FLOW (SRC "," NODE ("d", "detect") "," NODE ("out", "show"),
        "['d', 'out']"), "{'do':'wire','from':'in','to':'d'}"},
  {"effect", FLOW (SRC "," NODE ("i", "if") "," NODE ("out", "show"),
        "['in', 'i'], ['in', 'out']"),
        "{'do':'wire','from':'i:yes','to':'out'}"},
  {"two-shows", FLOW (SRC "," NODE ("a", "show") "," NODE ("b", "show"),
        "['in', 'a'], ['in', 'b']"), "{'do':'remove','node':'b'}"},
  {"model", FLOW (SRC "," SET ("d", "detect", "'m': 'gone'") ","
        NODE ("out", "show"), "['in', 'd'], ['d', 'out']"), NULL},
};

static void
test_fix (gconstpointer data)
{
  guint i = GPOINTER_TO_UINT (data);
  MLFlow *flow = flow_new ("%s", fixes[i].json);
  GPtrArray *issues = ml_flow_check (flow);
  MLFlowIssue *first;
  JsonNode *want, *is;

  g_assert_cmpuint (issues->len, >, 0);
  first = g_ptr_array_index (issues, 0);
  g_test_message ("%s: %s, %s", first->code, first->text, first->fix);
  /* which video it is about, if it is about one */
  g_assert_cmpint (first->source, ==,
      g_str_equal (first->code, "file-missing") ? 0 : -1);
  g_assert_nonnull (first->fix);
  is = json_from_string (first->fix, NULL);
  g_assert_nonnull (is);
  if (fixes[i].fix) {
    want = json_from_string (fixes[i].fix, NULL);
    g_assert_nonnull (want);
    g_assert_true (json_node_equal (is, want));
    json_node_unref (want);
  }
  json_node_unref (is);
  g_ptr_array_unref (issues);
  ml_flow_free (flow);
}

/* A model that is not next to our config files: the guide says how to get it,
 * and it is found in the directories of MLSTREAM_MODEL_PATH. */
static void
test_model_path (void)
{
  const gchar *old = g_getenv ("MLSTREAM_MODEL_PATH");
  gchar *keep = g_strdup (old), *dir = g_build_filename (tmp, "a b", NULL);
  gchar *file = g_build_filename (dir, "gone.mlpackage", NULL);
  gchar *names = g_build_filename (dir, "gone.txt", NULL), *list, *text;
  MLFlow *flow = flow_new ("%s", FLOW (SRC "," SET ("d", "detect",
              "'m': 'yolo', 'look': ['bird']") "," NODE ("out", "show"),
          "['in', 'd'], ['d', 'out']"));
  GPtrArray *issues = ml_flow_check (flow);
  MLFlowIssue *x = g_ptr_array_index (issues, 0);

  g_assert_cmpstr (x->code, ==, "model-missing");
  g_assert_nonnull (strstr (x->text, "gone.mlpackage"));
  g_assert_nonnull (strstr (x->fix, "\"about\":\"models\""));
  g_assert_nonnull (strstr (x->fix, "tools/export_yolo.sh\""));
  g_ptr_array_unref (issues);

  g_assert_cmpint (g_mkdir (dir, 0700), ==, 0);
  g_assert_true (g_file_set_contents (file, "x", -1, NULL));
  g_assert_true (g_file_set_contents (names, "fish\nbird\n", -1, NULL));
  list = g_strconcat ("/nowhere:", dir, NULL);
  g_setenv ("MLSTREAM_MODEL_PATH", list, TRUE);
  issues = ml_flow_check (flow);
  g_assert_cmpuint (issues->len, ==, 0);
  g_ptr_array_unref (issues);
  text = ml_flow_describe (flow, NULL);
  g_assert_nonnull (strstr (text, file));
  g_assert_nonnull (strstr (text, names));
  g_free (text);
  ml_flow_free (flow);

  if (keep)
    g_setenv ("MLSTREAM_MODEL_PATH", keep, TRUE);
  else
    g_unsetenv ("MLSTREAM_MODEL_PATH");
  g_unlink (file);
  g_unlink (names);
  g_rmdir (dir);
  g_free (list);
  g_free (names);
  g_free (file);
  g_free (dir);
  g_free (keep);
}

/* ---- what there is to choose from -------------------------------------------- */

static gchar *
names_in (JsonObject *about, const gchar *node, const gchar *what)
{
  JsonArray *a = json_object_get_array_member
      (json_object_get_object_member (about, node), what);
  GString *s = g_string_new (NULL);

  for (guint i = 0; i < json_array_get_length (a); i++) {
    JsonNode *n = json_array_get_element (a, i);
    g_string_append_printf (s, "%s%s", i ? "," : "", JSON_NODE_HOLDS_OBJECT
        (n) ? json_object_get_string_member (json_node_get_object (n),
            "name") : json_node_get_string (n));
  }
  return g_string_free (s, FALSE);
}

#define NAMES(node, what, list) G_STMT_START { \
    gchar *names = names_in (about, node, what); \
    g_assert_cmpstr (names, ==, list); \
    g_free (names); \
  } G_STMT_END

static void
test_about (void)
{
  /* with an error: there is no Save, and a wrong value */
  MLFlow *flow = flow_new (FLOW (SRC ","
          SET ("d", "detect", "'look': ['car']") "," NODE ("t", "track") ","
          NODE ("r", "readtext") ","
          SET ("f", "filter", "'if': [{'f': 'x', 'op': '=', 'v': 1}]") ","
          NODE ("i", "if") "," NODE ("out", "show"),
          "['in', 'd'], ['d', 't'], ['t', 'r'], ['r', 'f'], ['f', 'i'], "
          "['i:yes', 'out']"));
  gchar *text = ml_flow_about (flow);
  JsonNode *n = json_from_string (text, NULL);
  JsonObject *about, *things;

  g_test_message ("%s", text);
  g_assert_nonnull (n);
  about = json_node_get_object (n);
  NAMES ("in", "values", "");
  NAMES ("in", "after", "");
  NAMES ("d", "before", "");
  NAMES ("d", "after", "things");
  NAMES ("t", "values", "name,score,x,y,width,height");
  NAMES ("r", "after", "things,id,text");
  NAMES ("r", "gives", "text,text score");
  NAMES ("f", "before", "things,id,text");
  NAMES ("i", "values", "things");
  things = json_array_get_object_element (json_object_get_array_member
      (json_object_get_object_member (about, "f"), "things"), 0);
  g_assert_cmpstr (json_object_get_string_member (things, "from"), ==, "d");
  g_assert_cmpstr (json_array_get_string_element
      (json_object_get_array_member (things, "names"), 0), ==, "car");
  g_assert_cmpuint (json_array_get_length (json_object_get_array_member
          (json_object_get_object_member (about, "d"), "labels")), ==, 2);
  json_node_unref (n);
  g_free (text);
  ml_flow_free (flow);

  flow = flow_new (FLOW (SRC "," NODE ("d", "detect") "," NODE ("t", "track")
          "," NODE ("l", "line") "," NODE ("f", "filter"),
          "['in', 'd'], ['d', 't'], ['t', 'l'], ['l', 'f']"));
  text = ml_flow_about (flow);
  g_assert_nonnull (strstr (text, "\"left side\""));
  g_assert_nonnull (strstr (text, "\"words\""));
  g_free (text);
  ml_flow_free (flow);
}

static void
test_check (gconstpointer data)
{
  guint i = GPOINTER_TO_UINT (data);
  MLFlow *flow = flow_new ("%s", checks[i].json);
  gchar *issues = issues_of (flow);

  g_assert_cmpstr (issues, ==, checks[i].issues);
  g_free (issues);
  ml_flow_free (flow);
}

static void
test_too_big (void)
{
  GString *nodes = g_string_new (SRC), *wires = g_string_new (NULL);
  MLFlow *flow;
  gchar *issues;

  for (guint n = 63; n <= 64; n++) {    /* Source has a port, too */
    g_string_assign (nodes, SRC);
    g_string_truncate (wires, 0);
    for (guint i = 0; i < n; i++) {
      g_string_append_printf (nodes, ",{'id': 'f%u', 'type': 'filter'}", i);
      if (i)
        g_string_append_printf (wires, "['f%u', 'f%u'],", i - 1, i);
    }
    g_string_append (wires, "['in', 'f0']");
    flow = flow_new (FLOW ("%s", "%s"), nodes->str, wires->str);
    issues = issues_of (flow);
    if (n == 63)
      g_assert_false (g_str_has_prefix (issues, ":too-big"));
    else
      g_assert_true (g_str_has_prefix (issues, ":too-big"));
    g_free (issues);
    ml_flow_free (flow);
  }
  g_string_free (nodes, TRUE);
  g_string_free (wires, TRUE);
}

/* ---- the pipeline ----------------------------------------------------------- */

static gchar *
describe (MLFlow *flow)
{
  GError *err = NULL;
  gchar *text;

  ml_flow_set_show (flow, ML_FLOW_SHOW_PICTURES, NULL);
  text = ml_flow_describe (flow, &err);

  g_assert_no_error (err);
  return text;
}

#define HAS(text, part) \
  G_STMT_START { \
    if (!strstr (text, part)) \
      g_error ("no %s in %s", part, text); \
  } G_STMT_END

static void
test_describe (void)
{
  MLFlow *flow = flow_new (FLOW (SRC "," NODE ("car", "detect") ","
          NODE ("t", "track") "," SET ("cut", "crop", "'pad': 5") ","
          SET ("find", "detect", "'m': 'text', 'on': 1") ","
          NODE ("out", "show"), "['in', 'car'], ['car', 't'], ['t', 'cut'], "
          "['cut', 'find'], ['find', 'out'], ['t', 'out']"));
  GError *err = NULL;
  gchar *text;

  g_assert_null (ml_flow_describe (flow, &err));        /* find.on */
  g_assert_error (err, ML_FLOW_ERROR, ML_FLOW_ERROR_CHECK);
  g_clear_error (&err);
  ml_flow_free (flow);

  flow = flow_new (FLOW (SRC "," NODE ("car", "detect") ","
          NODE ("t", "track") "," SET ("cut", "crop", "'pad': 5") ","
          SET ("find", "detect", "'m': 'text'") ","
          NODE ("out", "show"), "['in', 'car'], ['car', 't'], ['t', 'cut'], "
          "['cut', 'find'], ['find', 'out'], ['t', 'out']"));
  text = describe (flow);
  HAS (text, "mlstreammux name=in-MUX batch-size=1 width=1920 height=1080 "
      "enable-padding=true ! capsfilter name=in-FORMAT caps=");
  HAS (text, "format=NV12\" ! mlnode name=in-BEGIN type=begin out-port=0");
  HAS (text, "mlinfer name=car mark-threshold=0.5 interval=0 ");
  HAS (text, "\\\"threshold\\\":0.1,");     /* the rest is for Track */
  HAS (text, "class-agnostic=true in-marks=2 out-port=2");
  /* in the crops of each car: 1 image of 5, under the things of car */
  HAS (text, "mlinfer name=find interval=4 ");
  HAS (text, "\\\"operate-on-gie-id\\\":-1");
  HAS (text, "\\\"unique-id\\\":3");
  HAS (text, "crop-pad=5 in-marks=4 out-port=3");
  HAS (text, "mlosd name=out ");
  HAS (text, "upstream=15 in-marks=12");
  g_free (text);
  ml_flow_free (flow);

  /* a Filter between: Track gets what it lets through, no more. Two boxes for
   * one thing: they are two things */
  flow = flow_new (FLOW (SRC "," SET ("car", "detect", "'twin': 'both'") ","
          SET ("f", "filter", "'if': [{'f': 'width', 'op': '>=', 'v': 9}]") ","
          NODE ("t", "track") "," NODE ("cut", "crop") ","
          SET ("find", "detect", "'m': 'plate'") "," NODE ("out", "show"),
          "['in', 'car'], ['car', 'f'], ['f', 't'], ['t', 'cut'], "
          "['cut', 'find'], ['find', 'out']"));
  text = describe (flow);
  g_assert_null (strstr (text, "mark-threshold"));
  g_assert_null (strstr (text, "class-agnostic=true"));
  HAS (text, "/plate.ini");
  g_free (text);
  ml_flow_free (flow);

  /* what the flow fills in; "text" is what the nearest model says; Show sees
   * what Best says without a wire */
  flow = flow_new (FLOW (SRC "," NODE ("car", "detect") ","
          SET ("t", "track", "'age': 45") "," NODE ("n", "count") ","
          NODE ("cut", "crop") "," SET ("find", "detect", "'m': 'text'") ","
          NODE ("read", "readtext") "," NODE ("best", "best") ","
          SET ("s", "save", "'file': 'a.csv'") "," NODE ("p", "python") ","
          NODE ("out", "show"), "['in', 'car'], ['car', 't'], ['t', 'n'], "
          "['n', 'cut'], ['cut', 'find'], ['find', 'read'], "
          "['read', 'best'], ['best', 's'], ['s', 'p'], ['read', 'out']"));
  text = describe (flow);
  HAS (text, "\\\"what\\\":\\\"text\\\",\\\"age\\\":45");
  HAS (text, "\\\"columns\\\":[\\\"count\\\",\\\"text\\\",\\\"text score\\\",");
  HAS (text, "\\\"groups\\\":[\\\"count\\\"]");
  HAS (text, "/a.csv\\\"");
  HAS (text, "\\\"folder\\\":\\\"/");
  g_free (text);
  ml_flow_free (flow);

  /* cameras: old pictures go */
  flow = flow_new (FLOW (SET ("in", "source", "'from': 'rtsp', 'url': "
              "['rtsp://10.0.0.1/a'], 'net': 'tcp', 'late': 100, 'size': "
              "'720p'") "," NODE ("out", "show"), "['in', 'out']"));
  text = describe (flow);
  HAS (text, "rtsp-protocols=tcp latency=100 reconnect-interval=5 ! queue "
      "leaky=downstream max-size-buffers=2");
  HAS (text, "width=1280 height=720");
  g_free (text);
  ml_flow_free (flow);

  /* a connection of its own; the rest as in the node */
  flow = flow_new (FLOW (SET ("in", "source", "'from': 'rtsp', 'late': 300, "
              "'net': 'udp', 'url': ['rtsp://10.0.0.1/a', {'url': "
              "'rtsp://me@10.0.0.2/b', 'net': 'tcp', 'late': 1000}, {'url': "
              "'rtsp://10.0.0.3/c', 'net': 'auto', 'again': 60}]") ","
          NODE ("out", "show"), "['in', 'out']"));
  ml_flow_set_password (flow, "10.0.0.2", "geheim");
  text = describe (flow);
  HAS (text, "uri=rtsp://10.0.0.1/a rtsp-protocols=udp latency=300 "
      "reconnect-interval=5 ");
  HAS (text, "rtsp-protocols=tcp latency=1000 reconnect-interval=5 ");
  HAS (text, "uri=rtsp://10.0.0.3/c latency=300 reconnect-interval=60 ");
  g_assert_null (strstr (text, "geheim"));
  g_assert_null (strstr (text, "uri=\"rtsp://me@10.0.0.2/b\""));
  g_free (text);
  ml_flow_free (flow);
}

static void
test_passwords (void)
{
  MLFlow *flow = flow_new (FLOW (SET ("in", "source", "'from': 'rtsp', "
              "'url': ['rtsp://me:secret@10.0.0.1/a', "
              "'rtsp://me@10.0.0.2:554/b', 'rtsp://10.0.0.3/c']") ","
          NODE ("out", "show"), "['in', 'out']"));
  gchar *text;

  text = describe (flow);
  g_assert_null (strstr (text, "secret"));
  HAS (text, "uri=\"rtsp://me@10.0.0.2:554/b\"");   /* there is none */
  g_free (text);
  ml_flow_set_password (flow, "10.0.0.2", "p@ss/word");
  text = describe (flow);
  g_assert_null (strstr (text, "p@ss"));
  g_assert_null (strstr (text, "p%40ss"));
  g_assert_null (strstr (text, "uri=\"rtsp://me@10.0.0.2:554/b\""));
  HAS (text, "uri=rtsp://10.0.0.3/c");
  g_free (text);
  ml_flow_set_password (flow, "10.0.0.2", NULL);
  /* for one name only */
  ml_flow_set_password (flow, "you@10.0.0.2", "other");
  text = describe (flow);
  HAS (text, "uri=\"rtsp://me@10.0.0.2:554/b\"");
  g_free (text);
  ml_flow_set_password (flow, "me@10.0.0.2", "p@ss/word");
  text = describe (flow);
  g_assert_null (strstr (text, "uri=\"rtsp://me@10.0.0.2:554/b\""));
  g_free (text);
  ml_flow_set_password (flow, "me@10.0.0.2", NULL);
  /* a name as people write it */
  ml_flow_set_password (flow, "a b@10.0.0.4", "pw");
  ml_flow_set (flow, "in", "{\"url\": [\"rtsp://a%20b@10.0.0.4/x\"]}", NULL);
  text = describe (flow);
  g_assert_null (strstr (text, "uri=\"rtsp://a%20b@10.0.0.4/x\""));
  g_free (text);
  ml_flow_set (flow, "in", "{\"url\": [\"rtsp://me@10.0.0.2:554/b\"]}", NULL);
  g_setenv ("MLSTREAM_PASSWORD_10_0_0_2", "abc", TRUE);
  text = describe (flow);
  g_assert_null (strstr (text, "uri=\"rtsp://me@10.0.0.2:554/b\""));
  g_unsetenv ("MLSTREAM_PASSWORD_10_0_0_2");
  g_free (text);
  ml_flow_free (flow);
}

/* The settings that the nodes really take are those in the catalog. */
/* What the catalog offers is not refused, unless it says so. */
static void
check_options (const gchar *type, const gchar *key, JsonObject *s,
    const gchar *list, const gchar *format)
{
  JsonArray *a = json_object_has_member (s, list) ?
      json_object_get_array_member (s, list) : NULL;

  for (guint i = 0; a && i < json_array_get_length (a); i++) {
    JsonObject *o = json_array_get_object_element (a, i);
    gchar **parts = g_strsplit (format, "%s", 2);
    gchar *value = g_strjoinv (json_object_get_string_member (o, "value"),
        parts);
    MLFlow *flow = flow_new ("{'version': 1, 'nodes': [{'id': 'x', 'type': "
        "'%s', 'set': {'%s': %s}}]}", type, key, value);
    gchar *issues = issues_of (flow);
    const gchar *code = json_object_get_boolean_member (o, "ready") ?
        "bad-setting" : "not-yet";
    gchar *bad = g_strdup_printf ("x.%s:%s", key, code);

    g_assert_cmpstr (json_object_get_string_member (o, "label"), !=, "");
    if (!strstr (issues, bad) == !json_object_get_boolean_member (o, "ready"))
      g_error ("%s.%s = %s: %s", type, key, value, issues);
    g_free (bad);
    g_free (issues);
    ml_flow_free (flow);
    g_free (value);
    g_strfreev (parts);
  }
}

static void
test_catalog (void)
{
  gchar *text = ml_flow_catalog ();
  JsonNode *root = json_from_string (text, NULL);
  JsonArray *nodes;
  guint ready = 0, later = 0;

  g_assert_nonnull (root);
  nodes = json_object_get_array_member (json_node_get_object (root), "nodes");
  for (guint i = 0; i < json_array_get_length (nodes); i++) {
    JsonObject *n = json_array_get_object_element (nodes, i);
    JsonArray *settings = json_object_get_array_member (n, "settings");
    const gchar *type = json_object_get_string_member (n, "type");

    g_assert_cmpstr (type, !=, "begin");
    if (!json_object_get_boolean_member (n, "ready")) {
      later++;
      continue;
    }
    ready++;
    for (guint k = 0; k < json_array_get_length (settings); k++) {
      JsonObject *s = json_array_get_object_element (settings, k);
      JsonObject *set = json_object_new ();
      JsonNode *node = json_node_new (JSON_NODE_OBJECT);
      const gchar *key = json_object_get_string_member (s, "key");
      const gchar *kind = json_object_get_string_member (s, "type");
      gchar *json, *issues, *bad;
      MLFlow *flow;

      /* an application can show it */
      if (!(json_object_has_member (s, "editor") ||
          g_str_equal (kind, "pick") || g_str_equal (kind, "number") ||
          g_str_equal (kind, "on") || g_str_equal (key, "to") ||
              g_str_equal (type, "maker")))
        g_error ("no editor: %s.%s", type, key);
      /* its own default is allowed */
      json_object_set_member (set, key,
          json_node_copy (json_object_get_member (s, "default")));
      json_node_take_object (node, set);
      json = json_to_string (node, FALSE);
      flow = flow_new ("{'version': 1, 'nodes': [{'id': 'x', 'type': '%s', "
          "'set': %s}]}", type, json);
      issues = issues_of (flow);
      bad = g_strdup_printf ("x.%s:", key);
      if (strstr (issues, bad) && !g_str_equal (type, "source"))
        g_error ("%s: %s: %s", type, json, issues);
      g_free (bad);
      g_free (issues);
      g_free (json);
      ml_flow_free (flow);
      json_node_unref (node);
      check_options (type, key, s, "options", "'%s'");
      check_options (type, key, s, "kinds", "{'file': 'x', 'kind': '%s'}");
    }
  }
  g_assert_cmpuint (ready, >=, 16);
  g_assert_cmpuint (later, >=, 3);
  g_assert_null (strstr (text, "\"columns\""));        /* hidden */
  nodes = json_object_get_array_member (json_node_get_object (root),
      "issues");
  g_assert_cmpuint (json_array_get_length (nodes), >=, 40);
  for (guint i = 0; i < json_array_get_length (nodes); i++) {
    JsonObject *k = json_array_get_object_element (nodes, i);
    g_assert_cmpstr (json_object_get_string_member (k, "title"), !=, "");
    g_assert_cmpstr (json_object_get_string_member (k, "help"), !=, "");
  }
  nodes = json_object_get_array_member (json_node_get_object (root),
      "guides");
  g_assert_cmpuint (json_array_get_length (nodes), ==, 4);
  for (guint i = 0; i < json_array_get_length (nodes); i++) {
    JsonObject *k = json_array_get_object_element (nodes, i);
    JsonArray *steps = json_object_get_array_member (k, "steps");
    g_assert_cmpstr (json_object_get_string_member (k, "title"), !=, "");
    g_assert_cmpstr (json_object_get_string_member (k, "say"), !=, "");
    g_assert_cmpuint (json_array_get_length (steps), >, 0);
  }
  nodes = json_object_get_array_member (json_node_get_object (root), "nodes");
  for (guint i = 0; i < json_array_get_length (nodes); i++) {
    JsonObject *k = json_array_get_object_element (nodes, i);
    g_assert_cmpint (json_object_get_boolean_member (k, "shows"), ==,
        g_str_equal (json_object_get_string_member (k, "type"), "show"));
  }
  json_node_unref (root);
  g_free (text);
}

/* ---- running ---------------------------------------------------------------- */

typedef struct {
  GMutex lock;
  GCond cond;
  GPtrArray *rows;              /* JsonObject */
  GString *issues;
  guint pictures, stats, ended;
  gdouble delay;
  MLFlowEnd why;
  gchar *fix;                   /* of the last issue */
  gint source;
  GstElement *model;            /* the mlinfer of the pipeline, see below */
  guint frames;                 /* of a test */
  guint64 last_frame;
  gchar *did;                   /* the last one */
  guint dids;
} Log;

static void
on_rows (const gchar *node, const gchar *json, gpointer data)
{
  Log *log = data;
  JsonNode *n = json_from_string (json, NULL);

  g_assert_nonnull (n);
  g_assert_cmpstr (json_object_get_string_member (json_node_get_object (n),
          "node"), ==, node);
  g_mutex_lock (&log->lock);
  g_ptr_array_add (log->rows, json_node_dup_object (n));
  g_cond_broadcast (&log->cond);
  g_mutex_unlock (&log->lock);
  json_node_unref (n);
}

static void
on_picture (CVPixelBufferRef pb, gpointer data)
{
  Log *log = data;

  g_assert_cmpuint (CVPixelBufferGetWidth (pb), ==, 1280);
  g_mutex_lock (&log->lock);
  log->pictures++;
  g_mutex_unlock (&log->lock);
}

static void
on_stats (const gchar *json, gpointer data)
{
  Log *log = data;
  JsonNode *n = json_from_string (json, NULL);

  g_assert_nonnull (n);
  g_assert_true (json_object_has_member (json_node_get_object (n), "fps"));
  g_assert_true (json_object_has_member (json_node_get_object (n), "ms"));
  g_mutex_lock (&log->lock);
  log->delay = json_object_get_double_member_with_default
      (json_node_get_object (n), "delay", -1);
  log->stats++;
  g_mutex_unlock (&log->lock);
  json_node_unref (n);
}

static void
on_issue (const MLFlowIssue *x, gpointer data)
{
  Log *log = data;

  g_test_message ("%s: %s", x->code, x->text);
  g_mutex_lock (&log->lock);
  g_string_append_printf (log->issues, "%s%s:%s", log->issues->len ? " " : "",
      x->node ? x->node : "", x->code);
  g_free (log->fix);
  log->fix = g_strdup (x->fix);
  log->source = x->source;
  g_cond_broadcast (&log->cond);
  g_mutex_unlock (&log->lock);
}

static void
on_frame (const MLFlowPicture *about, CVPixelBufferRef pb, gpointer data)
{
  Log *log = data;

  g_assert_nonnull (CVPixelBufferGetIOSurface (pb));
  g_assert_cmpuint (about->width, ==, 320);
  g_assert_cmpuint (about->height, ==, 240);
  g_assert_cmpfloat_with_epsilon ((gdouble) CVPixelBufferGetWidth (pb) /
      CVPixelBufferGetHeight (pb), 4. / 3, 0.02);
  g_mutex_lock (&log->lock);
  /* before what is said about it */
  g_assert_cmpuint (log->rows->len, ==, log->frames);
  g_assert_true (!log->frames || about->image > log->last_frame);
  if (!log->frames)
    g_assert_cmpfloat_with_epsilon (about->video_time, 1.0, 0.002);
  log->last_frame = about->image;
  log->frames++;
  g_mutex_unlock (&log->lock);
}

static void
on_ended (MLFlowEnd why, gpointer data)
{
  Log *log = data;

  g_mutex_lock (&log->lock);
  log->why = why;
  log->ended++;
  g_cond_broadcast (&log->cond);
  g_mutex_unlock (&log->lock);
}

static void
on_did (const gchar *node, const gchar *json, gpointer data)
{
  Log *log = data;

  g_assert_cmpstr (node, ==, "s");
  g_mutex_lock (&log->lock);
  g_assert_cmpuint (log->ended, ==, 0);
  g_free (log->did);
  log->did = g_strdup (json);
  log->dids++;
  g_mutex_unlock (&log->lock);
}

static const MLFlowCallbacks callbacks = {
  on_rows, on_picture, on_stats, on_issue, on_ended, NULL, on_did
};
static const MLFlowCallbacks callbacks_frames = {
  on_rows, on_picture, on_stats, on_issue, on_ended, on_frame, on_did
};

static void
log_init (Log *log, MLFlow *flow)
{
  memset (log, 0, sizeof (*log));
  g_mutex_init (&log->lock);
  g_cond_init (&log->cond);
  log->rows = g_ptr_array_new_with_free_func ((GDestroyNotify)
      json_object_unref);
  log->issues = g_string_new (NULL);
  ml_flow_set_callbacks (flow, &callbacks, log);
}

static void
log_clear (Log *log)
{
  g_ptr_array_unref (log->rows);
  g_string_free (log->issues, TRUE);
  g_free (log->fix);
  g_free (log->did);
  g_mutex_clear (&log->lock);
  g_cond_clear (&log->cond);
}

/* Until it has ended, or there are this many rows. */
static void
wait_for (Log *log, guint rows)
{
  gint64 until = g_get_monotonic_time () + 20 * G_TIME_SPAN_SECOND;

  g_mutex_lock (&log->lock);
  while (!log->ended && (!rows || log->rows->len < rows))
    if (!g_cond_wait_until (&log->cond, &log->lock, until))
      g_error ("nothing happens (%u rows, issues: %s)", log->rows->len,
          log->issues->str);
  g_mutex_unlock (&log->lock);
}

static JsonObject *
row (Log *log, guint i)
{
  JsonObject *o;
  g_mutex_lock (&log->lock);
  g_assert_cmpuint (i, <, log->rows->len);
  o = g_ptr_array_index (log->rows, i);
  g_mutex_unlock (&log->lock);
  return o;
}

static void
start (MLFlow *flow)
{
  GError *err = NULL;
  ml_flow_start (flow, &err);
  g_assert_no_error (err);
}

static JsonObject *
first_out (JsonObject *o)
{
  return json_array_get_object_element (json_object_get_array_member (o,
          "out"), 0);
}

#define MAKER_FLOW(end) FLOW (SET ("in", "source", "'v': ['clip.mp4'], " \
        "'end': '" end "', 'size': '720p'") "," NODE ("m", "maker") "," \
    SET ("f", "filter", "'if': [{'f': 'size', 'op': '>=', 'v': 40}, " \
        "{'f': 'word', 'op': '=', 'v': 'say \\'a\\'\\n'}]") "," \
    SET ("i", "if", "'if': [{'f': 'number', 'op': '>=', 'v': 11}]") "," \
    NODE ("out", "show"), "['in', 'm'], ['m', 'f'], ['f', 'i'], " \
    "['i:yes', 'out']")

/* 60 images, start to end. */
static void
test_run (void)
{
  MLFlow *flow = flow_new (MAKER_FLOW ("stop"));
  Log log;
  JsonObject *o, *r;
  JsonArray *box;
  guint n[5] = { 0 }, yes = 0;

  log_init (&log, flow);
  ml_flow_watch (flow, "*");
  start (flow);
  wait_for (&log, 0);
  g_assert_false (ml_flow_is_running (flow));
  g_assert_cmpstr (log.issues->str, ==, "");
  g_assert_cmpint (log.why, ==, ML_FLOW_END_DONE);
  for (guint i = 0; i < log.rows->len; i++) {
    const gchar *id;
    o = row (&log, i);
    id = json_object_get_string_member (o, "node");
    n[0] += g_str_equal (id, "in");
    n[1] += g_str_equal (id, "m");
    n[2] += g_str_equal (id, "f");
    n[3] += g_str_equal (id, "i");
    n[4] += g_str_equal (id, "out");
    if (g_str_equal (id, "i"))
      yes += g_str_equal (json_object_get_string_member (o, "port"), "yes");
  }
  for (guint i = 0; i < 4; i++)
    g_assert_cmpuint (n[i], ==, 60);
  /* number 1 to 10 went the other way */
  g_assert_cmpuint (yes, ==, 50);
  g_assert_cmpuint (n[4], ==, 50);

  o = row (&log, 2);            /* f, image 0 */
  g_assert_cmpstr (json_object_get_string_member (o, "node"), ==, "f");
  g_assert_cmpint (json_object_get_int_member (o, "image"), ==, 0);
  g_assert_cmpfloat (json_object_get_double_member (o, "video_time"), ==, 0);
  g_assert_cmpint (json_object_get_int_member (json_object_get_object_member
          (o, "values"), "number"), ==, 1);
  r = first_out (o);
  g_assert_cmpstr (json_object_get_string_member (r, "name"), ==, "thing");
  g_assert_cmpint (json_object_get_int_member (r, "size"), ==, 50);
  g_assert_cmpstr (json_object_get_string_member (r, "word"), ==,
      "say \"a\"\n");
  g_assert_false (json_object_has_member (r, "id"));
  /* the clip is 320x240, shown in the middle of 1280x720 */
  box = json_object_get_array_member (r, "box");
  g_assert_cmpint (json_array_get_int_element (box, 1), ==, 7);
  g_assert_cmpint (json_array_get_int_element (box, 2), ==, 17);
  /* what m says is not there before m */
  o = row (&log, 0);
  g_assert_cmpstr (json_object_get_string_member (o, "node"), ==, "in");
  g_assert_cmpuint (json_object_get_size (json_object_get_object_member (o,
              "values")), ==, 0);
  ml_flow_free (flow);
  g_assert_cmpuint (log.ended, ==, 1);
  log_clear (&log);
}

/* After the end it plays again, and everything counts from the start. */
static void
test_loop (void)
{
  MLFlow *flow = flow_new (MAKER_FLOW ("loop"));
  GError *err = NULL;
  Log log;

  log_init (&log, flow);
  ml_flow_watch (flow, "m");
  start (flow);
  g_assert_false (ml_flow_start (flow, &err));  /* it runs already */
  g_assert_error (err, ML_FLOW_ERROR, ML_FLOW_ERROR_FAILED);
  g_clear_error (&err);
  wait_for (&log, 200);
  g_assert_true (ml_flow_is_running (flow));
  ml_flow_stop (flow);
  g_assert_false (ml_flow_is_running (flow));
  g_assert_cmpint (log.why, ==, ML_FLOW_END_STOPPED);
  g_assert_cmpstr (log.issues->str, ==, "");
  for (guint i = 0; i < 200; i++) {
    JsonObject *o = row (&log, i);
    g_assert_cmpint (json_object_get_int_member (o, "image"), ==, i % 60);
    g_assert_cmpint (json_object_get_int_member
        (json_object_get_object_member (o, "values"), "number"), ==,
        i % 60 + 1);
  }
  ml_flow_stop (flow);          /* again: nothing */

  /* and the same flow can start again */
  log.ended = 0;
  g_ptr_array_set_size (log.rows, 0);
  start (flow);
  g_assert_true (ml_flow_set (flow, "in", "{\"end\": \"stop\"}", &err));
  g_assert_no_error (err);
  wait_for (&log, 0);
  g_assert_cmpint (log.why, ==, ML_FLOW_END_DONE);
  ml_flow_free (flow);
  log_clear (&log);
}

/* The same images each time: 15 of half a second. */
static void
test_part (void)
{
  MLFlow *flow = flow_new (MAKER_FLOW ("loop"));
  GError *err = NULL;
  Log log;

  log_init (&log, flow);
  ml_flow_set_callbacks (flow, &callbacks_frames, &log);
  ml_flow_watch (flow, "m");
  for (guint k = 0; k < 3; k++) {
    log.ended = log.frames = 0;
    g_ptr_array_set_size (log.rows, 0);
    g_assert_true (ml_flow_test (flow, 0, 1, 1.5, &err));
    g_assert_no_error (err);
    wait_for (&log, 0);
    g_assert_cmpint (log.why, ==, ML_FLOW_END_DONE);
    g_assert_cmpuint (log.rows->len, ==, 15);
    g_assert_cmpuint (log.frames, ==, 15);
    g_assert_cmpfloat_with_epsilon (ml_flow_get_length (flow), 2.0, 0.05);
    g_assert_cmpfloat_with_epsilon (json_object_get_double_member (row (&log,
                0), "video_time"), 1.0, 0.002);
    g_assert_cmpint (json_object_get_int_member (json_object_get_object_member
            (row (&log, 0), "values"), "number"), ==, 1);
  }
  g_assert_cmpstr (log.issues->str, ==, "");

  g_assert_false (ml_flow_test (flow, 0, 50, 51, &err));
  g_assert_error (err, ML_FLOW_ERROR, ML_FLOW_ERROR_FAILED);
  g_clear_error (&err);
  g_assert_cmpstr (log.issues->str, ==, "in:test-range");
  g_assert_false (ml_flow_test (flow, 3, 0, 1, &err));  /* no such source */
  g_assert_nonnull (err);
  g_clear_error (&err);
  g_assert_false (ml_flow_test (flow, 0, 2, 1, &err));
  g_assert_nonnull (err);
  g_clear_error (&err);
  ml_flow_free (flow);
  log_clear (&log);
}

/* A video that is not there does not stop a test of another one. */
static void
test_part_of_two (void)
{
  MLFlow *flow = flow_new (FLOW (SET ("in", "source",
              "'v': ['gone.mp4', 'clip.mp4'], 'size': '720p'") ","
          NODE ("m", "maker") "," NODE ("out", "show"),
          "['in', 'm'], ['m', 'out']"));
  GPtrArray *issues = ml_flow_check (flow);
  const MLFlowIssue *issue = g_ptr_array_index (issues, 0);
  GError *err = NULL;
  Log log;

  g_assert_cmpuint (issues->len, ==, 1);
  g_assert_cmpstr (issue->code, ==, "file-missing");
  g_assert_cmpint (issue->source, ==, 0);
  g_ptr_array_unref (issues);

  log_init (&log, flow);
  ml_flow_watch (flow, "m");
  g_assert_false (ml_flow_test (flow, 0, 0, 1, &err));
  g_assert_nonnull (err);
  g_clear_error (&err);
  g_assert_cmpstr (log.issues->str, ==, "in:file-missing");
  g_string_truncate (log.issues, 0);
  g_assert_true (ml_flow_test (flow, 1, 0, 1, &err));
  g_assert_no_error (err);
  wait_for (&log, 0);
  g_assert_cmpuint (log.rows->len, ==, 30);
  g_assert_cmpint (json_object_get_int_member (row (&log, 0), "source"), ==,
      1);
  g_assert_cmpstr (log.issues->str, ==, "");
  ml_flow_free (flow);
  log_clear (&log);
}

/* Settings while it runs: at once, or after another start. */
static void
test_set (void)
{
  MLFlow *flow = flow_new (MAKER_FLOW ("loop"));
  GError *err = NULL;
  Log log;
  gint wide = 0;

  log_init (&log, flow);
  ml_flow_watch (flow, "f");
  start (flow);
  wait_for (&log, 5);
  g_assert_true (ml_flow_set (flow, "m", "{\"wide\": 80}", &err));
  g_assert_no_error (err);
  g_assert_false (ml_flow_needs_restart (flow));
  for (guint i = 5; i < 400 && wide != 80; i++) {
    wait_for (&log, i + 1);
    wide = (gint) json_object_get_int_member (first_out (row (&log, i)),
        "size");
  }
  g_assert_cmpint (wide, ==, 80);

  /* wrong ones change nothing */
  g_assert_false (ml_flow_set (flow, "m", "{\"wide\": 0}", &err));
  g_assert_error (err, ML_FLOW_ERROR, ML_FLOW_ERROR_CHECK);
  g_clear_error (&err);
  g_assert_false (ml_flow_set (flow, "m", "{\"name\": \"other\"}", &err));
  g_assert_error (err, ML_FLOW_ERROR, ML_FLOW_ERROR_CHECK);     /* f.if */
  g_clear_error (&err);
  g_assert_false (ml_flow_set (flow, "nobody", "{}", &err));
  g_assert_error (err, ML_FLOW_ERROR, ML_FLOW_ERROR_UNKNOWN_NODE);
  g_clear_error (&err);
  g_assert_false (ml_flow_set (flow, "m", "3", &err));
  g_assert_nonnull (err);
  g_clear_error (&err);
  g_assert_false (ml_flow_needs_restart (flow));

  g_assert_true (ml_flow_set (flow, "in", "{\"size\": \"1080p\"}", &err));
  g_assert_no_error (err);
  g_assert_true (ml_flow_needs_restart (flow));
  g_assert_true (ml_flow_is_running (flow));
  g_assert_true (ml_flow_set (flow, "in", "{\"size\": \"720p\"}", &err));
  g_assert_false (ml_flow_needs_restart (flow));
  /* null: back to the default, 1080p */
  g_assert_true (ml_flow_set (flow, "in", "{\"size\": null}", &err));
  g_assert_true (ml_flow_needs_restart (flow));
  ml_flow_stop (flow);
  g_assert_false (ml_flow_needs_restart (flow));
  g_assert_cmpstr (log.issues->str, ==, "");
  ml_flow_free (flow);
  log_clear (&log);
}

static void
test_pictures (void)
{
  MLFlow *flow = flow_new (MAKER_FLOW ("stop"));
  Log log;

  log_init (&log, flow);
  ml_flow_set_show (flow, ML_FLOW_SHOW_PICTURES, NULL);
  start (flow);
  wait_for (&log, 0);
  g_assert_cmpstr (log.issues->str, ==, "");
  g_assert_cmpuint (log.pictures, ==, 60);
  g_assert_cmpuint (log.stats, >=, 1);  /* two seconds, as in the video */
  g_assert_cmpuint (log.rows->len, ==, 0);      /* nobody asked */
  ml_flow_free (flow);
  log_clear (&log);
}

/* 8 cameras, 240 images a second, and a node that can do 25: the oldest go,
 * so that the pictures are never old. */
static void
test_cameras (void)
{
  const gchar *exe = g_getenv ("RTSP_TEST_SERVER");
  gchar *argv[] = { (gchar *) exe, "--port", "8597", "test", "test", "test",
    "test", "test", "test", "test", "test", NULL
  };
  GPid pid;
  MLFlow *flow;
  Log log;
  GString *urls = g_string_new (NULL);

  if (!exe || !g_spawn_async (NULL, argv, NULL, G_SPAWN_STDOUT_TO_DEV_NULL |
          G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &pid, NULL)) {
    g_test_skip ("needs RTSP_TEST_SERVER");
    g_string_free (urls, TRUE);
    return;
  }
  g_usleep (2 * G_USEC_PER_SEC);
  for (guint i = 0; i < 8; i++)
    g_string_append_printf (urls, "%s'rtsp://127.0.0.1:8597/cam%u'", i ? ","
        : "", i);
  flow = flow_new (FLOW (SET ("in", "source", "'from': 'rtsp', 'url': [%s]")
          "," NODE ("s", "slow") "," NODE ("out", "show"),
          "['in', 's'], ['s', 'out']"), urls->str);
  log_init (&log, flow);
  ml_flow_watch (flow, "s");
  start (flow);
  for (guint i = 0; i < 14; i++) {
    g_usleep (G_USEC_PER_SEC);
    g_mutex_lock (&log.lock);
    if (i == 6 || i == 13) {
      g_test_message ("%u images, delay %g s", log.rows->len, log.delay);
      g_assert_cmpfloat (log.delay, >=, 0);
      g_assert_cmpfloat (log.delay, <, 2);
      g_assert_cmpuint (log.rows->len, >, 0);
    }
    g_mutex_unlock (&log.lock);
  }
  ml_flow_stop (flow);
  g_assert_cmpint (log.why, ==, ML_FLOW_END_STOPPED);
  g_assert_cmpstr (log.issues->str, ==, "");

  /* a camera runs for as long as the test says */
  log.ended = 0;
  g_assert_true (ml_flow_test (flow, 5, 0, 2, NULL));
  g_ptr_array_set_size (log.rows, 0);
  wait_for (&log, 0);
  g_assert_cmpint (log.why, ==, ML_FLOW_END_DONE);
  g_assert_cmpint (json_object_get_int_member (row (&log, 0), "source"), ==,
      5);
  ml_flow_free (flow);
  log_clear (&log);
  g_string_free (urls, TRUE);
  kill (pid, SIGTERM);
  g_spawn_close_pid (pid);
}

/* ---- nodes that write, send and run code ------------------------------------- */

static gchar *
read_tmp (const gchar *name)
{
  gchar *path = g_build_filename (tmp, name, NULL), *text = NULL;
  g_file_get_contents (path, &text, NULL, NULL);
  g_free (path);
  return text;
}

static void
remove_tmp (const gchar *name)
{
  gchar *path = g_build_filename (tmp, name, NULL);
  g_remove (path);
  g_free (path);
}

static guint
count_lines (const gchar *text)
{
  guint n = 0;
  for (; text && *text; text++)
    n += *text == '\n';
  return n;
}

/* Runs to the end; what was said. */
static gchar *
run_to_end (MLFlow *flow, MLFlowEnd why)
{
  Log log;
  gchar *said;

  log_init (&log, flow);
  start (flow);
  wait_for (&log, 0);
  ml_flow_free (flow);          /* reports of the end come before this ends */
  g_assert_cmpint (log.why, ==, why);
  said = g_strdup (log.issues->str);
  log_clear (&log);
  return said;
}

#define SAVE_FLOW(end) FLOW (SET ("in", "source", "'v': ['clip.mp4'], " \
        "'end': '" end "', 'size': '720p'") "," NODE ("m", "maker") "," \
    SET ("s", "save", "'file': 'out.csv'"), "['in', 'm'], ['m', 's']")

/* What Save or Send has done by the end. */
static void
check_did (Log *log, gint64 count, const gchar *key, const gchar *end)
{
  JsonNode *n = json_from_string (log->did ? log->did : "{}", NULL);
  JsonObject *o = json_node_get_object (n), *last;
  JsonArray *rows;

  g_test_message ("%u times: %s", log->dids, log->did);
  g_assert_cmpint (json_object_get_int_member_with_default (o, "count", 0),
      ==, count);
  g_assert_true (g_str_has_suffix (json_object_get_string_member (o, key),
          end));
  rows = json_object_get_array_member (o, "rows");
  g_assert_cmpuint (json_array_get_length (rows), >, 0);
  g_assert_cmpuint (json_array_get_length (rows), <=, 5);
  last = json_array_get_object_element (rows, json_array_get_length (rows) -
      1);
  g_assert_cmpint (json_object_get_int_member (last, "number"), ==, 60);
  json_node_unref (n);
}

/* The file is beside the flow, and its columns are the values before it. */
static void
test_save (void)
{
  MLFlow *flow = flow_new (SAVE_FLOW ("stop"));
  gchar *said, *text, **lines;
  GError *err = NULL;
  Log log;

  /* a test of a part writes nothing */
  log_init (&log, flow);
  ml_flow_watch (flow, "s");
  g_assert_true (ml_flow_test (flow, 0, 0, 1, &err));
  g_assert_no_error (err);
  wait_for (&log, 0);
  g_assert_cmpuint (log.rows->len, ==, 30);
  g_assert_null (read_tmp ("out.csv"));
  g_assert_cmpuint (log.dids, ==, 0);
  log_clear (&log);

  /* all lines are told, before the end */
  log_init (&log, flow);
  start (flow);
  wait_for (&log, 0);
  ml_flow_free (flow);
  g_assert_cmpstr (log.issues->str, ==, "");
  check_did (&log, 60, "file", "/out.csv");
  log_clear (&log);
  text = read_tmp ("out.csv");
  g_assert_cmpuint (count_lines (text), ==, 61 + 60);   /* two in a word */
  g_assert_true (g_str_has_prefix (text, "time,video_time,source,image,name,"
          "id,x,y,width,height,score,size,word,number\n,0,0,0,thing,,"));
  g_assert_nonnull (strstr (text, ",50,\"say \"\"a\"\"\n\",60\n"));
  g_free (text);

  /* another name for a value: other columns, so another file */
  flow = flow_new (SAVE_FLOW ("stop"));
  g_assert_true (ml_flow_set (flow, "m", "{\"name\": \"wide\"}", NULL));
  said = run_to_end (flow, ML_FLOW_END_DONE);
  g_assert_cmpstr (said, ==, "s:warning");
  g_free (said);
  text = read_tmp ("out_2.csv");
  lines = g_strsplit (text, "\n", 2);
  g_assert_nonnull (strstr (lines[0], ",score,wide,word,"));
  g_strfreev (lines);
  g_free (text);
  remove_tmp ("out.csv");
  remove_tmp ("out_2.csv");
}

/* Round after round into one file, until it is stopped. */
static void
test_save_loop (void)
{
  MLFlow *flow = flow_new (SAVE_FLOW ("loop"));
  gchar *text;
  Log log;

  log_init (&log, flow);
  ml_flow_watch (flow, "s");
  start (flow);
  wait_for (&log, 150);
  ml_flow_stop (flow);
  g_assert_cmpstr (log.issues->str, ==, "");
  text = read_tmp ("out.csv");
  g_assert_cmpuint (count_lines (text), >=, 1 + 2 * 150);
  g_free (text);
  remove_tmp ("out.csv");
  ml_flow_free (flow);
  log_clear (&log);
}

static void
test_save_nowhere (void)
{
  MLFlow *flow = flow_new (FLOW (SRC "," SET ("s", "save", "'file': "
              "'none/out.csv'"), "['in', 's']"));
  GError *err = NULL;
  Log log;

  log_init (&log, flow);
  g_assert_false (ml_flow_start (flow, &err));
  g_assert_nonnull (strstr (err->message, "/none"));
  g_clear_error (&err);
  g_assert_cmpstr (log.issues->str, ==, "s:folder-missing");
  ml_flow_free (flow);
  log_clear (&log);
}

/* The user's own code: which line is wrong. */
static void
test_code_line (void)
{
  MLFlow *flow = flow_new (FLOW (SRC "," SET ("p", "python",
              "'code': 'def run(rows, values):\\n  x = 1\\n  return y\\n'")
          "," NODE ("s", "save"), "['in', 'p'], ['p', 's']"));
  Log log;

  if (!g_find_program_in_path ("python3")) {
    g_test_skip ("no python3");
    ml_flow_free (flow);
    return;
  }
  log_init (&log, flow);
  g_assert_false (ml_flow_start (flow, NULL));
  g_assert_cmpstr (log.issues->str, ==, "p:code-error");
  g_assert_nonnull (strstr (log.fix, "\"line\":3"));
  ml_flow_free (flow);
  log_clear (&log);
  remove_tmp ("results.jsonl");
}

/* ---- what a run can say ------------------------------------------------------- */

/* Files that are not what they seem: an error at once, not silence. */
static void
test_no_video (void)
{
  static const struct {
    const gchar *file, *said;
  } tries[] = { {"sound.wav", "in:no-video"}, {"jpeg.mp4",
      "in:video-unreadable"} };

  for (guint i = 0; i < G_N_ELEMENTS (tries); i++) {
    MLFlow *flow = flow_new (FLOW (SET ("in", "source", "'v': ['%s']") ","
            NODE ("out", "show"), "['in', 'out']"), tries[i].file);
    gint64 t = g_get_monotonic_time ();
    GError *err = NULL;
    Log log;

    log_init (&log, flow);
    g_assert_false (ml_flow_start (flow, &err));
    g_assert_nonnull (err);
    g_clear_error (&err);
    g_assert_cmpint (g_get_monotonic_time () - t, <, 10 * G_TIME_SPAN_SECOND);
    g_assert_cmpstr (log.issues->str, ==, tries[i].said);
    g_assert_cmpint (log.source, ==, 0);
    g_assert_nonnull (strstr (log.fix, "\"file\""));
    ml_flow_free (flow);
    log_clear (&log);
  }
}

/* What a person can do about a camera depends on what it says. */
static void
test_camera_says (void)
{
  static const struct {
    const gchar *url, *said, *fix;
  } tries[] = {
    {"rtsp://me:wrong@127.0.0.1:8596/cam0", "in:camera-password",
        "\"password\""},
    {"rtsp://127.0.0.1:8596/cam0", "in:camera-password", "\"password\""},
    {"rtsp://me:pass@127.0.0.1:8596/cam7", "in:camera-address",
        "\"setting\":\"url\""},
    {"rtsp://127.0.0.1:1/cam0", "in:camera-offline",
        "\"setting\":\"url\""},
    {"rtsp://me:pass@127.0.0.1:8596/cam1", "in:camera-format",
        "\"setting\":\"url\""},
  };
  const gchar *exe = g_getenv ("RTSP_TEST_SERVER");
  gchar *argv[] = { (gchar *) exe, "--port", "8596", "--login", "me:pass",
    "test", "test-jpeg", NULL
  };
  GPid pid;

  if (!exe || !g_spawn_async (NULL, argv, NULL, G_SPAWN_STDOUT_TO_DEV_NULL |
          G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &pid, NULL)) {
    g_test_skip ("needs RTSP_TEST_SERVER");
    return;
  }
  g_usleep (2 * G_USEC_PER_SEC);
  for (guint i = 0; i < G_N_ELEMENTS (tries); i++) {
    MLFlow *flow = flow_new (FLOW (SET ("in", "source", "'from': 'rtsp', "
                "'url': ['%s']") "," NODE ("out", "show"), "['in', 'out']"),
        tries[i].url);
    gint64 until = g_get_monotonic_time () + 15 * G_TIME_SPAN_SECOND;
    Log log;

    log_init (&log, flow);
    start (flow);
    g_mutex_lock (&log.lock);
    while (!log.issues->len)
      if (!g_cond_wait_until (&log.cond, &log.lock, until))
        g_error ("%s: nothing said", tries[i].url);
    g_assert_true (g_str_has_prefix (log.issues->str, tries[i].said));
    g_assert_cmpint (log.source, ==, 0);
    g_assert_nonnull (strstr (log.fix, tries[i].fix));
    g_mutex_unlock (&log.lock);
    ml_flow_stop (flow);
    ml_flow_free (flow);
    log_clear (&log);
  }
  kill (pid, SIGTERM);
  g_spawn_close_pid (pid);
}

/* A node that fails or warns in the ways that our own nodes do. */
static const struct {
  MLFlowError error;
  const gchar *code;
} failures[] = {
  {ML_FLOW_ERROR_FOLDER_MISSING, "folder-missing"},
  {ML_FLOW_ERROR_CANNOT_WRITE, "cannot-write"},
  {ML_FLOW_ERROR_DISK_FULL, "disk-full"},
  {ML_FLOW_ERROR_NO_PYTHON, "python-missing"},
  {ML_FLOW_ERROR_CODE, "code-error"}, {ML_FLOW_ERROR_CODE_SLOW, "code-slow"},
  {ML_FLOW_ERROR_SEND, "send-failed"}, {ML_FLOW_ERROR_FAILED, NULL},
};

static void
breaks_process (MLFlowNode *node, MLFlowFrame *f)
{
  Breaks *self = (Breaks *) node;

  ml_flow_frame_pass_rows (f, 0);
  if (++self->images != 3)
    return;
  if (self->n == 100) {
    g_usleep (14 * G_USEC_PER_SEC);
  } else {
    GError *err = g_error_new (ML_FLOW_ERROR, (gint) failures[self->n /
            2].error, "broken");
    if (self->n % 2)
      ml_flow_node_warn_error (node, err);
    else
      ml_flow_node_fail_error (node, err);
    g_error_free (err);
  }
}

static void
test_failures (void)
{
  for (guint i = 0; i < 2 * G_N_ELEMENTS (failures); i++) {
    const gchar *code = failures[i / 2].code;
    gboolean fatal = i % 2 == 0;
    MLFlow *flow = flow_new (FLOW (SET ("in", "source", "'v': ['clip.mp4'], "
                "'end': 'stop'") "," SET ("b", "breaks", "'n': %u") ","
            NODE ("s", "save"), "['in', 'b'], ['b', 's']"), i);
    gchar *said = run_to_end (flow, fatal ? ML_FLOW_END_ERROR :
        ML_FLOW_END_DONE);
    gchar *want = g_strconcat ("b:", code ? code : fatal ? "failed" :
        "warning", NULL);

    g_assert_cmpstr (said, ==, want);
    g_free (want);
    g_free (said);
    remove_tmp ("results.jsonl");
  }
}

/* No images for 10 seconds: said once, and only a warning. */
static void
test_stuck (void)
{
  MLFlow *flow = flow_new (FLOW (SET ("in", "source", "'v': ['clip.mp4'], "
              "'end': 'stop'") "," SET ("b", "breaks", "'n': 100") ","
          NODE ("s", "save"), "['in', 'b'], ['b', 's']"));
  MLFlowCallbacks few = { .issue = on_issue, .ended = on_ended };
  Log log;

  log_init (&log, flow);
  ml_flow_set_callbacks (flow, &few, &log);
  start (flow);
  wait_for (&log, 0);
  g_assert_cmpint (log.why, ==, ML_FLOW_END_DONE);
  g_assert_cmpstr (log.issues->str, ==, ":stuck");
  ml_flow_free (flow);
  log_clear (&log);
  remove_tmp ("results.jsonl");
}

static GstElement *the_model;

static gboolean
on_element (GSignalInvocationHint *hint, guint n, const GValue *values,
    gpointer data)
{
  GstElement *e = g_value_get_object (&values[1]);
  GstElementFactory *f = gst_element_get_factory (e);

  (void) hint;
  (void) n;
  (void) data;
  if (f && g_str_equal (GST_OBJECT_NAME (f), "mlinfer"))
    gst_object_replace ((GstObject **) &the_model, GST_OBJECT (e));
  return TRUE;
}

/* What cannot be made to happen on a healthy Mac is posted in its name. */
static void
test_model_run (void)
{
  static const struct {
    gint core, code;            /* core: a part is missing */
    const gchar *said;
  } tries[] = {
    {0, GST_STREAM_ERROR_FAILED, "d:model-run"},
    {1, GST_CORE_ERROR_MISSING_PLUGIN, "d:engine-missing"},
  };
  guint signal = g_signal_lookup ("element-added", GST_TYPE_BIN);
  gulong hook;

  if (!models) {
    g_test_skip ("needs models/ (docs/REFERENCE.md: Exporting models)");
    return;
  }
  g_setenv ("MLSTREAM_CONFIG_DIR", models, TRUE);
  hook = g_signal_add_emission_hook (signal, 0, on_element, NULL, NULL);
  for (guint i = 0; i < G_N_ELEMENTS (tries); i++) {
    MLFlow *flow = flow_new (FLOW (SRC "," NODE ("d", "detect") ","
            NODE ("out", "show"), "['in', 'd'], ['d', 'out']"));
    Log log;

    log_init (&log, flow);
    start (flow);
    g_assert_nonnull (the_model);
    gst_element_message_full (the_model, GST_MESSAGE_ERROR, tries[i].core ?
        GST_CORE_ERROR : GST_STREAM_ERROR, tries[i].code, NULL,
        g_strdup ("made up"), __FILE__, G_STRFUNC, __LINE__);
    gst_clear_object (&the_model);
    wait_for (&log, 0);
    g_assert_cmpint (log.why, ==, ML_FLOW_END_ERROR);
    g_assert_cmpstr (log.issues->str, ==, tries[i].said);
    ml_flow_free (flow);
    log_clear (&log);
  }
  g_signal_remove_emission_hook (signal, hook);
  g_setenv ("MLSTREAM_CONFIG_DIR", tmp, TRUE);
}

/* A file with the name of a model. */
static void
test_model_load (void)
{
  MLFlow *flow = flow_new (FLOW (SRC "," SET ("d", "detect", "'m': {'file': "
              "'fake.mlpackage', 'kind': 'yolo'}") "," NODE ("out", "show"),
          "['in', 'd'], ['d', 'out']"));
  GError *err = NULL;
  Log log;

  log_init (&log, flow);
  g_assert_false (ml_flow_start (flow, &err));
  g_clear_error (&err);
  g_assert_cmpstr (log.issues->str, ==, "d:model-load");
  g_assert_nonnull (strstr (log.fix, "\"setting\":\"m\""));
  ml_flow_free (flow);
  log_clear (&log);
}

/* Nobody listens at that address: as fast as without Send, but said. */
static void
test_send_off (void)
{
  gint64 t[2];

  for (guint i = 0; i < 2; i++) {
    MLFlow *flow = flow_new (FLOW (SRC "," NODE ("m", "maker") ","
            SET ("s", "%s", "%s"), "['in', 'm'], ['m', 's']"),
        i ? "send" : "save", i ? "'to': 'http://127.0.0.1:9/x', 'when': "
        "'all'" : "'file': 'fast.jsonl'");
    gchar *said;

    ml_flow_set (flow, "in", "{\"end\": \"stop\"}", NULL);
    t[i] = g_get_monotonic_time ();
    said = run_to_end (flow, ML_FLOW_END_DONE);
    t[i] = g_get_monotonic_time () - t[i];
    g_assert_cmpstr (said, ==, i ? "s:send-failed" : "");
    g_free (said);
  }
  g_test_message ("%g s, with Send %g s", t[0] / 1e6, t[1] / 1e6);
  g_assert_cmpint (t[1], <, t[0] + G_TIME_SPAN_SECOND);
  remove_tmp ("fast.jsonl");
}

/* Takes every message. */
static gboolean
on_post (GThreadedSocketService *service, GSocketConnection *c, GObject *o,
    gpointer data)
{
  GInputStream *in = g_io_stream_get_input_stream (G_IO_STREAM (c));
  GOutputStream *out = g_io_stream_get_output_stream (G_IO_STREAM (c));
  GString *text = g_string_new (NULL);
  gchar buf[4096];
  gssize n;

  (void) service;
  (void) o;
  while ((n = g_input_stream_read (in, buf, sizeof (buf), NULL, NULL)) > 0) {
    const gchar *body, *length;

    g_string_append_len (text, buf, n);
    while ((body = strstr (text->str, "\r\n\r\n")) && (length = strstr
            (text->str, "Content-Length: "))) {
      gsize all = (gsize) (body + 4 - text->str) + (gsize) g_ascii_strtoull
          (length + 16, NULL, 10);
      if (text->len < all)
        break;
      g_string_erase (text, 0, (gssize) all);
      g_atomic_int_inc ((gint *) data);
      g_output_stream_write_all (out, "HTTP/1.1 200 OK\r\nContent-Length: 0"
          "\r\n\r\n", 38, NULL, NULL, NULL);
    }
  }
  g_string_free (text, TRUE);
  return TRUE;
}

static void
test_send (void)
{
  GSocketService *service = g_threaded_socket_service_new (4);
  gint came = 0;
  guint16 port = g_socket_listener_add_any_inet_port (G_SOCKET_LISTENER
      (service), NULL, NULL);
  MLFlow *flow;
  Log log;

  g_signal_connect (service, "run", G_CALLBACK (on_post), &came);
  g_socket_service_start (service);
  flow = flow_new (FLOW (SET ("in", "source", "'v': ['clip.mp4'], 'end': "
              "'stop'") "," NODE ("m", "maker") "," SET ("s", "send",
              "'to': 'http://me:pw@127.0.0.1:%u/x', 'when': 'all', 'rest': "
              "0"), "['in', 'm'], ['m', 's']"), port);
  log_init (&log, flow);
  start (flow);
  /* connections come in the main context */
  while (!g_atomic_int_get (&log.ended))
    g_main_context_iteration (NULL, FALSE) ? (void) 0 : g_usleep (1000);
  ml_flow_free (flow);
  g_assert_cmpstr (log.issues->str, ==, "");
  g_assert_cmpint (g_atomic_int_get (&came), ==, 60);
  g_assert_null (strstr (log.did, "pw@"));
  check_did (&log, 60, "to", "/x");
  log_clear (&log);
  g_socket_service_stop (service);
  g_object_unref (service);
}

static void
test_python (void)
{
  static const struct {
    const gchar *code, *more, *said;
    MLFlowEnd why;
    guint lines;
  } tries[] = {
    {"return rows", "", "", ML_FLOW_END_DONE, 60},
    /* image 30 is a problem */
    {"return rows if values['image'] != 30 else 1 / 0", "", "p:code-error",
        ML_FLOW_END_ERROR, 30},
    {"return rows if values['image'] != 30 else 1 / 0", ", 'fail': 'skip'",
        "p:code-error", ML_FLOW_END_DONE, 59},
    /* an endless loop */
    {"\n        while values['image'] == 30: pass\n        return rows", "",
        "p:code-slow", ML_FLOW_END_ERROR, 30},
  };

  if (!g_find_program_in_path ("python3")) {
    g_test_skip ("no python3");
    return;
  }
  for (guint i = 0; i < G_N_ELEMENTS (tries); i++) {
    gchar *code = g_strdup_printf ("def run(rows, values):\n        %s\n",
        tries[i].code);
    JsonObject *set = json_object_new ();
    MLFlow *flow = flow_new (FLOW (SET ("in", "source", "'v': ['clip.mp4'], "
                "'end': 'stop'") "," NODE ("m", "maker") "," NODE ("p",
                "python") "," SET ("s", "save", "'file': 'py.jsonl'"),
            "['in', 'm'], ['m', 'p'], ['p', 's']"));
    JsonNode *n = json_node_new (JSON_NODE_OBJECT);
    gint64 t = g_get_monotonic_time ();
    gchar *said, *text, *json;
    GError *err = NULL;

    json_object_set_string_member (set, "code", code);
    if (*tries[i].more)
      json_object_set_string_member (set, "fail", "skip");
    json_node_take_object (n, set);
    json = json_to_string (n, FALSE);
    ml_flow_set (flow, "p", json, &err);
    g_assert_no_error (err);
    said = run_to_end (flow, tries[i].why);
    g_assert_cmpstr (said, ==, tries[i].said);
    g_assert_cmpint (g_get_monotonic_time () - t, <, 10 * G_TIME_SPAN_SECOND);
    text = read_tmp ("py.jsonl");
    g_assert_cmpuint (count_lines (text), ==, tries[i].lines);
    remove_tmp ("py.jsonl");
    g_free (text);
    g_free (said);
    g_free (json);
    g_free (code);
    json_node_unref (n);
  }
}

/* A file that is a video by name only. */
static void
test_broken (void)
{
  gchar *path = g_build_filename (tmp, "broken.mp4", NULL);
  MLFlow *flow;
  GError *err = NULL;
  Log log;

  g_assert_true (g_file_set_contents (path, "not a video at all", -1, NULL));
  flow = flow_new (FLOW (SET ("in", "source", "'v': ['broken.mp4']") ","
          NODE ("out", "show"), "['in', 'out']"));
  log_init (&log, flow);
  g_assert_false (ml_flow_start (flow, &err));
  g_assert_error (err, ML_FLOW_ERROR, ML_FLOW_ERROR_FAILED);
  g_assert_true (g_str_has_prefix (err->message, "in: source 0: "));
  g_error_free (err);
  g_assert_cmpstr (log.issues->str, ==, "in:video-unreadable");
  g_assert_cmpuint (log.ended, ==, 0);
  g_assert_false (ml_flow_is_running (flow));
  ml_flow_free (flow);
  log_clear (&log);
  g_unlink (path);
  g_free (path);
}

/* The wrong reader for a model is found when it runs. */
static void
test_model_kind (void)
{
  static const struct {
    const gchar *file, *kind;
    gboolean good;
  } tries[] = {
    {"yolov8n", "yolo", TRUE}, {"yolov8n", "detr", FALSE},
    {"yolov8n-cls", "yolo", FALSE}, {"deim-n", "yolo", FALSE},
    {"deim-n", "detr", TRUE},
  };

  if (!models) {
    g_test_skip ("needs models/ (docs/REFERENCE.md: Exporting models)");
    return;
  }
  g_setenv ("MLSTREAM_CONFIG_DIR", models, TRUE);
  for (guint i = 0; i < G_N_ELEMENTS (tries); i++) {
    MLFlow *flow = flow_new (FLOW (SRC "," SET ("d", "detect", "'m': "
                "{'file': '%s/../models/%s.mlpackage', 'kind': '%s'}") ","
            NODE ("out", "show"), "['in', 'd'], ['d', 'out']"), models,
        tries[i].file, tries[i].kind);
    Log log;

    log_init (&log, flow);
    ml_flow_set (flow, "in", "{\"end\": \"stop\"}", NULL);
    if (ml_flow_start (flow, NULL)) {
      wait_for (&log, 0);
      g_assert_cmpint (log.why, ==, tries[i].good ? ML_FLOW_END_DONE :
          ML_FLOW_END_ERROR);
    }
    g_assert_cmpstr (log.issues->str, ==, tries[i].good ? "" :
        "d:model-kind");
    ml_flow_free (flow);
    log_clear (&log);
  }
  g_setenv ("MLSTREAM_CONFIG_DIR", tmp, TRUE);
}

/* ------------------------------------------------------------------------ */

static void
write_file (const gchar *name, const gchar *text)
{
  gchar *path = g_build_filename (tmp, name, NULL);
  g_assert_true (g_file_set_contents (path, text, -1, NULL));
  g_free (path);
}

static gboolean
make_clip (const gchar *how, const gchar *name)
{
  gchar *text = g_strdup_printf ("%s ! filesink location=\"%s/%s\"", how,
      tmp, name);
  GstElement *p = gst_parse_launch (text, NULL);
  GstBus *bus = gst_element_get_bus (p);
  GstMessage *msg;
  gboolean ok;

  gst_element_set_state (p, GST_STATE_PLAYING);
  msg = gst_bus_timed_pop_filtered (bus, 20 * GST_SECOND, GST_MESSAGE_EOS |
      GST_MESSAGE_ERROR);
  ok = msg && GST_MESSAGE_TYPE (msg) == GST_MESSAGE_EOS;
  gst_clear_message (&msg);
  gst_element_set_state (p, GST_STATE_NULL);
  gst_object_unref (bus);
  gst_object_unref (p);
  g_free (text);
  return ok;
}

int
main (int argc, char **argv)
{
  static const gchar *const configs[] = { "deim_n.ini", "ppocrv5_det.ini",
    "ppocrv5_rec_en.ini", "yolov8n_cls.ini", "plate.ini"
  };
  static const gchar *const files[] = { "clip.mp4", "fake.mlpackage",
    "names.txt", "text_labels.txt", "yolov8n.ini", "jpeg.mp4", "sound.wav"
  };
  const gchar *root = g_getenv ("MLSTREAM_ROOT");
  gchar *path;
  gboolean clip;
  gint ret;

  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);
  ml_flow_node_register (maker_get_type ());
  ml_flow_node_register (slow_get_type ());
  ml_flow_node_register (breaks_get_type ());
  ml_flow_node_register (needid_get_type ());
  ml_flow_node_register (needtext_get_type ());
  ml_flow_node_register (needthings_get_type ());

  tmp = g_dir_make_tmp ("mlflow-XXXXXX", NULL);
  for (guint i = 0; i < G_N_ELEMENTS (configs); i++)
    write_file (configs[i], "[model]\nmodel-location=fake.mlpackage\n"
        "labels-file=names.txt\n");
  write_file ("yolov8n.ini", "[model]\nmodel-location=gone.mlpackage\n"
      "labels-file=gone.txt\n");
  g_setenv ("MLSTREAM_MODEL_PATH", "", TRUE);   /* not those of this Mac */
  write_file ("names.txt", "car\ndog\n");
  write_file ("text_labels.txt", "text\n");
  write_file ("fake.mlpackage", "");
  write_file ("clip.mp4", "");
  g_setenv ("MLSTREAM_CONFIG_DIR", tmp, TRUE);
  path = g_build_filename (root ? root : ".", "models", "deim-n.mlpackage",
      NULL);
  if (g_file_test (path, G_FILE_TEST_EXISTS))
    models = g_build_filename (root ? root : ".", "configs", NULL);
  g_free (path);

  g_test_add_func ("/flow/bad-files", test_bad_files);
  for (guint i = 0; i < G_N_ELEMENTS (checks); i++) {
    path = g_strconcat ("/flow/check/", checks[i].name, NULL);
    g_test_add_data_func (path, GUINT_TO_POINTER (i), test_check);
    g_free (path);
  }
  for (guint i = 0; i < G_N_ELEMENTS (fixes); i++) {
    gchar *path = g_strconcat ("/flow/fix/", fixes[i].name, NULL);
    g_test_add_data_func (path, GUINT_TO_POINTER (i), test_fix);
    g_free (path);
  }
  g_test_add_func ("/flow/about", test_about);
  g_test_add_func ("/flow/check/too-big", test_too_big);
  g_test_add_func ("/flow/check/model-path", test_model_path);
  g_test_add_func ("/flow/describe", test_describe);
  g_test_add_func ("/flow/passwords", test_passwords);
  g_test_add_func ("/flow/catalog", test_catalog);
  /* on its own in the suite "core": only what needs no video */
  clip = !g_getenv ("MLSTREAM_FLOW_NO_VIDEO") && make_clip
      ("videotestsrc num-buffers=60 ! video/x-raw,width=320,height=240,"
      "framerate=30/1 ! vtenc_h264 realtime=false ! h264parse ! mp4mux",
      "clip.mp4") && make_clip ("videotestsrc num-buffers=20 ! video/x-raw,"
      "width=320,height=240 ! jpegenc ! qtmux", "jpeg.mp4") &&
      make_clip ("audiotestsrc num-buffers=50 ! wavenc", "sound.wav");
  if (clip) {
    g_test_add_func ("/flow/run", test_run);
    g_test_add_func ("/flow/loop", test_loop);
    g_test_add_func ("/flow/part", test_part);
    g_test_add_func ("/flow/part-of-two", test_part_of_two);
    g_test_add_func ("/flow/set", test_set);
    g_test_add_func ("/flow/pictures", test_pictures);
    g_test_add_func ("/flow/save", test_save);
    g_test_add_func ("/flow/save-loop", test_save_loop);
    g_test_add_func ("/flow/save-nowhere", test_save_nowhere);
    g_test_add_func ("/flow/send-off", test_send_off);
    g_test_add_func ("/flow/send", test_send);
    g_test_add_func ("/flow/python", test_python);
    g_test_add_func ("/flow/broken", test_broken);
    g_test_add_func ("/flow/cameras", test_cameras);
    g_test_add_func ("/flow/model-kind", test_model_kind);
    g_test_add_func ("/flow/model-load", test_model_load);
    g_test_add_func ("/flow/model-run", test_model_run);
    g_test_add_func ("/flow/no-video", test_no_video);
    g_test_add_func ("/flow/camera-says", test_camera_says);
    g_test_add_func ("/flow/failures", test_failures);
    g_test_add_func ("/flow/stuck", test_stuck);
    g_test_add_func ("/flow/code-line", test_code_line);
  }
  ret = g_test_run ();

  for (guint i = 0; i < G_N_ELEMENTS (configs) + G_N_ELEMENTS (files); i++) {
    path = g_build_filename (tmp, i < G_N_ELEMENTS (configs) ? configs[i] :
        files[i - G_N_ELEMENTS (configs)], NULL);
    g_unlink (path);
    g_free (path);
  }
  g_rmdir (tmp);
  g_free (tmp);
  g_free (models);
  return ret;
}
