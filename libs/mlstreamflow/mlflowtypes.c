/*
 * The nodes of a flow that are GStreamer elements of their own (models, the
 * tracker, Source, Show) or none (Crop), described like the others, and the
 * catalog of them all: the only place where settings are written down.
 */
#include "mlflow-private.h"

#define NUMBER ML_FLOW_SETTING_NUMBER
#define PICK ML_FLOW_SETTING_PICK
#define TEXT ML_FLOW_SETTING_TEXT
#define ON ML_FLOW_SETTING_ON
#define JSON ML_FLOW_SETTING_JSON

static const MLFlowOption from_options[] = {
  {"file", "Files"}, {"rtsp", "IP camera"}, {"cam", "Webcam", .later = TRUE},
  {"dir", "Image folder", .later = TRUE}, {NULL}
};
static const MLFlowOption end_options[] = {
  {"loop", "play again"}, {"stop", "stop"}, {NULL}
};
static const MLFlowOption net_options[] = {
  {"auto", "auto"}, {"tcp", "TCP"}, {"udp", "UDP"}, {NULL}
};
static const MLFlowOption size_options[] = {
  {"720p", "720p"}, {"1080p", "1080p"}, {"4K", "4K"}, {NULL}
};
static const MLFlowSetting source_settings[] = {
  {"from", "From", PICK, "\"file\"", .options = from_options,
      .restart = TRUE},
  {"v", "Files", JSON, "[]", .only = "from=file", .restart = TRUE,
      .editor = "files"},
  {"end", "At the end", PICK, "\"loop\"", .options = end_options,
      .only = "from=file"},
  /* addresses; also {"url": address, "net": "tcp", ...} with settings of its
   * own, which may be all that are for cameras only */
  {"url", "Address", JSON, "[]", .only = "from=rtsp", .restart = TRUE,
      .editor = "cameras"},
  {"net", "Connection", PICK, "\"auto\"", .options = net_options,
      .only = "from=rtsp", .restart = TRUE},
  {"late", "Wait for late data", NUMBER, "200", 0, 10000, 50, "ms",
      .only = "from=rtsp", .restart = TRUE},
  {"again", "If it stops, try again after", NUMBER, "5", 1, 3600, 1, "s",
      .only = "from=rtsp", .restart = TRUE},
  {"size", "Image size", PICK, "\"1080p\"", .options = size_options,
      .more = TRUE, .restart = TRUE},
  {NULL}
};

static const MLFlowOption chip_options[] = {
  {"all", "best choice"}, {"gpu", "GPU"}, {"ane", "Neural Engine"}, {NULL}
};
#define SCORE {"s", "Score at least", NUMBER, "0.5", 0.01, 1, 0.01, \
    .restart = TRUE}
#define CHIP {"chip", "Runs with", PICK, "\"all\"", .options = chip_options, \
    .more = TRUE, .restart = TRUE}
static const MLFlowOption on_options[] = {
  {"", "the nearest Detect"}, {NULL}
};
#define WHERE {"on", "Look at", TEXT, "\"\"", .options = on_options, \
    .more = TRUE, .restart = TRUE, .editor = "node"}

