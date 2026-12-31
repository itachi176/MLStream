/*
 * A flow: nodes wired together in a JSON file (docs/FLOW_CONTRACT.md), checked
 * and run as one GStreamer pipeline. Used by mlstream-flow and by apps.
 *
 *   MLFlow *flow = ml_flow_new_from_file ("cars.json", &err);
 *   GPtrArray *issues = ml_flow_check (flow);       // MLFlowIssue
 *   ml_flow_set_callbacks (flow, &callbacks, me);
 *   ml_flow_start (flow, &err);
 *   ...
 *   ml_flow_stop (flow);
 *   ml_flow_free (flow);
 *
 * Call these functions from one thread at a time. The callbacks come from the
 * threads of the flow and must not call ml_flow_start, _test, _stop or _free.
 */
#ifndef __ML_FLOW_H__
#define __ML_FLOW_H__

#include <CoreVideo/CoreVideo.h>
#include <glib.h>

G_BEGIN_DECLS

typedef struct _MLFlow MLFlow;

/* ---- the file ----------------------------------------------------------- */

/* An error only when it is not a flow file at all. Everything that a user can
 * repair in an editor is an issue of ml_flow_check (). */
MLFlow *ml_flow_new_from_file (const gchar *path, GError **error);
/* Paths in the text are relative to `dir` (NULL: the current directory). */
MLFlow *ml_flow_new_from_json (const gchar *json, const gchar *dir,
    GError **error);
/* Stops it first. */
void ml_flow_free (MLFlow *flow);

/* ---- checking ----------------------------------------------------------- */

typedef struct {
  gchar *node;                  /* id; NULL: about the whole flow */
  gchar *setting;               /* key; NULL: about the node */
  const gchar *code;            /* "needs-things", see the contract */
  gchar *text;                  /* a sentence to show */
  gboolean warning;             /* the flow can run anyway */
} MLFlowIssue;

/* Free with g_ptr_array_unref (). Empty: all is well. */
GPtrArray *ml_flow_check (MLFlow *flow);
/* The same pipeline as a gst-launch-1.0 command, passwords hidden. NULL if
 * ml_flow_check () has errors. */
gchar *ml_flow_describe (MLFlow *flow, GError **error);
/* Every node and setting there is, as JSON. */
gchar *ml_flow_catalog (void);

/* For cameras whose address has a name but no password, rtsp://user@host/...
 * `host` NULL: any camera. Not in the file, and used from the next start on. */
void ml_flow_set_password (MLFlow *flow, const gchar *host,
    const gchar *password);

/* ---- running ------------------------------------------------------------ */

typedef enum {
  ML_FLOW_SHOW_NOTHING,         /* Show is skipped, as fast as possible */
  ML_FLOW_SHOW_WINDOW,          /* needs the main loop of a Mac app */
  ML_FLOW_SHOW_PICTURES,        /* to the callback `picture` */
  ML_FLOW_SHOW_FILE,            /* a video file */
} MLFlowShow;

typedef enum {
  ML_FLOW_END_DONE,             /* the videos are over */
  ML_FLOW_END_STOPPED,          /* ml_flow_stop () */
  ML_FLOW_END_ERROR,            /* the last issue says why */
} MLFlowEnd;

typedef struct {
  /* What went into and came out of a watched node, for each picture:
   *   {"node": "track", "source": 0, "image": 12, "video_time": 0.4,
   *    "values": {...}, "in": [{"name": "car", "box": [x, y, w, h], ...}],
   *    "out": [...]}
   * Boxes are in pixels of the source. */
  void (*rows) (const gchar *node, const gchar *json, gpointer data);
  /* What Show shows. Retain it to keep it. */
  void (*picture) (CVPixelBufferRef picture, gpointer data);
  /* Every second:
   *   {"fps": [30, 30], "images": [120, 121], "delay": 0.2,
   *    "ms": {"car": 8.1, "track": 0.1}}
   * delay (cameras): age of the pictures in seconds when they are done; ms:
   * time for the pictures of one moment. */
  void (*stats) (const gchar *json, gpointer data);
  void (*issue) (const MLFlowIssue *issue, gpointer data);
  /* The last call. Everything is closed. */
  void (*ended) (MLFlowEnd why, gpointer data);
} MLFlowCallbacks;

/* Before start. */
void ml_flow_set_callbacks (MLFlow *flow, const MLFlowCallbacks *callbacks,
    gpointer data);
/* Before start. path: for ML_FLOW_SHOW_FILE, .mp4 or .mov. */
void ml_flow_set_show (MLFlow *flow, MLFlowShow show, const gchar *path);

/* Loads the models, a second or so. After an error there is no `ended`, but
 * `issue` says which node it is about. With ML_FLOW_SHOW_WINDOW not from the
 * main thread: the window needs that one. */
gboolean ml_flow_start (MLFlow *flow, GError **error);
/* Runs a part of one source, as fast as possible, to look at the nodes. A
 * camera runs for to_s - from_s seconds. */
gboolean ml_flow_test (MLFlow *flow, guint source, gdouble from_s,
    gdouble to_s, GError **error);
/* Lets the pictures on the way finish, and waits until all is closed. */
void ml_flow_stop (MLFlow *flow);
gboolean ml_flow_is_running (MLFlow *flow);

/* Changes settings of a node, {"s": 0.6}; the others stay as they are. A
 * running flow uses them at once if it can (ml_flow_needs_restart ()). If the
 * flow would have errors with them, nothing changes. */
gboolean ml_flow_set (MLFlow *flow, const gchar *node, const gchar *json,
    GError **error);
/* Runs with other settings than it has now. */
gboolean ml_flow_needs_restart (MLFlow *flow);
/* Which node calls `rows`: an id, "*" for all, NULL for none (at first). */
void ml_flow_watch (MLFlow *flow, const gchar *node);

G_END_DECLS

#endif /* __ML_FLOW_H__ */
