/*
 * MLFlow: the flow file, and the functions of mlflow.h. The check and the
 * pipeline are made in mlflowplan.c, mlflowrun.c runs it.
 */
#include "mlflow-private.h"

#include <string.h>
#include <mlstream/mlutil.h>

#define BAD_FILE(...) g_set_error (error, ML_FLOW_ERROR, \
    ML_FLOW_ERROR_BAD_FILE, __VA_ARGS__)

static void
flow_node_free (gpointer p)
{
  FlowNode *n = p;
  g_free (n->id);
  g_free (n->type);
  g_clear_pointer (&n->set, json_object_unref);
  g_free (n);
}

static void
flow_wire_free (gpointer p)
{
  FlowWire *w = p;
  g_free (w->from);
  g_free (w->port);
  g_free (w->to);
  g_free (w);
}

/* ---- reading -------------------------------------------------------------- */

/* Element names are made from it: capitals are for our own additions. */
static gboolean
is_id (const gchar *s)
{
  return *s && *s != '-' &&
      strspn (s, "abcdefghijklmnopqrstuvwxyz0123456789_-") == strlen (s);
}

static const gchar *
text_member (JsonObject *o, const gchar *key)
{
  JsonNode *n = json_object_get_member (o, key);
  return n && JSON_NODE_HOLDS_VALUE (n) &&
      json_node_get_value_type (n) == G_TYPE_STRING ?
      json_node_get_string (n) : NULL;
}

static gboolean
only_keys (JsonObject *o, const gchar *const *keys, const gchar *what,
    GError **error)
{
  GList *members = json_object_get_members (o);
  gboolean ok = TRUE;

  for (GList *m = members; ok && m; m = m->next)
    if (!g_strv_contains (keys, m->data)) {
      BAD_FILE ("%s: unknown key \"%s\"", what, (gchar *) m->data);
      ok = FALSE;
    }
  g_list_free (members);
  return ok;
}

static FlowNode *
find_node (MLFlow *flow, const gchar *id)
{
  for (guint i = 0; i < flow->nodes->len; i++) {
    FlowNode *n = g_ptr_array_index (flow->nodes, i);
    if (g_str_equal (n->id, id))
      return n;
  }
  return NULL;
}

static gboolean
read_node (MLFlow *flow, JsonNode *json, guint i, GError **error)
{
  static const gchar *const keys[] = { "id", "type", "set", "off", NULL };
  gchar *what = g_strdup_printf ("node %u", i + 1);
  const gchar *id, *type;
  JsonObject *o;
  JsonNode *set, *off;
  FlowNode *n;
  gboolean ok = FALSE;

  if (!JSON_NODE_HOLDS_OBJECT (json)) {
    BAD_FILE ("%s: expected {\"id\": ..., \"type\": ..., \"set\": {...}}",
        what);
    goto out;
  }
  o = json_node_get_object (json);
  if (!only_keys (o, keys, what, error))
    goto out;
  id = text_member (o, "id");
  type = text_member (o, "type");
  set = json_object_get_member (o, "set");
  off = json_object_get_member (o, "off");
  if (!id || !is_id (id)) {
    BAD_FILE ("%s: id: expected small letters, digits, _ and -", what);
    goto out;
  }
  if (find_node (flow, id)) {
    BAD_FILE ("%s: there are two nodes with the id \"%s\"", what, id);
    goto out;
  }
  if (!type) {
    BAD_FILE ("%s (%s): type: expected a text", what, id);
    goto out;
  }
  if (set && !JSON_NODE_HOLDS_OBJECT (set)) {
    BAD_FILE ("%s (%s): set: expected {...}", what, id);
    goto out;
  }
  if (off && (!JSON_NODE_HOLDS_VALUE (off) ||
          json_node_get_value_type (off) != G_TYPE_BOOLEAN)) {
    BAD_FILE ("%s (%s): off: expected true or false", what, id);
    goto out;
  }
  n = g_new0 (FlowNode, 1);
  n->id = g_strdup (id);
  n->type = g_strdup (type);
  n->set = set ? json_object_ref (json_node_get_object (set)) :
      json_object_new ();
  n->off = off && json_node_get_boolean (off);
  g_ptr_array_add (flow->nodes, n);
  ok = TRUE;
out:
  g_free (what);
  return ok;
}

