/*
 * Everything that can be wrong with a flow, before it runs and while it runs:
 * one table with a code, a title, what to do about it and, when a program can
 * do it, the kind of repair. An app shows these texts and has none of its own.
 *
 * A repair (MLFlowIssue.fix) is a JSON object:
 *   {"do": "setting", "setting": "look"}        open this setting; without
 *                                               `setting`: the node;
 *                                               "line": of the code
 *   {"do": "value", "setting": "look", "value": ["car"], "say": "car"}
 *                                               null: back to the default
 *   {"do": "add", "type": "detect", "before": "track"}     ("after")
 *   {"do": "remove", "node": "b"}, {"do": "remove", "wire": ["a", "b"]}
 *   {"do": "wire", "from": "a:yes", "to": "b"}
 *   {"do": "on", "node": "a"}                   it is switched off
 *   {"do": "file", "setting": "v", "old": "road.mp4"}      choose another
 *   {"do": "folder", "path": "/a/b"}            make it
 *   {"do": "password", "source": 1}
 *   {"do": "again"}
 *   {"do": "guide", "about": "models", "run": "/a/export_deim.sh"}
 *                                               or python, gstreamer, app:
 *                                               one of the guides below
 */
#include "mlflow-private.h"

#include <string.h>

typedef struct {
  const gchar *code, *title, *help;
  const gchar *fix;             /* `do`, NULL: nothing that a program can do */
  const gchar *setting;         /* while it runs: what it is about, if the
                                 * node has it */
} Kind;

