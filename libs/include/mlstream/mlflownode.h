/*
 * Nodes of a flow: small jobs on metadata between the models (keep some
 * objects, decide, count, save). Abstract GObject class and a registry, like
 * MLInferTask (mlinfertask.h): one file per node in libs/mlstreamflow/nodes/,
 * and an application can register its own. The mlnode element runs one node.
 *
 * What a node must do is written in docs/FLOW_CONTRACT.md. In short:
 *   - a row is an object (MLObjectMeta) that has the mark of a wired port;
 *   - a node never removes rows, it marks those that go on;
 *   - what it finds out becomes a named value on the row or the frame.
 */
#ifndef __ML_FLOW_NODE_H__
#define __ML_FLOW_NODE_H__

#include <CoreVideo/CoreVideo.h>
#include <glib-object.h>
#include <json-glib/json-glib.h>
#include <mlstream/mlbatchmeta.h>

G_BEGIN_DECLS

/* ---- errors ------------------------------------------------------------- */

#define ML_FLOW_ERROR (ml_flow_error_quark ())
GQuark ml_flow_error_quark (void);

typedef enum {
  ML_FLOW_ERROR_BAD_SETTING,
  ML_FLOW_ERROR_UNKNOWN_SETTING,
  ML_FLOW_ERROR_UNKNOWN_NODE,
  ML_FLOW_ERROR_BAD_FILE,       /* not a flow file */
  ML_FLOW_ERROR_CHECK,          /* the flow has errors (ml_flow_check) */
  ML_FLOW_ERROR_FAILED,         /* it did not start */
  /* of a node that runs: each is an issue with its own code */
  ML_FLOW_ERROR_FOLDER_MISSING,
  ML_FLOW_ERROR_CANNOT_WRITE,
  ML_FLOW_ERROR_DISK_FULL,
  ML_FLOW_ERROR_NO_PYTHON,
  ML_FLOW_ERROR_CODE,           /* the user's own code */
  ML_FLOW_ERROR_CODE_SLOW,
  ML_FLOW_ERROR_SEND,           /* the other side did not take it */
} MLFlowError;

/* The code of an MLFlowIssue for it ("disk-full"); `other` if it has none. */
const gchar *ml_flow_error_code (const GError *error, const gchar *other);

/* ---- description of a node ---------------------------------------------- */

typedef enum {
  ML_FLOW_SETTING_PICK,         /* one of `options` */
  ML_FLOW_SETTING_NUMBER,       /* min..max */
  ML_FLOW_SETTING_TEXT,
  ML_FLOW_SETTING_ON,           /* true | false */
  ML_FLOW_SETTING_JSON,         /* anything else: the node checks it */
} MLFlowSettingType;

typedef struct {
  const gchar *value;
  const gchar *label;
  gboolean later;               /* planned: an error for now */
  const gchar *note;            /* one more sentence, or NULL */
} MLFlowOption;

/* The only description of a setting: values are checked against it, and an
 * application draws its settings panel from it. */
typedef struct {
  const gchar *key;             /* NULL ends the list */
  const gchar *label;
  MLFlowSettingType type;
  /* default, as JSON: "3", "\"all\"", "[]"; "null": the node decides */
  const gchar *def;
  /* NUMBER; step >= 1: whole numbers. line, area, box: how many points */
  gdouble min, max, step;
  const gchar *unit;
  /* PICK: all there are. TEXT, JSON: what it may be, too. Ends with a NULL
   * value. */
  const MLFlowOption *options;
  const gchar *only;            /* "from=file": used with this value only */
  gboolean more;                /* rarely changed: under "More settings" */
  gboolean restart;             /* a running flow must start again for it */
  /* Not for people: the flow fills it in ("columns" of Save). */
  gboolean hidden;
  /* TEXT and JSON: what an application shows instead of a line of text.
   *   files, cameras   lists of Source       model    a name or a file
   *   labels           names of the model    node     a Detect before it
   *   line, area, box  points on the image   rules    tests on values
   *   value            the name of a value   name     a name for a value
   *   save             a file to write       code     a program
   *   outputs          names and types of values */
  const gchar *editor;
  const MLFlowOption *kinds;    /* model: "kind" of a file; NULL: no kinds */
} MLFlowSetting;

