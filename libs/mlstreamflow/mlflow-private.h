/*
 * Inside libmlstreamflow (and for mlstream-app: the runner). Not installed.
 */
#ifndef __ML_FLOW_PRIVATE_H__
#define __ML_FLOW_PRIVATE_H__

#include <gst/gst.h>

#include "mlstream/mlflow.h"
#include "mlstream/mlflownode.h"

G_BEGIN_DECLS

/* ---- JSON (mlflowjson.c) ------------------------------------------------- */

/* Compact text, with numbers as people write them: 0.4, not
 * 0.40000000000000002. */
gchar *ml_flow_json_text (JsonNode *node);
gchar *ml_flow_json_object_text (JsonObject *object);
void ml_flow_json_append_number (GString *s, gdouble number);
void ml_flow_json_append_string (GString *s, const gchar *text);

/* Values that nodes in `nodes` made on this image (row NULL) or row; a row
 * also has its name, box and score, its id if some node gave one (`id`) and,
 * found inside another one, its parent. `raw`: the box as it was found. */
JsonObject *ml_flow_json_values (const MLFrameMeta *frame,
    const MLObjectMeta *row, guint64 nodes, gboolean id, gboolean raw);

/* ---- settings and node types (mlflownode.c, mlflowtypes.c) --------------- */

gboolean ml_flow_setting_check (const MLFlowSetting *setting, JsonNode *value,
    GError **error);
/* Also those that are elements of their own: source, detect, crop, ... */
const MLFlowNodeInfo *ml_flow_find_type (const gchar *type);
/* A node of the plan that is not built yet. */
gboolean ml_flow_type_is_planned (const gchar *type);

/* ---- a flow (mlflow.c) --------------------------------------------------- */

typedef struct {
  gchar *from, *port, *to;      /* port NULL: the only one */
} FlowWire;

typedef struct {
  gchar *id, *type;
  JsonObject *set;              /* as in the file */
} FlowNode;

typedef struct _FlowRun FlowRun;

struct _MLFlow {
  gchar *name, *dir;
  GPtrArray *nodes;             /* FlowNode */
  GPtrArray *wires;             /* FlowWire */
  GHashTable *passwords;        /* host or "" -> password */

  MLFlowCallbacks cb;
  gpointer cb_data;
  MLFlowShow show;
  gchar *show_path;
  gchar *watch;
  FlowRun *run;                 /* NULL: not started */
  gint only_source;             /* run: a test of this one, -1: all */
};

/* ---- the plan: check and build (mlflowplan.c) ---------------------------- */

typedef struct {
  gchar *factory, *name;
  GPtrArray *props;             /* name, value, name, value, ... */
  gint node;                    /* index in FlowPlan.nodes */
  gboolean queue;               /* a thread of its own from here on */
  guint source;                 /* mlurisrcbin: its number */
} FlowElement;

typedef struct {
  gchar *id;
  const MLFlowNodeInfo *info;
  gint port;                    /* first output port, -1: none */
  guint64 in;                   /* marks that come in; 0: Source */
  guint64 upstream;             /* ports of the nodes before it */
  guint64 out;                  /* marks of what goes out */
  gboolean has_id;              /* a Track is before it, or it is one */
  gboolean is_model;
} FlowPlanNode;

typedef struct {
  GArray *nodes;                /* FlowPlanNode, in the order of the chain */
  GPtrArray *sources;           /* FlowElement */
  GPtrArray *chain;             /* FlowElement, up to the last node */
  GPtrArray *show;              /* FlowElement, mltiler and mlosd; may be
                                 * empty */
  gboolean live, loop;
  guint n_sources;
  gint chain_source;            /* Source: its index in nodes */
} FlowPlan;

/* Fills `issues`. NULL if there are errors. only_source: a test, -1: all. */
FlowPlan *ml_flow_plan (MLFlow *flow, gint only_source, GPtrArray *issues);
void ml_flow_plan_free (FlowPlan *plan);
/* For gst_parse_launch (). */
gchar *ml_flow_plan_text (const FlowPlan *plan, MLFlowShow show,
    const gchar *path, gboolean fast);
MLFlowIssue *ml_flow_issue_new (const gchar *node, const gchar *setting,
    const gchar *code, gboolean warning, const gchar *format, ...)
    G_GNUC_PRINTF (5, 6);
void ml_flow_issue_free (gpointer issue);

/* ---- running (mlflowrun.c) ------------------------------------------------ */

/* Takes over the plan. */
gboolean ml_flow_run_start (MLFlow *flow, FlowPlan *plan, gboolean test,
    gdouble from_s, gdouble to_s, GError **error);
void ml_flow_run_stop (FlowRun *run);
void ml_flow_run_free (FlowRun *run);
gboolean ml_flow_run_is_going (FlowRun *run);
void ml_flow_run_watch (FlowRun *run, const gchar *node);
/* Properties that differ from what runs are set. FALSE: some need another
 * start. */
gboolean ml_flow_run_update (FlowRun *run, const FlowPlan *plan);

/* ---- a pipeline from start to end (mlrunner.c), also for mlstream-app ---- */

typedef struct _MLRunner MLRunner;

typedef enum {
  ML_RUNNER_EOS,
  ML_RUNNER_ERROR,
  ML_RUNNER_TIMEOUT,            /* no EOS ten seconds after it was asked for */
} MLRunnerEnd;

typedef struct {
  void (*error) (GstObject *src, const GError *error, const gchar *debug,
      gpointer data);
  void (*warning) (GstObject *src, const GError *error, const gchar *debug,
      gpointer data);
  /* Every other message. */
  void (*message) (GstMessage *msg, gpointer data);
  /* Everything has been played. TRUE: it goes on (a seek). May be NULL. */
  gboolean (*again) (gpointer data);
  void (*tick) (gpointer data);
  void (*ended) (MLRunnerEnd why, gpointer data);       /* once */
} MLRunnerEvents;

/* The events come in the thread-default main context. tick_s 0: none.
 * count_at: element whose pictures are counted at its pad count_pad, NULL:
 * none. */
MLRunner *ml_runner_new (GstElement *pipeline, const MLRunnerEvents *events,
    gpointer data, guint tick_s, const gchar *count_at,
    const gchar *count_pad);
/* FALSE after an `error` (src may be NULL then); `ended` does not come. */
gboolean ml_runner_play (MLRunner *runner, GstState state);
/* Lets the pictures on the way finish, then `ended`. From the thread of the
 * events. */
void ml_runner_finish (MLRunner *runner);
/* Stops the pipeline. */
void ml_runner_free (MLRunner *runner);

/* Pictures of each source so far. */
guint64 ml_runner_get_count (MLRunner *runner, guint source);
/* "**PERF:  30.00 (29.98)  ...   | 60.0 fps total" since the last call, or
 * of the whole run. */
gchar *ml_runner_perf_text (MLRunner *runner, guint n_sources,
    gboolean total);

/* Find the mlstream plugin next to this executable (build tree, install
 * prefix, binary package) when GST_PLUGIN_PATH doesn't already have it.
 * Before gst_init (). */
void ml_runner_find_plugin (void);

G_END_DECLS

#endif /* __ML_FLOW_PRIVATE_H__ */