static const Kind kinds[] = {
  /* before it runs */
  {"no-source", "No video yet", "Every flow begins with a Source. Add one and "
      "choose a video or a camera.", "add"},
  {"many-sources", "More than one Source", "One Source can hold many videos "
      "and cameras. Put them all into the first one.", "remove"},
  {"many-shows", "More than one Show", "Connect everything to one Show.",
      "remove"},
  {"loop", "The wires go in a circle", "Images must go from Source to the "
      "end. Remove one of these wires.", "remove"},
  {"too-big", "The flow is too big", "A flow can have 64 outputs. Delete some "
      "nodes, or make two flows.", NULL},
  {"no-input", "Not connected", "Connect a node to the left side of this one.",
      "wire"},
  {"needs-things", "Needs a Detect", "This node works on things that were "
      "found. Put a Detect before it.", "add"},
  {"needs-id", "Needs a Track", "This node must know each thing again on the "
      "next image. Put a Track before it.", "add"},
  {"needs-text", "Needs a Read text", "This node works on text. Put a Read "
      "text before it.", "add"},
  {"name-twice", "Two values with one name", "Give this one another name.",
      "setting"},
  {"track-twice", "Two Tracks for the same things", "A thing can have one id. "
      "Delete one of the two Track nodes.", "remove"},
  {"two-crops", "Images from different places", "Some images are cut out and "
      "some are not. Use one model for each of them.", "setting"},
  {"unknown-value", "A value that nobody makes", "Choose one of the values "
      "that the nodes before this one make.", "setting"},
  {"unknown-node", "Unknown node", "This MLStream does not have this node. "
      "The flow may come from a newer one.", "remove"},
  {"unknown-setting", "Unknown setting", "This node does not have this "
      "setting. The flow may come from a newer MLStream.", "value"},
  {"bad-setting", "A setting is wrong", "Change the value.", "setting"},
  {"bad-wire", "A wire that leads nowhere", "Remove the wire.", "remove"},
  {"not-yet", "Does not work yet", "This comes in a later version. Choose "
      "something else.", "setting"},
  {"model-missing", "The model is not on this Mac", "Get the model once: the "
      "guide shows how.", "guide"},
  {"model-kind", "This model cannot be used here", "Choose another model, or "
      "another kind.", "setting", "m"},
  {"no-effect", "Leads to nothing", "Nobody sees what this node does. Connect "
      "it to the next node.", "setting"},
  {"file-missing", "The file is not there", "It was moved, renamed or deleted. "
      "Choose it again.", "file", "v"},
  {"choose-one", "Which one?", "There are two that fit. Choose one.",
      "setting"},
  {"empty", "Still empty", "This setting needs a value.", "setting"},
  {"folder-missing", "The folder is not there", "Make the folder, or save "
      "somewhere else.", "folder", "file"},
  {"cannot-write", "Cannot save there", "MLStream may not write to this place. "
      "Save somewhere else.", "setting", "file"},
  {"python-missing", "No Python on this Mac", "The Python node needs Python 3. "
      "The guide shows how to get it.", "guide"},

  /* while it runs */
  {"video-unreadable", "This video cannot be read", "MLStream reads H.264 and "
      "H.265 videos. Choose another file, or convert this one.", "file", "v"},
  {"no-video", "There is no video in this file", "It may be a sound file. "
      "Choose another one.", "file", "v"},
  {"camera-offline", "The camera does not answer", "Is it on, and in the same "
      "network? MLStream tries again by itself.", "setting", "url"},
  {"camera-password", "Wrong name or password", "Type in the password of the "
      "camera again.", "password", "url"},
  {"camera-address", "No video at this address", "The camera is there, but the "
      "last part of the address is wrong. Look it up in its manual.",
      "setting", "url"},
  {"camera-format", "The camera sends another format", "Switch the camera to "
      "H.264 or H.265.", "setting", "url"},
  {"test-range", "This part is not in the video", "Choose an earlier part.",
      "value"},
  {"model-load", "The model did not load", "The model may be damaged, or made "
      "for a newer macOS. Get it again, or choose another one.", "setting",
      "m"},
  {"model-run", "The model stopped", "Start again. If it happens again, choose "
      "another chip under More.", "again"},
  {"code-error", "An error in your code", "Read the message and the number of "
      "the line.", "setting", "code"},
  {"code-slow", "Your code takes too long", "An image may take 5 seconds. Do "
      "less for each image.", "setting", "code"},
  {"disk-full", "The disk is full", "Make some space, or save somewhere else.",
      "setting", "file"},
  {"send-failed", "Not everything was sent", "Is the address right, and does "
      "the other side answer?", "setting", "to"},
  {"stuck", "No images for 10 seconds", "Something takes very long. Wait, or "
      "start again.", "again"},
  {"engine-missing", "A part of MLStream is missing", "Install GStreamer "
      "again: the guide shows how.", "guide"},
  {"warning", "Please look at this", "The flow goes on.", "setting"},
  {"failed", "The flow stopped", "Start again. If it happens again, copy the "
      "details and send them to us.", "again"},
};

static const Kind *
find_kind (const gchar *code)
{
  for (guint i = 0; i < G_N_ELEMENTS (kinds); i++)
    if (g_str_equal (kinds[i].code, code))
      return &kinds[i];
  return NULL;
}

/* What a user has to do outside of an app, one step after the other. `run` is
 * for Terminal; THIS: the `run` of the repair. */
#define THIS "@"
typedef struct {
  const gchar *about, *title, *say;
  struct { const gchar *say, *run; } steps[4];
} Guide;

static const Guide guides[] = {
  {"models", "Get this model", "Models do not come with MLStream: each has a "
      "license of its own. You do this once for each model. It is free.", {
    {"Install uv, which brings the Python that is needed.", "brew install uv"},
    {"Get the model. The first one takes about 2 GB of tools with it, the "
        "next ones are quick.", THIS},
    {"Come back here. MLStream finds the model by itself."},
  }},
  {"python", "Get Python", "Your own code runs with Python 3.", {
    {"Install Python.", "brew install python"},
    {"Come back here. MLStream finds it by itself."},
  }},
  {"gstreamer", "Install GStreamer again", "GStreamer reads the videos and "
      "cameras. A part of it is missing or has changed.", {
    {"Install it again.", "brew reinstall gstreamer"},
    {"Quit MLStream and start it again."},
  }},
  {"app", "Install MLStream again", "Some of its own files are missing.", {
    {"Install MLStream again, then start it again."},
  }},
};