static const MLFlowOption detect_models[] = {
  {"deim", "Everyday things", .note = "DEIM-N, 80 kinds: people, cars, dogs, "
        "bottles. License Apache-2.0."},
  {"yolo", "Everyday things, faster", .note = "YOLOv8n, 80 kinds. License "
        "AGPL-3.0: ask a lawyer before you sell a product with it."},
  {"plate", "Number plates", .note = "YOLOv9-t. Works best after Crop. "
        "License MIT."},
  {"text", "Text", .note = "PP-OCRv5: where text is. Read text then reads it. "
        "License Apache-2.0."},
  {"face", "Faces", .later = TRUE}, {"code", "Barcodes", .later = TRUE},
  {NULL}
};
static const MLFlowOption detect_kinds[] = {
  {"yolo", "YOLOv8, YOLO11"}, {"detr", "RT-DETR, D-FINE, DEIM"}, {NULL}
};
static const MLFlowOption look_options[] = { {"all", "everything"}, {NULL} };
static const MLFlowOption classify_models[] = {
  {"yolo", "1000 kinds of things", .note = "YOLOv8n-cls. License AGPL-3.0: "
        "ask a lawyer before you sell a product with it."},
  {NULL}
};
static const MLFlowOption twin_options[] = {
  {"one", "keep the better"}, {"both", "keep both"}, {NULL}
};
static const MLFlowSetting detect_settings[] = {
  /* "deim", "yolo", "plate", "text" or {"file": "my.mlpackage", "kind": "yolo"} */
  {"m", "Find with", JSON, "\"deim\"", .options = detect_models,
      .restart = TRUE, .editor = "model", .kinds = detect_kinds},
  SCORE,
  {"look", "Look for", JSON, "\"all\"", .options = look_options,
      .restart = TRUE, .editor = "labels"},
  /* null: 1, and 5 behind a Crop of each thing */
  {"n", "Runs on one image of", NUMBER, "null", 1, 100, 1},
  {"twin", "Two names for one thing", PICK, "\"one\"",
      .options = twin_options, .more = TRUE, .restart = TRUE},
  {"nms", "Same thing twice when overlap is over", NUMBER, "0.7", 0.05, 1,
      0.05, .only = "twin=one", .more = TRUE, .restart = TRUE},
  {"most", "Most boxes in an image", NUMBER, "300", 1, 1000, 1,
      .more = TRUE, .restart = TRUE},
  CHIP,
  {NULL}
};
static const MLFlowSetting classify_settings[] = {
  /* "yolo" or {"file": "my.mlpackage"} */
  {"m", "Model", JSON, "\"yolo\"", .options = classify_models,
      .restart = TRUE, .editor = "model"},
  SCORE,
  WHERE,
  {"name", "Name of the value", TEXT, "\"label\"", .restart = TRUE,
      .editor = "name"},
  {"small", "Skip boxes smaller than", NUMBER, "40", 0, 10000, 1, "px",
      .restart = TRUE},
  {"re", "Look at the same thing again after", NUMBER, "15", 0, 10000, 1,
      "images", .more = TRUE, .restart = TRUE},
  CHIP,
  {NULL}
};

static const MLFlowOption lang_options[] = { {"en", "English"}, {NULL} };
static const MLFlowOption rows_options[] = {
  {"1", "one"}, {"2", "two"}, {"auto", "find out"}, {NULL}
};
static const MLFlowSetting readtext_settings[] = {
  {"lang", "Language", PICK, "\"en\"", .options = lang_options,
      .restart = TRUE},
  SCORE,
  {"rows", "Lines of text", PICK, "\"auto\"", .options = rows_options,
      .restart = TRUE},
  WHERE,
  {"name", "Name of the value", TEXT, "\"text\"", .more = TRUE,
      .restart = TRUE, .editor = "name"},
  {"small", "Skip text smaller than", NUMBER, "8", 0, 10000, 1, "px",
      .more = TRUE, .restart = TRUE},
  {"re", "Read the same text again after", NUMBER, "10", 0, 10000, 1,
      "images", .more = TRUE, .restart = TRUE},
  CHIP,
  {NULL}
};

static const MLFlowOption how_options[] = {
  {"ByteTrack", "ByteTrack"}, {"SORT", "SORT"}, {"IOU", "IOU"}, {NULL}
};
static const MLFlowSetting track_settings[] = {
  {"how", "Method", PICK, "\"ByteTrack\"", .options = how_options,
      .restart = TRUE},
  {"age", "Keep a lost id for", NUMBER, "30", 0, 10000, 1, "images",
      .restart = TRUE},
  {"hits", "Give an id after", NUMBER, "2", 1, 100, 1, "images",
      .restart = TRUE},
  {"iou", "Same thing when overlap is over", NUMBER, "0.2", 0, 1, 0.05,
      .more = TRUE, .restart = TRUE},
  {"born", "New id when score is over", NUMBER, "0.25", 0, 1, 0.05,
      .more = TRUE, .restart = TRUE},
  {NULL}
};