typedef enum {
  ML_FLOW_NODE_NEEDS_THINGS = 1 << 0,   /* a Detect before it */
  ML_FLOW_NODE_NEEDS_ID = 1 << 1,       /* a Track */
  ML_FLOW_NODE_NEEDS_TEXT = 1 << 2,     /* a Read text */
  ML_FLOW_NODE_ABOUT_IMAGE = 1 << 3,    /* decides for whole images */
  ML_FLOW_NODE_IS_OUTPUT = 1 << 4,      /* shows, saves or sends */
  ML_FLOW_NODE_PICKS_IMAGES = 1 << 5,   /* one port, but an image goes on
                                         * only if the node says so */
  ML_FLOW_NODE_FOR_SHOW = 1 << 6,       /* Show draws its values on things
                                         * even when it is not wired to it */
} MLFlowNodeFlags;

typedef struct {
  const gchar *type;            /* "filter", as in the flow file */
  const gchar *title;           /* "Filter" */
  const gchar *say;             /* one line on what it does */
  const gchar *const *ports;    /* names of the output ports; NULL: one */
  const MLFlowSetting *settings;
  const gchar *group;           /* "Rule", for the list of nodes in an app */
  MLFlowNodeFlags flags;
  /* "line" or "zone": Show draws the settings `name` and `at` */
  const gchar *shape;
} MLFlowNodeInfo;

/* A value that a node makes. */
typedef struct {
  gchar *name;
  MLValueType type;
  gboolean on_image;            /* of the image, not of a row */
  gboolean groups;              /* also "<name> car", "<name> truck", ... */
  const gchar *const *words;    /* static: all that a text can be, or NULL */
} MLFlowValueInfo;

guint ml_flow_node_info_get_n_ports (const MLFlowNodeInfo *info);

/* ---- what a node works on ----------------------------------------------- */

typedef struct {
  MLFrameMeta *meta;
  /* The picture. NULL for late rows: results sent after the last picture. */
  CVPixelBufferRef pixels;
  GstClockTime running_time;    /* of the batch; NONE if unknown */
  GstClockTime video_time;      /* since the source began; NONE if unknown */
  gint64 wall_time;             /* us since 1970, live sources; else 0 */
  GPtrArray *rows;              /* MLObjectMeta that came in; read-only */
  guint port;                   /* first output port of this node */
  guint64 upstream;             /* ports of all nodes before it; 0: any */
} MLFlowFrame;

/* Let the frame, a row or all rows out at port `out` (0: first). The frame
 * goes out by itself at the only port of a node; one with several ports, or
 * with ML_FLOW_NODE_PICKS_IMAGES, decides. */
void ml_flow_frame_pass (MLFlowFrame *frame, guint out);
void ml_flow_frame_pass_row (MLFlowFrame *frame, MLObjectMeta *row,
    guint out);
void ml_flow_frame_pass_rows (MLFlowFrame *frame, guint out);

/* A value by name: of the row (built in: name, score, x, y, width, height,
 * id, in pixels of the source), else of its parent, else of the frame. Only
 * what nodes before this one made. With `of_parent` the search starts at the
 * parent. "text score" is how sure the value "text" is. */
gboolean ml_flow_frame_get_value (const MLFlowFrame *frame,
    const MLObjectMeta *row, GQuark name, gboolean of_parent,
    MLValue *value);
/* A number or text about the whole frame: a value of the frame, "things"
 * (rows that came in) or how many of them have this name. FALSE: none. */
gboolean ml_flow_frame_get_total (const MLFlowFrame *frame, GQuark name,
    MLValue *value);

/* Something has happened, now and not on the next image: `what` is the name of
 * the value that says it ("Door crossed"). Save and Send write it whatever
 * they wrote before. row NULL: about the image. */
