/*
 * If: sends the whole frame, with all its rows, to "yes" or "no".
 *
 *   {"if": [{"f": "car", "op": ">=", "v": 5}]}      five cars or more
 *
 * The tests are about the frame: values such as "Gate in", "things", or the
 * name of a kind of thing for how many of them came in.
 */
#include "mlstream/mlflownode.h"

enum { PORT_YES, PORT_NO };

typedef struct {
  MLFlowNode parent;
  MLFlowRules *rules;
} MLFlowIf;

typedef struct {
  MLFlowNodeClass parent_class;
} MLFlowIfClass;

G_DEFINE_TYPE (MLFlowIf, ml_flow_if, ML_TYPE_FLOW_NODE);

static const gchar *const ports[] = { "yes", "no", NULL };
static const MLFlowOption all_options[] = {
  {"all", "all of them"}, {"any", "one of them"}, {NULL, NULL}
};
static const MLFlowSetting settings[] = {
  {"if", "Yes when", ML_FLOW_SETTING_JSON, "[]", .editor = "rules"},
  {"all", "Must pass", ML_FLOW_SETTING_PICK, "\"all\"",
      .options = all_options},
  {NULL}
};
static const MLFlowNodeInfo info = {
  "if", "If", "Go one way or the other", ports, settings,
  .group = "Rule", .flags = ML_FLOW_NODE_ABOUT_IMAGE
};

static gboolean
if_configure (MLFlowNode *node, JsonObject *set, GError **error)
{
  MLFlowIf *self = (MLFlowIf *) node;
  MLFlowRules *rules = ml_flow_rules_new (json_object_get_member (set, "if"),
      g_str_equal (json_object_get_string_member (set, "all"), "any"), FALSE,
      error);

  if (!rules)
    return FALSE;
  ml_flow_rules_free (self->rules);
  self->rules = rules;
  return TRUE;
}

static void
if_process (MLFlowNode *node, MLFlowFrame *frame)
{
  MLFlowIf *self = (MLFlowIf *) node;
  guint out = !self->rules || ml_flow_rules_match (self->rules, frame,
      NULL) ? PORT_YES : PORT_NO;

  ml_flow_frame_pass (frame, out);
  ml_flow_frame_pass_rows (frame, out);
}

static void
if_reads (MLFlowNode *node, GPtrArray *names)
{
  if (((MLFlowIf *) node)->rules)
    ml_flow_rules_reads (((MLFlowIf *) node)->rules, names);
}

static void
if_finalize (GObject *object)
{
  ml_flow_rules_free (((MLFlowIf *) object)->rules);
  G_OBJECT_CLASS (ml_flow_if_parent_class)->finalize (object);
}

static void
ml_flow_if_class_init (MLFlowIfClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = if_finalize;
  klass->parent_class.info = &info;
  klass->parent_class.configure = if_configure;
  klass->parent_class.process = if_process;
  klass->parent_class.reads = if_reads;
}

static void
ml_flow_if_init (MLFlowIf *self)
{
  (void) self;
}