/* ---- issues --------------------------------------------------------------- */

static void
set_first_fix (MLFlowIssue *s, const Kind *k)
{
  if (!k || !k->fix)
    return;
  if (g_str_equal (k->code, "no-source"))
    ml_flow_issue_set_fix (s, k->fix, NULL, "type", "source", NULL);
  else if (g_str_equal (k->fix, "guide"))
    ml_flow_issue_set_fix (s, k->fix, NULL, "about",
        g_str_equal (k->code, "model-missing") ? "models" :
        g_str_equal (k->code, "python-missing") ? "python" : "gstreamer",
        NULL);
  else if (g_str_equal (k->fix, "remove"))
    ml_flow_issue_set_fix (s, s->node ? k->fix : NULL, NULL, "node",
        s->node, NULL);
  else if (g_str_equal (k->fix, "setting") || g_str_equal (k->fix, "file"))
    ml_flow_issue_set_fix (s, s->node ? k->fix : "again", NULL,
        s->setting ? "setting" : NULL, s->setting, NULL);
  else if (g_str_equal (k->fix, "again"))
    ml_flow_issue_set_fix (s, k->fix, NULL, NULL);
}

MLFlowIssue *
ml_flow_issue_new (const gchar *node, const gchar *setting,
    const gchar *code, gboolean warning, const gchar *format, ...)
{
  MLFlowIssue *s = g_new0 (MLFlowIssue, 1);
  const Kind *k = find_kind (code);
  va_list args;

  if (!k)
    g_critical ("no text for the code %s", code);
  s->node = g_strdup (node);
  s->setting = g_strdup (setting);
  s->code = g_intern_string (code);
  s->warning = warning;
  s->source = -1;
  va_start (args, format);
  s->text = g_strdup_vprintf (format, args);
  va_end (args);
  set_first_fix (s, k);
  return s;
}

void
ml_flow_issue_set_fix (MLFlowIssue *s, const gchar *what, JsonNode *value,
    ...)
{
  JsonObject *o;
  const gchar *key;
  va_list args;

  g_clear_pointer (&s->fix, g_free);
  if (!what)
    return;
  o = json_object_new ();
  json_object_set_string_member (o, "do", what);
  va_start (args, value);
  while ((key = va_arg (args, const gchar *)))
    json_object_set_string_member (o, key, va_arg (args, const gchar *));
  va_end (args);
  if (value)
    json_object_set_member (o, g_str_equal (what, "remove") ? "wire" :
        g_str_equal (what, "value") ? "value" : g_str_equal (what,
            "setting") ? "line" : "source", value);
  s->fix = ml_flow_json_object_text (o);
  json_object_unref (o);
}

void
ml_flow_issue_free (gpointer p)
{
  MLFlowIssue *s = p;

  g_free (s->node);
  g_free (s->setting);
  g_free (s->text);
  g_free (s->fix);
  g_free (s);
}

const gchar *
ml_flow_issue_setting (const gchar *code, const MLFlowNodeInfo *info)
{
  const Kind *k = find_kind (code);

  for (const MLFlowSetting *s = info ? info->settings : NULL; k &&
      k->setting && s && s->key; s++)
    if (g_str_equal (s->key, k->setting))
      return k->setting;
  return NULL;
}

/* For the catalog. */
JsonArray *
ml_flow_issue_kinds (void)
{
  JsonArray *a = json_array_new ();

  for (guint i = 0; i < G_N_ELEMENTS (kinds); i++) {
    JsonObject *o = json_object_new ();
    json_object_set_string_member (o, "code", kinds[i].code);
    json_object_set_string_member (o, "title", kinds[i].title);
    json_object_set_string_member (o, "help", kinds[i].help);
    json_array_add_object_element (a, o);
  }
  return a;
}

