/*
 * The first node of the chain, made with Source: mlstreammux knows nothing of
 * marks, so this one marks every image. Two models wired to Source then do
 * not see each other's things.
 */
#include "mlstream/mlflownode.h"

typedef struct {
  MLFlowNode parent;
} MLFlowBegin;

typedef struct {
  MLFlowNodeClass parent_class;
} MLFlowBeginClass;

G_DEFINE_TYPE (MLFlowBegin, ml_flow_begin, ML_TYPE_FLOW_NODE);

static const MLFlowNodeInfo info = {
  "begin", "Begin", "Marks the images of Source", NULL, NULL
};

static void
begin_process (MLFlowNode *node, MLFlowFrame *frame)
{
  (void) node;
  ml_flow_frame_pass_rows (frame, 0);
}

static void
ml_flow_begin_class_init (MLFlowBeginClass *klass)
{
  klass->parent_class.info = &info;
  klass->parent_class.process = begin_process;
}

static void
ml_flow_begin_init (MLFlowBegin *self)
{
  (void) self;
}