void ml_flow_frame_event (MLFlowFrame *frame, MLObjectMeta *row,
    const gchar *what);

/* Pipeline pixels -> pixels of the source's own picture, which mlstreammux
 * scaled with enable-padding. */
MLRect ml_flow_rect_to_source (const MLFrameMeta *frame, const MLRect *rect);

/* ---- places on the picture ----------------------------------------------- */

/* 0..1 of the width and height of the source's own picture. */
typedef struct {
  gfloat x, y;
} MLFlowPoint;

/* Points for each source (lines, zones, crop areas), as in a flow file:
 *   {"*": [[0.1, 0.5], [0.9, 0.5]], "2": [[0, 0.3], [1, 0.4]]}
 * "*" is for the sources without points of their own. */
typedef struct _MLFlowPlaces MLFlowPlaces;

MLFlowPlaces *ml_flow_places_new (JsonNode *at, guint min_points,
    guint max_points, GError **error);
MLFlowPlaces *ml_flow_places_ref (MLFlowPlaces *places);
void ml_flow_places_unref (MLFlowPlaces *places);
/* NULL: this source has none. */
const MLFlowPoint *ml_flow_places_get (const MLFlowPlaces *places,
    guint source_id, guint *n_points);

/* In pixels of the surface the frame is on, also after mltiler. */
MLFlowPoint ml_flow_point_to_frame (const MLFrameMeta *frame,
    MLFlowPoint point);

/* ---- the class ---------------------------------------------------------- */

#define ML_TYPE_FLOW_NODE (ml_flow_node_get_type ())
G_DECLARE_DERIVABLE_TYPE (MLFlowNode, ml_flow_node, ML, FLOW_NODE, GObject)

#define ML_FLOW_ALL_SOURCES G_MAXUINT

/* No two of these run at the same time for one node. */
struct _MLFlowNodeClass {
  GObjectClass parent_class;

  const MLFlowNodeInfo *info;   /* required */

  /* All settings of `info`, checked, defaults filled in. Can be called again
   * while the flow runs. On error the node keeps what it had. */
  gboolean (*configure) (MLFlowNode *self, JsonObject *settings,
      GError **error);
  void (*process) (MLFlowNode *self, MLFlowFrame *frame);     /* required */
  /* The source starts again, or ML_FLOW_ALL_SOURCES: forget it. */
  void (*reset) (MLFlowNode *self, guint source_id);
  /* No more pictures. Results still held become rows of frames added to
   * `late`, marked by the node with `port`. */
  void (*finish) (MLFlowNode *self, MLBatchMeta *late, guint port);
  /* With the settings it has: the values it makes (ml_flow_values_add) and
   * the names of those it reads (gchar *). For the check of a flow. */
  void (*gives) (MLFlowNode *self, GArray *values);
  void (*reads) (MLFlowNode *self, GPtrArray *names);
  /* Files, threads, other programs: only when a flow runs, not when it is
   * checked. After configure, before the first image; stop also after a start
   * that failed. */
  gboolean (*start) (MLFlowNode *self, GError **error);
  void (*stop) (MLFlowNode *self);
  /* With the settings it has: more of ML_FLOW_NODE_NEEDS_*. */
  MLFlowNodeFlags (*needs) (MLFlowNode *self);

  /*< private >*/
  gpointer _reserved[8];
};

const MLFlowNodeInfo *ml_flow_node_get_info (MLFlowNode *self);
/* Settings as in the flow file; NULL or missing keys: defaults. */
gboolean ml_flow_node_configure (MLFlowNode *self, JsonObject *settings,
    GError **error);
gboolean ml_flow_node_configure_json (MLFlowNode *self, const gchar *json,
    GError **error);
void ml_flow_node_process (MLFlowNode *self, MLFlowFrame *frame);
void ml_flow_node_reset (MLFlowNode *self, guint source_id);
void ml_flow_node_finish (MLFlowNode *self, MLBatchMeta *late, guint port);