static gboolean
read_wire (MLFlow *flow, JsonNode *json, guint i, GError **error)
{
  JsonArray *a = JSON_NODE_HOLDS_ARRAY (json) ? json_node_get_array (json) :
      NULL;
  const gchar *end[2] = { NULL, NULL }, *colon;
  FlowWire *w;

  for (guint k = 0; a && json_array_get_length (a) == 2 && k < 2; k++) {
    JsonNode *n = json_array_get_element (a, k);
    if (JSON_NODE_HOLDS_VALUE (n) &&
        json_node_get_value_type (n) == G_TYPE_STRING)
      end[k] = json_node_get_string (n);
  }
  if (!end[0] || !end[1]) {
    BAD_FILE ("wire %u: expected [\"from\", \"to\"]", i + 1);
    return FALSE;
  }
  colon = strchr (end[0], ':');
  w = g_new0 (FlowWire, 1);
  w->from = colon ? g_strndup (end[0], colon - end[0]) : g_strdup (end[0]);
  w->port = colon ? g_strdup (colon + 1) : NULL;
  w->to = g_strdup (end[1]);
  g_ptr_array_add (flow->wires, w);
  return TRUE;
}

static gboolean
read_flow (MLFlow *flow, JsonNode *root, GError **error)
{
  static const gchar *const keys[] = { "version", "name", "nodes", "wires",
    "ui", NULL
  };
  JsonObject *o;
  JsonNode *v, *nodes, *wires;

  if (!root || !JSON_NODE_HOLDS_OBJECT (root)) {
    BAD_FILE ("not a flow file: expected {\"version\": 1, \"nodes\": [...], "
        "\"wires\": [...]}");
    return FALSE;
  }
  o = json_node_get_object (root);
  v = json_object_get_member (o, "version");
  if (!v || !JSON_NODE_HOLDS_VALUE (v) ||
      json_node_get_value_type (v) != G_TYPE_INT64) {
    BAD_FILE ("version: expected 1");
    return FALSE;
  }
  if (json_node_get_int (v) != 1) {
    BAD_FILE ("version %" G_GINT64_FORMAT ": this MLStream knows version 1",
        json_node_get_int (v));
    return FALSE;
  }
  if (!only_keys (o, keys, "flow", error))
    return FALSE;
  nodes = json_object_get_member (o, "nodes");
  wires = json_object_get_member (o, "wires");
  if (!nodes || !JSON_NODE_HOLDS_ARRAY (nodes)) {
    BAD_FILE ("nodes: expected a list");
    return FALSE;
  }
  if (wires && !JSON_NODE_HOLDS_ARRAY (wires)) {
    BAD_FILE ("wires: expected a list");
    return FALSE;
  }
  flow->name = g_strdup (text_member (o, "name"));
  for (guint i = 0; i < json_array_get_length (json_node_get_array (nodes));
      i++)
    if (!read_node (flow, json_array_get_element (json_node_get_array
                (nodes), i), i, error))
      return FALSE;
  for (guint i = 0; wires &&
      i < json_array_get_length (json_node_get_array (wires)); i++)
    if (!read_wire (flow, json_array_get_element (json_node_get_array
                (wires), i), i, error))
      return FALSE;
  return TRUE;
}