JsonArray *
ml_flow_guides (void)
{
  JsonArray *a = json_array_new ();

  for (guint i = 0; i < G_N_ELEMENTS (guides); i++) {
    JsonObject *o = json_object_new ();
    JsonArray *steps = json_array_new ();

    json_object_set_string_member (o, "about", guides[i].about);
    json_object_set_string_member (o, "title", guides[i].title);
    json_object_set_string_member (o, "say", guides[i].say);
    for (guint k = 0; k < G_N_ELEMENTS (guides[i].steps) &&
        guides[i].steps[k].say; k++) {
      JsonObject *step = json_object_new ();
      json_object_set_string_member (step, "say", guides[i].steps[k].say);
      if (guides[i].steps[k].run)
        json_object_set_string_member (step, "run", guides[i].steps[k].run);
      json_array_add_object_element (steps, step);
    }
    json_object_set_array_member (o, "steps", steps);
    json_array_add_object_element (a, o);
  }
  return a;
}

/* ---- errors of nodes ------------------------------------------------------- */

const gchar *
ml_flow_error_code (const GError *error, const gchar *other)
{
  if (error->domain == ML_FLOW_ERROR)
    switch ((MLFlowError) error->code) {
      case ML_FLOW_ERROR_FOLDER_MISSING:
        return "folder-missing";
      case ML_FLOW_ERROR_CANNOT_WRITE:
        return "cannot-write";
      case ML_FLOW_ERROR_DISK_FULL:
        return "disk-full";
      case ML_FLOW_ERROR_NO_PYTHON:
        return "python-missing";
      case ML_FLOW_ERROR_CODE:
        return "code-error";
      case ML_FLOW_ERROR_CODE_SLOW:
        return "code-slow";
      case ML_FLOW_ERROR_SEND:
        return "send-failed";
      case ML_FLOW_ERROR_BAD_SETTING:
        return "bad-setting";
      default:
        return other;
    }
  if (error->domain == G_FILE_ERROR)
    return error->code == G_FILE_ERROR_NOSPC ? "disk-full" : "cannot-write";
  return other;
}

/* ---- what was meant --------------------------------------------------------- */

/* How many letters are wrong, missing, too many or changed places, capitals
 * aside. */
static guint
distance (const gchar *a, const gchar *b)
{
  gsize n = strlen (b);
  guint *all = g_new (guint, 3 * (n + 1)), out;
  guint *row = all, *above = all + n + 1, *above2 = above + n + 1;

#define SAME(i, k) (g_ascii_tolower (a[i]) == g_ascii_tolower (b[k]))
  for (gsize k = 0; k <= n; k++)
    row[k] = (guint) k;
  for (gsize i = 1; a[i - 1]; i++) {
    guint *old = above2;
    above2 = above;
    above = row;
    row = old;
    row[0] = (guint) i;
    for (gsize k = 1; k <= n; k++) {
      row[k] = MIN (MIN (above[k], row[k - 1]) + 1, above[k - 1] +
          !SAME (i - 1, k - 1));
      if (i > 1 && k > 1 && SAME (i - 1, k - 2) && SAME (i - 2, k - 1))
        row[k] = MIN (row[k], above2[k - 2] + 1);
    }
  }
#undef SAME
  out = row[n];
  g_free (all);
  return out;
}

const gchar *
ml_flow_nearest_name (const gchar *name, const gchar *const *names)
{
  guint best = (guint) MAX (strlen (name) / 3, 1) + 1;
  const gchar *found = NULL;

  for (; names && *names; names++) {
    guint d = **names ? distance (name, *names) : G_MAXUINT;
    if (d < best) {
      best = d;
      found = *names;
    }
  }
  return found;
}
