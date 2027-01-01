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

/* Seconds, to the millisecond. */
gdouble ml_flow_seconds (GstClockTime t);

/* ---- what nodes remember (mlflowkeep.c) ----------------------------------- */

/* Values whose names begin with a dot are between nodes, never shown.
 * EVENT: ml_flow_frame_event (). QUIET, on a frame: the numbers that this node
 * made go up all the time, a change is nothing to tell. */
#define ML_FLOW_EVENT (g_quark_from_static_string (".event"))
#define ML_FLOW_QUIET (g_quark_from_static_string (".quiet"))
#define ML_FLOW_PICTURE (g_quark_from_static_string ("picture"))

/* The node may use values of these ports. */
gboolean ml_flow_can_see (const MLFlowFrame *frame, const MLValue *value);
/* "Door crossed": the names that Line gives to a crossing. */
gboolean ml_flow_is_crossing (GQuark name);
/* The row or, for a thing inside another one, the nearest that has an id. */
MLObjectMeta *ml_flow_owner (MLObjectMeta *row);

/* Where a thing is, 0..1 of the source's own picture: the middle of its lower
 * edge, or of the box. */
MLFlowPoint ml_flow_row_place (const MLFrameMeta *frame,
    const MLObjectMeta *row, gboolean middle);

/* Something about each thing: known by its source, the Detect node that found
 * it, and its id (two Tracks both begin with 1). Entries begin with this. */
typedef struct {
  guint source, node;
  guint64 id;
  gint64 seen;                  /* number of the last image */
} MLFlowThing;

typedef struct _MLFlowThings MLFlowThings;
typedef void (*MLFlowThingFunc) (gpointer thing, gpointer data);

MLFlowThings *ml_flow_things_new (gsize size, GDestroyNotify clear);
void ml_flow_things_free (MLFlowThings *things);
/* NULL if it is new and not to be made. It counts as seen on this image. */
gpointer ml_flow_things_get (MLFlowThings *things, const MLFrameMeta *frame,
    guint node, guint64 id, gboolean make);
/* Forget those not seen for more than `age` images, after `gone`. */
void ml_flow_things_age (MLFlowThings *things, const MLFrameMeta *frame,
    guint age, MLFlowThingFunc gone, gpointer data);
void ml_flow_things_forget (MLFlowThings *things, guint source);
void ml_flow_things_each (MLFlowThings *things, MLFlowThingFunc func,
    gpointer data);
/* When nobody says how long a lost id can come back. */
#define ML_FLOW_LONG_GONE 1000

/* Copies of values, the last one of each name. */
typedef struct _MLFlowKept MLFlowKept;
MLFlowKept *ml_flow_kept_new (void);
void ml_flow_kept_free (MLFlowKept *kept);
/* Those that the node can see on the row, or on the frame (NULL). */
void ml_flow_kept_take (MLFlowKept *kept, const MLFlowFrame *frame,
    const MLObjectMeta *row);
void ml_flow_kept_put (const MLFlowKept *kept, MLFrameMeta *frame,
    MLObjectMeta *row, guint port);

/* The last image of each source, for results that come after it. */
typedef struct _MLFlowLast MLFlowLast;
MLFlowLast *ml_flow_last_new (void);
void ml_flow_last_free (MLFlowLast *last);
void ml_flow_last_take (MLFlowLast *last, const MLFlowFrame *frame);
void ml_flow_last_forget (MLFlowLast *last, guint source);
/* A frame like it in `late`, with the mark of `port`, made on first use.
 * NULL: no image of this source yet, or `late` is full. */
MLFrameMeta *ml_flow_last_frame (MLFlowLast *last, guint source,
    MLBatchMeta *late, guint port);

/* ---- what Save and Send write (mlflowrows.c) ------------------------------ */

/* {"time": ..., "video_time": 62.1, "source": 0, "image": 1863, "name": ...}.
 * row NULL: only what is known about the image. */
JsonObject *ml_flow_row_json (const MLFlowFrame *frame, MLObjectMeta *row);

typedef struct _MLFlowNews MLFlowNews;
MLFlowNews *ml_flow_news_new (void);
void ml_flow_news_free (MLFlowNews *news);
void ml_flow_news_forget (MLFlowNews *news, guint source);
/* The rows to write (NULL in `out`: a line about the image). Not `change`:
 * all of them. */