MLFlow *
ml_flow_new_from_json (const gchar *json, const gchar *dir, GError **error)
{
  MLFlow *flow;
  JsonParser *parser;
  GError *err = NULL;

  g_return_val_if_fail (json != NULL, NULL);
  flow = g_new0 (MLFlow, 1);
  flow->nodes = g_ptr_array_new_with_free_func (flow_node_free);
  flow->wires = g_ptr_array_new_with_free_func (flow_wire_free);
  flow->passwords = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
      g_free);
  flow->dir = dir ? g_canonicalize_filename (dir, NULL) :
      g_get_current_dir ();
  flow->show = ML_FLOW_SHOW_NOTHING;

  parser = json_parser_new_immutable ();
  if (!json_parser_load_from_data (parser, json, -1, &err)) {
    BAD_FILE ("not JSON: %s", err->message);
    g_error_free (err);
    g_clear_pointer (&flow, ml_flow_free);
  } else if (!read_flow (flow, json_parser_get_root (parser), error)) {
    g_clear_pointer (&flow, ml_flow_free);
  }
  g_object_unref (parser);
  return flow;
}

MLFlow *
ml_flow_new_from_file (const gchar *path, GError **error)
{
  gchar *text, *abs, *dir;
  GError *err = NULL;
  MLFlow *flow;

  g_return_val_if_fail (path != NULL, NULL);
  if (!g_file_get_contents (path, &text, NULL, error))
    return NULL;
  abs = g_canonicalize_filename (path, NULL);
  dir = g_path_get_dirname (abs);
  flow = ml_flow_new_from_json (text, dir, &err);
  if (err)
    g_propagate_prefixed_error (error, err, "%s: ", path);
  g_free (dir);
  g_free (abs);
  g_free (text);
  return flow;
}

void
ml_flow_free (MLFlow *flow)
{
  if (!flow)
    return;
  ml_flow_stop (flow);
  g_clear_pointer (&flow->run, ml_flow_run_free);
  g_ptr_array_unref (flow->nodes);
  g_ptr_array_unref (flow->wires);
  g_hash_table_destroy (flow->passwords);
  g_free (flow->name);
  g_free (flow->dir);
  g_free (flow->show_path);
  g_free (flow->watch);
  g_free (flow);
}

/* ---- checking ------------------------------------------------------------- */

static GPtrArray *
issues_new (void)
{
  return g_ptr_array_new_with_free_func (ml_flow_issue_free);
}

GPtrArray *
ml_flow_check (MLFlow *flow)
{
  GPtrArray *issues = issues_new ();
  FlowPlan *plan;

  g_return_val_if_fail (flow != NULL, issues);
  plan = ml_flow_plan (flow, -1, issues, NULL);
  if (plan)
    ml_flow_plan_free (plan);
  return issues;
}

gchar *
ml_flow_about (MLFlow *flow)
{
  GPtrArray *issues;
  JsonObject *about;
  FlowPlan *plan;
  gchar *text;

  g_return_val_if_fail (flow != NULL, NULL);
  issues = issues_new ();
  about = json_object_new ();
  plan = ml_flow_plan (flow, -1, issues, about);
  if (plan)
    ml_flow_plan_free (plan);
  text = ml_flow_json_object_text (about);
  json_object_unref (about);
  g_ptr_array_unref (issues);
  return text;
}

/* The first error, "node: setting: text". */
static void
set_error (GPtrArray *issues, GError **error)
{
  for (guint i = 0; i < issues->len; i++) {
    MLFlowIssue *s = g_ptr_array_index (issues, i);
    if (s->warning)
      continue;
    g_set_error (error, ML_FLOW_ERROR, ML_FLOW_ERROR_CHECK, "%s%s%s%s%s",
        s->node ? s->node : "", s->node ? ": " : "",
        s->setting ? s->setting : "", s->setting ? ": " : "", s->text);
    return;
  }
}

