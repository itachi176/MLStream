/*
 * Filter: lets the rows through that pass its tests.
 *
 *   {"all": "all", "if": [{"f": "name", "op": "=", "v": "car"},
 *                         {"f": "score", "op": ">=", "v": 0.7}]}
 */
#include "mlstream/mlflownode.h"

typedef struct {
  MLFlowNode parent;
  MLFlowRules *rules;
} MLFlowFilter;

typedef struct {
  MLFlowNodeClass parent_class;
} MLFlowFilterClass;

G_DEFINE_TYPE (MLFlowFilter, ml_flow_filter, ML_TYPE_FLOW_NODE);

static const MLFlowOption all_options[] = {
  {"all", "all of them"}, {"any", "one of them"}, {NULL, NULL}
};
static const MLFlowSetting settings[] = {
  {"if", "Keep a thing when", ML_FLOW_SETTING_JSON, "[]", .editor = "rules"},
  {"all", "Must pass", ML_FLOW_SETTING_PICK, "\"all\"",
      .options = all_options},
  {NULL}
};
static const MLFlowNodeInfo info = {
  "filter", "Filter", "Keep things that pass a test", NULL, settings,
  .group = "Rule"
};

static gboolean
filter_configure (MLFlowNode *node, JsonObject *set, GError **error)
{
  MLFlowFilter *self = (MLFlowFilter *) node;
  MLFlowRules *rules = ml_flow_rules_new (json_object_get_member (set, "if"),
      g_str_equal (json_object_get_string_member (set, "all"), "any"), TRUE,
      error);

  if (!rules)
    return FALSE;
  ml_flow_rules_free (self->rules);
  self->rules = rules;
  return TRUE;
}

static void
filter_process (MLFlowNode *node, MLFlowFrame *frame)
{
  MLFlowFilter *self = (MLFlowFilter *) node;

  for (guint i = 0; i < frame->rows->len; i++) {
    MLObjectMeta *row = g_ptr_array_index (frame->rows, i);
    if (!self->rules || ml_flow_rules_match (self->rules, frame, row))
      ml_flow_frame_pass_row (frame, row, 0);
  }
}

static void
filter_reads (MLFlowNode *node, GPtrArray *names)
{
  if (((MLFlowFilter *) node)->rules)
    ml_flow_rules_reads (((MLFlowFilter *) node)->rules, names);
}

static void
filter_finalize (GObject *object)
{
  ml_flow_rules_free (((MLFlowFilter *) object)->rules);
  G_OBJECT_CLASS (ml_flow_filter_parent_class)->finalize (object);
}

static void
ml_flow_filter_class_init (MLFlowFilterClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = filter_finalize;
  klass->parent_class.info = &info;
  klass->parent_class.configure = filter_configure;
  klass->parent_class.process = filter_process;
  klass->parent_class.reads = filter_reads;
}

static void
ml_flow_filter_init (MLFlowFilter *self)
{
  (void) self;
}