static const MLFlowOption of_options[] = {
  {"each", "each thing"}, {"area", "an area"}, {NULL}
};
static const MLFlowSetting crop_settings[] = {
  {"of", "Cut out", PICK, "\"each\"", .options = of_options,
      .restart = TRUE},
  /* two corners for each source */
  {"at", "Area", JSON, "null", 2, 2, .only = "of=area", .editor = "box"},
  {"pad", "Space around each thing", NUMBER, "0", 0, 100, 5, "%",
      .only = "of=each"},
  {NULL}
};

static const MLFlowSetting show_settings[] = {
  {"draw", "Draw boxes and results", ON, "true"},
  {"thick", "Line width", NUMBER, "2", 0, 32, 1, "px"},
  {"fps", "Show images a second", ON, "false"},
  {NULL}
};

/* In the order of a list in an app. */
static const MLFlowNodeInfo built_in[] = {
  {"source", "Source", "Videos or cameras", NULL, source_settings, "Source"},
  {"detect", "Detect", "Find things in an image", NULL, detect_settings,
      "Model"},
  {"classify", "Classify", "Say what kind a thing or an image is", NULL,
      classify_settings, "Model"},
  {"readtext", "Read text", "Read the text on things", NULL,
      readtext_settings, "Model", ML_FLOW_NODE_NEEDS_THINGS},
  {"track", "Track", "Give each thing an id", NULL, track_settings, "Model",
      ML_FLOW_NODE_NEEDS_THINGS},
  {"crop", "Crop", "The next model looks here", NULL, crop_settings,
      "Image"},
  {"show", "Show", "Show the images with what was found", NULL,
      show_settings, "Output", ML_FLOW_NODE_IS_OUTPUT},
};

/* To come, docs/FLOW_CONTRACT.md. */
static const MLFlowNodeInfo planned[] = {
  {"match", "Match", "Which things belong together", .group = "Rule"},
  {"measure", "Measure", "Size, distance, speed, time", .group = "Rule"},
  {"hold", "Hold", "Only when it lasts", .group = "Rule"},
  {"segment", "Segment", "The shape of each thing", .group = "Model"},
  {"pose", "Pose", "Points of the body", .group = "Model"},
  {"ask", "Ask", "Ask a question about an image", .group = "Model"},
  {"edit", "Edit", "Blur or cover things", .group = "Image"},
  {"request", "Request", "Ask another program", .group = "Code"},
  {"record", "Record", "Write a video", .group = "Output"},
  {"notify", "Notify", "Tell a person", .group = "Output"},
};

const MLFlowNodeInfo *
ml_flow_find_type (const gchar *type)
{
  for (guint i = 0; i < G_N_ELEMENTS (built_in); i++)
    if (g_str_equal (built_in[i].type, type))
      return &built_in[i];
  return g_str_equal (type, "begin") ? NULL : ml_flow_node_find_info (type);
}

gboolean
ml_flow_type_is_planned (const gchar *type)
{
  for (guint i = 0; i < G_N_ELEMENTS (planned); i++)
    if (g_str_equal (planned[i].type, type))
      return TRUE;
  return FALSE;
}

/* ---- catalog -------------------------------------------------------------- */

static void
set_text (JsonObject *o, const gchar *key, const gchar *text)
{
  if (text)
    json_object_set_string_member (o, key, text);
}

static void
set_options (JsonObject *o, const gchar *key, const MLFlowOption *list)
{
  JsonArray *a = json_array_new ();

  for (const MLFlowOption *p = list; p->value; p++) {
    JsonObject *q = json_object_new ();
    set_text (q, "value", p->value);
    set_text (q, "label", p->label);
    set_text (q, "note", p->note);
    json_object_set_boolean_member (q, "ready", !p->later);
    json_array_add_object_element (a, q);
  }
  json_object_set_array_member (o, key, a);
}