gboolean ml_flow_node_start (MLFlowNode *self, GError **error);
void ml_flow_node_stop (MLFlowNode *self);

/* For a node, from any thread. A failure ends the flow. */
void ml_flow_node_fail (MLFlowNode *self, const gchar *format, ...)
    G_GNUC_PRINTF (2, 3);
void ml_flow_node_warn (MLFlowNode *self, const gchar *format, ...)
    G_GNUC_PRINTF (2, 3);
/* The same with a reason of its own (ML_FLOW_ERROR_CANNOT_WRITE, ...). */
void ml_flow_node_fail_error (MLFlowNode *self, const GError *error);
void ml_flow_node_warn_error (MLFlowNode *self, const GError *error);
gboolean ml_flow_node_has_failed (MLFlowNode *self);
/* For who runs it. NULL: nobody; not called any more after that. code: as in
 * MLFlowIssue. */
typedef void (*MLFlowNodeReport) (MLFlowNode *self, gboolean failed,
    const gchar *code, const gchar *text, gpointer data);
void ml_flow_node_set_report (MLFlowNode *self, MLFlowNodeReport report,
    gpointer data);
/* What an output node has done since it began: {"count": 12, "file" or "to":
 * where, "rows": [the newest]}. Not for each row, but once in a while. */
void ml_flow_node_did (MLFlowNode *self, const gchar *json);
typedef void (*MLFlowNodeDid) (MLFlowNode *self, const gchar *json,
    gpointer data);
void ml_flow_node_set_did (MLFlowNode *self, MLFlowNodeDid did,
    gpointer data);

MLFlowNodeFlags ml_flow_node_needs (MLFlowNode *self);
void ml_flow_node_gives (MLFlowNode *self, GArray *values);
void ml_flow_node_reads (MLFlowNode *self, GPtrArray *names);
/* A text that is always one of these words; `words` ends with NULL and stays. */
void ml_flow_values_add_words (GArray *values, const gchar *name,
    const gchar *const *words, gboolean on_image);
void ml_flow_values_add (GArray *values, const gchar *name, MLValueType type,
    gboolean on_image);

/* Factory. The name is that of the class's info. */
void ml_flow_node_register (GType type);
/* NULL: no such node. */
const MLFlowNodeInfo *ml_flow_node_find_info (const gchar *type);
MLFlowNode *ml_flow_node_new (const gchar *type, GError **error);
gchar **ml_flow_node_list (void);

/* ---- tests on values ("rules"), used by Filter and If ------------------- */

typedef struct _MLFlowRules MLFlowRules;

/* [{"f": "score", "op": ">=", "v": 0.7}, ...]
 * op: >= <= = != has like. With `rows`, "of": "parent" is allowed. */
MLFlowRules *ml_flow_rules_new (JsonNode *list, gboolean any, gboolean rows,
    GError **error);
void ml_flow_rules_free (MLFlowRules *rules);
/* Adds the names of the values that are tested. */
void ml_flow_rules_reads (const MLFlowRules *rules, GPtrArray *names);
/* row NULL: about the whole frame. No rules: TRUE. */
gboolean ml_flow_rules_match (const MLFlowRules *rules,
    const MLFlowFrame *frame, const MLObjectMeta *row);

/* ---- built-in nodes ----------------------------------------------------- */

GType ml_flow_filter_get_type (void);
GType ml_flow_if_get_type (void);
GType ml_flow_zone_get_type (void);
GType ml_flow_line_get_type (void);
GType ml_flow_count_get_type (void);
GType ml_flow_best_get_type (void);
GType ml_flow_python_get_type (void);
GType ml_flow_save_get_type (void);
GType ml_flow_send_get_type (void);
/* Not for flow files: right after the muxer, it marks every image as coming
 * from Source. */
GType ml_flow_begin_get_type (void);

G_END_DECLS

#endif /* __ML_FLOW_NODE_H__ */