static FlowPlan *
plan_or_error (MLFlow *flow, gint only_source, gboolean tell, GError **error)
{
  GPtrArray *issues = issues_new ();
  FlowPlan *plan = ml_flow_plan (flow, only_source, issues, NULL);

  if (!plan)
    set_error (issues, error);
  for (guint i = 0; !plan && tell && flow->cb.issue && i < issues->len; i++)
    flow->cb.issue (g_ptr_array_index (issues, i), flow->cb_data);
  g_ptr_array_unref (issues);
  return plan;
}

gchar *
ml_flow_describe (MLFlow *flow, GError **error)
{
  FlowPlan *plan;
  gchar *text, *shown;

  g_return_val_if_fail (flow != NULL, NULL);
  plan = plan_or_error (flow, -1, FALSE, error);
  if (!plan)
    return NULL;
  text = ml_flow_plan_text (plan, flow->show, flow->show_path, FALSE);
  shown = ml_hide_passwords (text);
  g_free (text);
  ml_flow_plan_free (plan);
  return shown;
}

void
ml_flow_set_password (MLFlow *flow, const gchar *host, const gchar *password)
{
  g_return_if_fail (flow != NULL);
  if (password)
    g_hash_table_insert (flow->passwords, g_strdup (host ? host : ""),
        g_strdup (password));
  else
    g_hash_table_remove (flow->passwords, host ? host : "");
}

/* ---- running -------------------------------------------------------------- */

void
ml_flow_set_callbacks (MLFlow *flow, const MLFlowCallbacks *cb, gpointer data)
{
  g_return_if_fail (flow != NULL);
  g_return_if_fail (!ml_flow_is_running (flow));
  flow->cb = cb ? *cb : (MLFlowCallbacks) { NULL };
  flow->cb_data = data;
}

void
ml_flow_set_show (MLFlow *flow, MLFlowShow show, const gchar *path)
{
  g_return_if_fail (flow != NULL);
  g_return_if_fail (show != ML_FLOW_SHOW_FILE || path != NULL);
  g_return_if_fail (!ml_flow_is_running (flow));
  flow->show = show;
  g_free (flow->show_path);
  flow->show_path = g_strdup (path);
}

gboolean
ml_flow_is_running (MLFlow *flow)
{
  g_return_val_if_fail (flow != NULL, FALSE);
  return flow->run && ml_flow_run_is_going (flow->run);
}

static gboolean
start (MLFlow *flow, gint only_source, gdouble from_s, gdouble to_s,
    GError **error)
{
  FlowPlan *plan;

  if (ml_flow_is_running (flow)) {
    g_set_error (error, ML_FLOW_ERROR, ML_FLOW_ERROR_FAILED,
        "the flow is running");
    return FALSE;
  }
  g_clear_pointer (&flow->run, ml_flow_run_free);
  flow->only_source = only_source;
  plan = plan_or_error (flow, only_source, TRUE, error);
  if (!plan)
    return FALSE;
  return ml_flow_run_start (flow, plan, only_source >= 0, from_s, to_s,
      error);
}

gboolean
ml_flow_start (MLFlow *flow, GError **error)
{
  g_return_val_if_fail (flow != NULL, FALSE);
  return start (flow, -1, 0, 0, error);
}

gboolean
ml_flow_test (MLFlow *flow, guint source, gdouble from_s, gdouble to_s,
    GError **error)
{
  g_return_val_if_fail (flow != NULL, FALSE);
  if (source > G_MAXINT || !(from_s >= 0) || !(to_s > from_s)) {
    g_set_error (error, ML_FLOW_ERROR, ML_FLOW_ERROR_FAILED,
        "test: expected a source, and a start before the end");
    return FALSE;
  }
  return start (flow, (gint) source, from_s, to_s, error);
}

gdouble
ml_flow_get_length (MLFlow *flow)
{
  g_return_val_if_fail (flow != NULL, 0);
  return flow->run ? ml_flow_run_get_length (flow->run) : 0;
}

void
ml_flow_stop (MLFlow *flow)
{
  g_return_if_fail (flow != NULL);
  if (flow->run)
    ml_flow_run_stop (flow->run);
}