void ml_flow_news_pick (MLFlowNews *news, const MLFlowFrame *frame,
    gboolean change, GPtrArray *out);

/* ---- pictures (mlflowpicture.c) ------------------------------------------- */

/* A copy of a part (NULL: all) of the picture; NULL if nothing of it is
 * inside. Pictures of the pipeline are used again and must not be kept. */
CVPixelBufferRef ml_flow_picture_copy (CVPixelBufferRef from,
    const MLRect *part);
/* The same, one that other processes can see (an IOSurface). */
CVPixelBufferRef ml_flow_picture_copy_shared (CVPixelBufferRef from,
    const MLRect *part);
/* The source's own picture, without the bars beside it. */
MLRect ml_flow_picture_area (const MLFrameMeta *frame);
gboolean ml_flow_picture_save (CVPixelBufferRef picture, const gchar *path,
    GError **error);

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
  gboolean off;                 /* as if it was not there */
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

/* ---- what is wrong (mlflowissues.c) ---------------------------------------- */

/* With the repair that fits the code; `code` must be in the table. */
MLFlowIssue *ml_flow_issue_new (const gchar *node, const gchar *setting,
    const gchar *code, gboolean warning, const gchar *format, ...)
    G_GNUC_PRINTF (5, 6);
void ml_flow_issue_free (gpointer issue);
/* Another repair: `what` is its "do", then name, text, name, text, ..., NULL.
 * value (taken): "value"; the line of the code to open; the two ends of a wire to remove; for a file or a
 * password, the number of the source. */
void ml_flow_issue_set_fix (MLFlowIssue *issue, const gchar *what,
    JsonNode *value, ...) G_GNUC_NULL_TERMINATED;
/* The setting of this node that such an error is about, or NULL. */
const gchar *ml_flow_issue_setting (const gchar *code,
    const MLFlowNodeInfo *info);
JsonArray *ml_flow_issue_kinds (void);
/* What to do outside of an app, for the repair "guide". */
JsonArray *ml_flow_guides (void);
/* The one of `names` that was meant, if one is near; NULL: none. */
const gchar *ml_flow_nearest_name (const gchar *name,
    const gchar *const *names);

/* NULL: there is none (nodes/python.c). */
gchar *ml_flow_find_python (void);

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
  gboolean cuts;                /* Crop: of each thing, with room around it */
  gdouble pad;                  /* part of its size */
  MLFlowPlaces *area;           /* or this; NULL: each thing */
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

/* Fills `issues`. NULL if there are errors. only_source: a test, -1: all.
 * about: NULL, or what ml_flow_about () says about each node. */
FlowPlan *ml_flow_plan (MLFlow *flow, gint only_source, GPtrArray *issues,
    JsonObject *about);
void ml_flow_plan_free (FlowPlan *plan);
/* For gst_parse_launch (). */
gchar *ml_flow_plan_text (const FlowPlan *plan, MLFlowShow show,
    const gchar *path, gboolean fast);

/* ---- running (mlflowrun.c) ------------------------------------------------ */

/* Takes over the plan. */
gboolean ml_flow_run_start (MLFlow *flow, FlowPlan *plan, gboolean test,
    gdouble from_s, gdouble to_s, GError **error);
void ml_flow_run_stop (FlowRun *run);
void ml_flow_run_free (FlowRun *run);
gboolean ml_flow_run_is_going (FlowRun *run);
gdouble ml_flow_run_get_length (FlowRun *run);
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
  /* details: NULL, or what the element adds for programs. */
  void (*error) (GstObject *src, const GError *error, const gchar *debug,
      const GstStructure *details, gpointer data);
  void (*warning) (GstObject *src, const GError *error, const gchar *debug,
      const GstStructure *details, gpointer data);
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

/* What an output node has done, and the newest rows of it. */
typedef struct {
  guint64 count, said;
  gint64 t_said;
  GQueue rows;                  /* JsonObject *, a few */
} FlowDone;
void ml_flow_done_add (FlowDone *d, JsonObject *row);
/* NULL: nothing new. key: "file" or "to". */
gchar *ml_flow_done_say (FlowDone *d, const gchar *key, const gchar *where);
void ml_flow_done_clear (FlowDone *d);

G_END_DECLS

#endif /* __ML_FLOW_PRIVATE_H__ */