static JsonObject *
setting_json (const MLFlowSetting *s)
{
  static const gchar *const types[] = { "pick", "number", "text", "on",
    "json"
  };
  JsonObject *o = json_object_new ();

  set_text (o, "key", s->key);
  set_text (o, "label", s->label);
  set_text (o, "type", types[s->type]);
  json_object_set_member (o, "default", json_from_string (s->def, NULL));
  if (s->type == ML_FLOW_SETTING_NUMBER) {
    json_object_set_double_member (o, "min", s->min);
    json_object_set_double_member (o, "max", s->max);
    json_object_set_double_member (o, "step", s->step);
    set_text (o, "unit", s->unit);
  }
  if (s->type == ML_FLOW_SETTING_JSON && s->max > 0) {
    json_object_set_double_member (o, "min", s->min);
    json_object_set_double_member (o, "max", s->max);
  }
  if (s->options)
    set_options (o, "options", s->options);
  if (s->kinds)
    set_options (o, "kinds", s->kinds);
  set_text (o, "editor", s->editor);
  set_text (o, "only", s->only);
  json_object_set_boolean_member (o, "more", s->more);
  json_object_set_boolean_member (o, "restart", s->restart);
  return o;
}

static void
add_type (JsonArray *a, const MLFlowNodeInfo *info, gboolean ready)
{
  static const struct {
    MLFlowNodeFlags flag;
    const gchar *name;
  } needs[] = {
    {ML_FLOW_NODE_NEEDS_THINGS, "things"}, {ML_FLOW_NODE_NEEDS_ID, "id"},
    {ML_FLOW_NODE_NEEDS_TEXT, "text"},
  };
  JsonObject *o = json_object_new ();
  JsonArray *list = json_array_new ();

  set_text (o, "type", info->type);
  set_text (o, "title", info->title);
  set_text (o, "say", info->say);
  set_text (o, "group", info->group);
  json_object_set_boolean_member (o, "ready", ready);
  json_object_set_boolean_member (o, "output",
      (info->flags & ML_FLOW_NODE_IS_OUTPUT) != 0);
  /* the pictures of a flow that runs come from this one */
  json_object_set_boolean_member (o, "shows", g_str_equal (info->type,
          "show"));
  for (guint i = 0; i < G_N_ELEMENTS (needs); i++)
    if (info->flags & needs[i].flag)
      json_array_add_string_element (list, needs[i].name);
  json_object_set_array_member (o, "needs", list);
  list = json_array_new ();
  for (guint i = 0; info->ports && info->ports[i]; i++)
    json_array_add_string_element (list, info->ports[i]);
  json_object_set_array_member (o, "ports", list);
  list = json_array_new ();
  for (const MLFlowSetting *s = info->settings; s && s->key; s++)
    if (!s->hidden)
      json_array_add_object_element (list, setting_json (s));
  json_object_set_array_member (o, "settings", list);
  json_array_add_object_element (a, o);
}

gchar *
ml_flow_catalog (void)
{
  JsonObject *root = json_object_new ();
  JsonArray *a = json_array_new ();
  gchar **names = ml_flow_node_list (), *text;

  for (guint i = 0; i < G_N_ELEMENTS (built_in); i++)
    add_type (a, &built_in[i], TRUE);
  for (gchar **n = names; *n; n++)
    if (ml_flow_find_type (*n))
      add_type (a, ml_flow_node_find_info (*n), TRUE);
  for (guint i = 0; i < G_N_ELEMENTS (planned); i++)
    if (!ml_flow_node_find_info (planned[i].type))
      add_type (a, &planned[i], FALSE);
  g_strfreev (names);
  json_object_set_int_member (root, "version", 1);
  json_object_set_array_member (root, "nodes", a);
  json_object_set_array_member (root, "issues", ml_flow_issue_kinds ());
  json_object_set_array_member (root, "guides", ml_flow_guides ());
  text = ml_flow_json_object_text (root);
  json_object_unref (root);
  return text;
}