void
ml_flow_watch (MLFlow *flow, const gchar *node)
{
  g_return_if_fail (flow != NULL);
  g_free (flow->watch);
  flow->watch = g_strdup (node);
  if (flow->run)
    ml_flow_run_watch (flow->run, node);
}

gboolean
ml_flow_needs_restart (MLFlow *flow)
{
  FlowPlan *plan;
  gboolean same;

  g_return_val_if_fail (flow != NULL, FALSE);
  if (!ml_flow_is_running (flow))
    return FALSE;
  plan = plan_or_error (flow, flow->only_source, FALSE, NULL);
  if (!plan)
    return TRUE;
  same = ml_flow_run_update (flow->run, plan);
  ml_flow_plan_free (plan);
  return !same;
}

/* A flow that is still being built has errors elsewhere: only what is wrong
 * with the settings that were given counts then. */
static gboolean
is_about (const MLFlowIssue *s, const gchar *node, JsonObject *given)
{
  return !s->warning && g_strcmp0 (s->node, node) == 0 && s->setting &&
      json_object_has_member (given, s->setting);
}

gboolean
ml_flow_set (MLFlow *flow, const gchar *node, const gchar *json,
    GError **error)
{
  FlowNode *n;
  JsonNode *root;
  JsonObject *given, *old, *set;
  GList *keys;
  GPtrArray *issues;
  FlowPlan *plan;
  GError *err = NULL;
  gboolean running, ok = TRUE;

  g_return_val_if_fail (flow != NULL && node != NULL && json != NULL, FALSE);
  running = ml_flow_is_running (flow);
  n = find_node (flow, node);
  if (!n) {
    g_set_error (error, ML_FLOW_ERROR, ML_FLOW_ERROR_UNKNOWN_NODE,
        "there is no node \"%s\"", node);
    return FALSE;
  }
  root = json_from_string (json, &err);
  if (!root || !JSON_NODE_HOLDS_OBJECT (root)) {
    g_set_error (error, ML_FLOW_ERROR, ML_FLOW_ERROR_BAD_SETTING,
        "%s: settings are not a JSON object%s%s", node, err ? ": " : "",
        err ? err->message : "");
    g_clear_error (&err);
    g_clear_pointer (&root, json_node_unref);
    return FALSE;
  }

  given = json_node_get_object (root);
  old = n->set;
  set = json_object_new ();
  keys = json_object_get_members (old);
  for (GList *k = keys; k; k = k->next)
    json_object_set_member (set, k->data,
        json_node_copy (json_object_get_member (old, k->data)));
  g_list_free (keys);
  keys = json_object_get_members (given);
  for (GList *k = keys; k; k = k->next) {
    JsonNode *v = json_object_get_member (given, k->data);
    if (JSON_NODE_HOLDS_NULL (v))       /* back to the default */
      json_object_remove_member (set, k->data);
    else
      json_object_set_member (set, k->data, json_node_copy (v));
  }
  g_list_free (keys);

  n->set = set;
  issues = issues_new ();
  plan = ml_flow_plan (flow, running ? flow->only_source : -1, issues, NULL);
  if (!plan && running) {
    set_error (issues, error);
    ok = FALSE;
  }
  for (guint i = 0; ok && !plan && i < issues->len; i++) {
    MLFlowIssue *s = g_ptr_array_index (issues, i);
    if (is_about (s, node, given)) {
      g_set_error (error, ML_FLOW_ERROR, ML_FLOW_ERROR_CHECK, "%s: %s: %s",
          node, s->setting, s->text);
      ok = FALSE;
    }
  }
  if (ok) {
    json_object_unref (old);
    if (running)
      ml_flow_run_update (flow->run, plan);
  } else {
    json_object_unref (set);
    n->set = old;
  }
  if (plan)
    ml_flow_plan_free (plan);
  g_ptr_array_unref (issues);
  json_node_unref (root);
  return ok;
}
