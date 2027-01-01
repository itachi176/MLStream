/*
 * A flow that runs: a thread with its own main loop looks after the pipeline.
 *
 * Everything about nodes is read at one place, the end of the chain before
 * Show: the marks still say what went into and came out of each node.
 */
#include "mlflow-private.h"

#include <string.h>
#include <mlstream/mlpixelbuffermemory.h>
#include <mlstream/mlutil.h>

#define START_TIMEOUT_S 30
#define STUCK_S 10

typedef struct {
  FlowRun *run;
  gint node;                    /* index in the plan */
  GstPad *sink, *src;
  gulong sink_probe, src_probe;
  gint64 t_in;                  /* only in the thread of the element */
  gint64 sum;                   /* us, atomic */
} Clock;

struct _FlowRun {
  MLFlow *flow;
  FlowPlan *plan;               /* with the values the elements have now */
  gchar *text;                  /* the pipeline */
  gboolean test, record;
  gdouble from_s, to_s;

  GThread *thread;
  GMainContext *context;
  GMainLoop *loop;
  GstElement *pipeline;
  MLRunner *runner;
  GstPad *read_pad;
  gulong read_probe;
  GPtrArray *clocks;
  GSource *test_timer;

  GMutex lock;
  GCond cond;
  gboolean started, going, stopped;     /* lock */
  GError *error;                        /* why it did not start; lock */
  gdouble length;                       /* s; lock */
  gchar *watch;                         /* lock */
  gint watching, reporting, loops;      /* atomic */

  /* in the thread of the flow */
  gboolean sought;
  guint64 round_start;          /* pictures before this round */
  guint64 last_count[ML_MAX_BATCH_SIZE];
  guint64 last_batches;
  gint64 t_last;
  guint64 seen;                 /* batches when one came last, at t_seen */
  gint64 t_seen;
  gboolean stuck;
  MLFlowIssue *camera;          /* why there are no pictures of it */
  MLFlowEnd why;

  guint64 batches;              /* atomic */
  gint64 delay;                 /* ns, atomic */
};

static FlowPlanNode *
plan_node (FlowRun *run, gint i)
{
  return &g_array_index (run->plan->nodes, FlowPlanNode, i);
}

/* ---- issues --------------------------------------------------------------- */

static void
report (FlowRun *run, MLFlowIssue *issue)
{
  g_mutex_lock (&run->lock);
  if (!run->started && !issue->warning && !run->error)
    g_set_error (&run->error, ML_FLOW_ERROR, ML_FLOW_ERROR_FAILED,
        "%s%s%s", issue->node ? issue->node : "", issue->node ? ": " : "",
        issue->text);
  g_mutex_unlock (&run->lock);
  if (run->flow->cb.issue)
    run->flow->cb.issue (issue, run->flow->cb_data);
  ml_flow_issue_free (issue);
}

static const FlowElement *
find_element (const FlowPlan *plan, const gchar *name)
{
  GPtrArray *lists[] = { plan->sources, plan->chain, plan->show };

  for (guint l = 0; l < G_N_ELEMENTS (lists); l++)
    for (guint i = 0; i < lists[l]->len; i++) {
      const FlowElement *e = g_ptr_array_index (lists[l], i);
      if (g_str_equal (e->name, name))
        return e;
    }
  return NULL;
}

/* The element of ours that a message is about: it may come from inside. */
static const FlowElement *
element_of (FlowRun *run, GstObject *src)
{
  for (GstObject *o = src; o; o = GST_OBJECT_PARENT (o)) {
    const FlowElement *e = find_element (run->plan, GST_OBJECT_NAME (o));
    if (e)
      return e;
  }
  return NULL;
}

/* What an element says for people, else what it says for programmers. */
static gchar *
message_text (const FlowElement *e, const GError *error, const gchar *debug)
{
  gchar *standard = gst_error_get_message (error->domain, error->code);
  const gchar *more = debug ? strchr (debug, '\n') : NULL;
  gchar *text, *shown;

  text = more && g_str_equal (standard, error->message) ?
      g_strstrip (g_strdup (more + 1)) : g_strdup (error->message);
  g_free (standard);
  if (e && g_str_equal (e->factory, "mlurisrcbin")) {
    gchar *s = g_strdup_printf ("source %u: %s", e->source, text);
    g_free (text);
    text = s;
  }
  shown = ml_hide_passwords (text);
  g_free (text);
  return shown;
}

/* What kind of error it is. */
static const gchar *
code_of (const FlowElement *e, const GError *error,
    const GstStructure *details, gboolean warning)
{
  const gchar *code = details ? gst_structure_get_string (details,
      "ml-code") : NULL;
  gboolean source = e && g_str_equal (e->factory, "mlurisrcbin");
  gboolean model = e && g_str_equal (e->factory, "mlinfer");

  if (code)
    return code;
  if (error->domain == GST_CORE_ERROR && error->code ==
      GST_CORE_ERROR_MISSING_PLUGIN)
    return "engine-missing";
  if (g_error_matches (error, GST_RESOURCE_ERROR,
          GST_RESOURCE_ERROR_NO_SPACE_LEFT))
    return "disk-full";
  /* A parser that cannot read this model will find nothing, ever. */
  if (model && (g_error_matches (error, GST_RESOURCE_ERROR,
              GST_RESOURCE_ERROR_SETTINGS) || g_error_matches (error,
              GST_STREAM_ERROR, GST_STREAM_ERROR_DECODE)))
    return "model-kind";
  if (warning)
    return "warning";
  if (model)
    return "model-run";
  if (source && g_error_matches (error, GST_RESOURCE_ERROR,
          GST_RESOURCE_ERROR_NOT_FOUND))
    return "file-missing";
  if (source && (error->domain == GST_STREAM_ERROR || error->domain ==
          GST_RESOURCE_ERROR))
    return "video-unreadable";
  return "failed";
}

/* An issue about a source knows which one, and so does its repair. */
static void
set_source (MLFlowIssue *issue, guint source, const gchar *what)
{
  gchar *n = g_strdup_printf ("%u", source);

  issue->source = (gint) source;
  if (what)
    ml_flow_issue_set_fix (issue, what, json_from_string (n, NULL),
        issue->setting ? "setting" : NULL, issue->setting, NULL);
  g_free (n);
}

static MLFlowIssue *
new_issue (FlowRun *run, const FlowElement *e, const gchar *code,
    gboolean warning, const gchar *text)
{
  const FlowPlanNode *n = e ? plan_node (run, e->node) : NULL;
  MLFlowIssue *issue = ml_flow_issue_new (n ? n->id : NULL, n ?
      ml_flow_issue_setting (code, n->info) : NULL, code, warning, "%s",
      text);

  if (e && g_str_equal (e->factory, "mlurisrcbin"))
    set_source (issue, e->source, g_str_equal (code, "camera-password") ?
        "password" : g_str_equal (code, "video-unreadable") || g_str_equal
        (code, "no-video") || g_str_equal (code, "file-missing") ? "file" :
        NULL);
  if (g_str_equal (code, "code-error")) {
    const gchar *at = strstr (text, "line ");
    gint64 line = at ? g_ascii_strtoll (at + 5, NULL, 10) : 0;

    if (line > 0)
      ml_flow_issue_set_fix (issue, "setting", json_node_init_int
          (json_node_alloc (), line), "setting", "code", NULL);
  }
  return issue;
}

static void
on_error (GstObject *src, const GError *error, const gchar *debug,
    const GstStructure *details, gpointer data)
{
  FlowRun *run = data;
  const FlowElement *e = element_of (run, src);
  gchar *text = message_text (e, error, debug);

  report (run, new_issue (run, e, code_of (e, error, details, FALSE), FALSE,
          text));
  g_free (text);
}

static void
leave (FlowRun *run, MLFlowEnd why)
{
  run->why = why;
  g_main_loop_quit (run->loop);
}

static void
on_warning (GstObject *src, const GError *error, const gchar *debug,
    const GstStructure *details, gpointer data)
{
  FlowRun *run = data;
  const FlowElement *e = element_of (run, src);
  gchar *text = message_text (e, error, debug);
  const gchar *code = code_of (e, error, details, TRUE);
  gboolean over = g_str_equal (code, "model-kind");

  report (run, new_issue (run, e, code, !over, text));
  if (over)
    leave (run, ML_FLOW_END_ERROR);
  g_free (text);
}

/* ---- rows ----------------------------------------------------------------- */

static JsonArray *
rows_of (MLFrameMeta *f, guint64 marks, guint64 nodes, gboolean id)
{
  JsonArray *a = json_array_new ();

  for (guint i = 0; i < ml_frame_meta_get_num_objects (f); i++) {
    MLObjectMeta *o = ml_frame_meta_get_object (f, i);
    if (ml_object_meta_has_mark (o, marks))
      json_array_add_object_element (a, ml_flow_json_values (f, o, nodes, id,
              !id));
  }
  return a;
}

static void
add_cut (JsonArray *all, const MLFrameMeta *f, gdouble x0, gdouble y0,
    gdouble x1, gdouble y1)
{
  JsonArray *a = json_array_new ();

  x0 = CLAMP (x0, 0, f->source_width);
  y0 = CLAMP (y0, 0, f->source_height);
  x1 = CLAMP (x1, 0, f->source_width);
  y1 = CLAMP (y1, 0, f->source_height);
  json_array_add_int_element (a, llround (x0));
  json_array_add_int_element (a, llround (y0));
  json_array_add_int_element (a, llround (x1 - x0));
  json_array_add_int_element (a, llround (y1 - y0));
  json_array_add_array_element (all, a);
}

/* Where the next model looks: in the order of the rows, or one area. */
static JsonArray *
cuts_of (const FlowPlanNode *n, MLFrameMeta *f)
{
  JsonArray *all = json_array_new ();
  gdouble w = f->source_width, h = f->source_height;

  if (n->area) {
    guint count;
    const MLFlowPoint *p = ml_flow_places_get (n->area, f->source_id, &count);
    if (p)
      add_cut (all, f, MIN (p[0].x, p[1].x) * w, MIN (p[0].y, p[1].y) * h,
          MAX (p[0].x, p[1].x) * w, MAX (p[0].y, p[1].y) * h);
    return all;
  }
  for (guint i = 0; i < ml_frame_meta_get_num_objects (f); i++) {
    MLObjectMeta *o = ml_frame_meta_get_object (f, i);
    MLRect r = ml_flow_rect_to_source (f, &o->rect);
    gdouble px = r.width * n->pad, py = r.height * n->pad;

    if (ml_object_meta_has_mark (o, n->in))
      add_cut (all, f, r.left - px, r.top - py, r.left + r.width + px,
          r.top + r.height + py);
  }
  return all;
}

static void
report_node (FlowRun *run, gint index, MLFrameMeta *f)
{
  const FlowPlanNode *n = plan_node (run, index);
  gboolean source = index == run->plan->chain_source;
  guint n_ports = n->port >= 0 ? ml_flow_node_info_get_n_ports (n->info) : 0;
  guint64 before = n->upstream, after = n->upstream;
  gboolean id_before = n->has_id && !g_str_equal (n->info->type, "track");
  JsonObject *o;
  gchar *text;

  if (!source && !ml_frame_meta_has_mark (f, n->in))
    return;
  for (guint i = 0; i < n_ports; i++)
    after |= ML_PORT_MASK (n->port + i);

  o = json_object_new ();
  json_object_set_string_member (o, "node", n->id);
  json_object_set_int_member (o, "source", f->source_id);
  json_object_set_int_member (o, "image", f->frame_num);
  if (GST_CLOCK_TIME_IS_VALID (ml_frame_meta_get_video_time (f)))
    json_object_set_double_member (o, "video_time", ml_flow_seconds
        (ml_frame_meta_get_video_time (f)));
  if (n->is_model)
    json_object_set_boolean_member (o, "ran", ml_frame_meta_has_ran (f,
            ML_PORT_MASK (n->port)));
  for (guint i = 0; n->info->ports && i < n_ports; i++)
    if (ml_frame_meta_has_mark (f, ML_PORT_MASK (n->port + i)))
      json_object_set_string_member (o, "port", n->info->ports[i]);
  json_object_set_object_member (o, "values", ml_flow_json_values (f, NULL,
          after, FALSE, FALSE));
  json_object_set_array_member (o, "in", source ? json_array_new () :
      rows_of (f, n->in, before, id_before));
  json_object_set_array_member (o, "out", n->out ? rows_of (f, n->out, after,
          n->has_id) : json_array_new ());
  if (n->cuts)
    json_object_set_array_member (o, "cut", cuts_of (n, f));
  text = ml_flow_json_object_text (o);
  run->flow->cb.rows (n->id, text, run->flow->cb_data);
  g_free (text);
  json_object_unref (o);
}

/* A test: the picture as the models have seen it. */
static void
report_frame (FlowRun *run, GstBuffer *buf, const MLFrameMeta *f)
{
  CVPixelBufferRef from = ml_buffer_peek_pixel_buffer (buf, f->batch_id), pb;
  MLRect area = ml_flow_picture_area (f);
  GstClockTime t = ml_frame_meta_get_video_time (f);
  MLFlowPicture about = { f->source_id, (guint64) f->frame_num,
    GST_CLOCK_TIME_IS_VALID (t) ? ml_flow_seconds (t) : -1,
    f->source_width, f->source_height
  };

  pb = from ? ml_flow_picture_copy_shared (from, &area) : NULL;
  if (pb)
    run->flow->cb.frame (&about, pb, run->flow->cb_data);
  CVPixelBufferRelease (pb);
}

static void
report_batch (FlowRun *run, GstBuffer *buf, gboolean pictures)
{
  MLBatchMeta *b = ml_buffer_get_batch_meta (buf);
  gchar *watch;

  for (guint i = 0; b && pictures && run->test && run->flow->cb.frame &&
      g_atomic_int_get (&run->reporting) &&
      i < ml_batch_meta_get_num_frames (b); i++)
    report_frame (run, buf, ml_batch_meta_get_frame (b, i));
  if (!b || !run->flow->cb.rows || !g_atomic_int_get (&run->watching) ||
      !g_atomic_int_get (&run->reporting))
    return;
  g_mutex_lock (&run->lock);
  watch = g_strdup (run->watch);
  g_mutex_unlock (&run->lock);
  for (guint i = 0; watch && i < ml_batch_meta_get_num_frames (b); i++)
    for (guint k = 0; k < run->plan->nodes->len; k++)
      if (g_str_equal (watch, "*") ||
          g_str_equal (watch, plan_node (run, (gint) k)->id))
        report_node (run, (gint) k, ml_batch_meta_get_frame (b, i));
  g_free (watch);
}

static GstPadProbeReturn
on_read (GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
  FlowRun *run = data;
  GstEvent *event;
  GstBuffer *buf;
  GstClock *clock;

  (void) pad;
  if (GST_PAD_PROBE_INFO_TYPE (info) & GST_PAD_PROBE_TYPE_BUFFER) {
    buf = GST_PAD_PROBE_INFO_BUFFER (info);
    __atomic_add_fetch (&run->batches, 1, __ATOMIC_RELAXED);
    if (run->plan->live && GST_BUFFER_PTS_IS_VALID (buf) &&
        (clock = gst_element_get_clock (run->pipeline))) {
      __atomic_store_n (&run->delay, (gint64) (gst_clock_get_time (clock) -
              gst_element_get_base_time (run->pipeline) -
              GST_BUFFER_PTS (buf)), __ATOMIC_RELAXED);
      gst_object_unref (clock);
    }
    report_batch (run, buf, TRUE);
    return GST_PAD_PROBE_OK;
  }
  event = GST_PAD_PROBE_INFO_EVENT (info);
  if (GST_EVENT_TYPE (event) == GST_EVENT_FLUSH_STOP)
    g_atomic_int_set (&run->reporting, TRUE);
  else if (gst_event_has_name (event, "ml-late-rows"))
    report_batch (run, gst_value_get_buffer (gst_structure_get_value
            (gst_event_get_structure (event), "buffer")), FALSE);
  return GST_PAD_PROBE_OK;
}

/* ---- time per node -------------------------------------------------------- */

static GstPadProbeReturn
on_in (GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
  (void) pad;
  (void) info;
  ((Clock *) data)->t_in = g_get_monotonic_time ();
  return GST_PAD_PROBE_OK;
}

static GstPadProbeReturn
on_out (GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
  Clock *c = data;

  (void) pad;
  (void) info;
  if (c->t_in)
    __atomic_add_fetch (&c->sum, g_get_monotonic_time () - c->t_in,
        __ATOMIC_RELAXED);
  c->t_in = 0;
  return GST_PAD_PROBE_OK;
}

static void
clock_free (gpointer p)
{
  Clock *c = p;
  gst_pad_remove_probe (c->sink, c->sink_probe);
  gst_pad_remove_probe (c->src, c->src_probe);
  gst_object_unref (c->sink);
  gst_object_unref (c->src);
  g_free (c);
}

static void
add_clocks (FlowRun *run, GPtrArray *elements)
{
  for (guint i = 0; i < elements->len; i++) {
    const FlowElement *e = g_ptr_array_index (elements, i);
    GstElement *x = gst_bin_get_by_name (GST_BIN (run->pipeline), e->name);
    Clock *c;

    if (!x)
      continue;
    if (e->node != run->plan->chain_source) {
      c = g_new0 (Clock, 1);
      c->run = run;
      c->node = e->node;
      c->sink = gst_element_get_static_pad (x, "sink");
      c->src = gst_element_get_static_pad (x, "src");
      c->sink_probe = gst_pad_add_probe (c->sink, GST_PAD_PROBE_TYPE_BUFFER,
          on_in, c, NULL);
      c->src_probe = gst_pad_add_probe (c->src, GST_PAD_PROBE_TYPE_BUFFER,
          on_out, c, NULL);
      g_ptr_array_add (run->clocks, c);
    }
    gst_object_unref (x);
  }
}

/* Nothing comes out of a video, and nobody has said why. Only a warning: a
 * very slow node is not an error. */
static void
look_for_pictures (FlowRun *run, guint64 batches, gint64 now)
{
  if (batches != run->seen) {
    run->seen = batches;
    run->t_seen = now;
    run->stuck = FALSE;
  } else if (!run->stuck && !run->plan->live && now - run->t_seen >
      (STUCK_S * 1000 - 500) * G_TIME_SPAN_MILLISECOND) {   /* ticks: 1 s */
    run->stuck = TRUE;
    report (run, ml_flow_issue_new (NULL, NULL, "stuck", TRUE,
            "no images came out for %d seconds", STUCK_S));
  }
}

static void
on_tick (gpointer data)
{
  FlowRun *run = data;
  gint64 now = g_get_monotonic_time ();
  gdouble dt = (now - run->t_last) / 1e6;
  guint64 batches = __atomic_load_n (&run->batches, __ATOMIC_RELAXED);
  guint64 n_batches = batches - run->last_batches;
  JsonObject *o, *ms;
  JsonArray *fps, *images;
  gchar *text;

  look_for_pictures (run, batches, now);
  if (!run->flow->cb.stats || dt <= 0)
    return;
  o = json_object_new ();
  ms = json_object_new ();
  fps = json_array_new ();
  images = json_array_new ();
  for (guint i = 0; i < run->plan->n_sources; i++) {
    guint64 n = ml_runner_get_count (run->runner, i);
    json_array_add_double_element (fps, (gdouble) (gint64) ((n -
                run->last_count[i]) / dt * 10 + 0.5) / 10);
    json_array_add_int_element (images, (gint64) n);
    run->last_count[i] = n;
  }
  json_object_set_array_member (o, "fps", fps);
  json_object_set_array_member (o, "images", images);
  if (run->plan->live && batches)
    json_object_set_double_member (o, "delay", (gdouble) (__atomic_load_n
            (&run->delay, __ATOMIC_RELAXED) / GST_MSECOND) / 1e3);
  for (guint i = 0; i < run->clocks->len; i++) {
    Clock *c = g_ptr_array_index (run->clocks, i);
    const gchar *id = plan_node (run, c->node)->id;
    gint64 sum = __atomic_exchange_n (&c->sum, 0, __ATOMIC_RELAXED);
    gdouble v = n_batches ? (gdouble) (sum / (gint64) n_batches / 10) / 100 :
        0;
    json_object_set_double_member (ms, id, v +
        json_object_get_double_member_with_default (ms, id, 0));
  }
  json_object_set_object_member (o, "ms", ms);
  run->last_batches = batches;
  run->t_last = now;
  text = ml_flow_json_object_text (o);
  run->flow->cb.stats (text, run->flow->cb_data);
  g_free (text);
  json_object_unref (o);
}

/* ---- start and end -------------------------------------------------------- */

static void
set_started (FlowRun *run)
{
  g_mutex_lock (&run->lock);
  run->started = TRUE;
  g_cond_broadcast (&run->cond);
  g_mutex_unlock (&run->lock);
}

static guint64
count_all (FlowRun *run)
{
  guint64 n = 0;
  for (guint i = 0; i < run->plan->n_sources; i++)
    n += ml_runner_get_count (run->runner, i);
  return n;
}

static gboolean
on_test_over (gpointer data)
{
  FlowRun *run = data;
  ml_runner_finish (run->runner);
  return G_SOURCE_REMOVE;
}

/* The part of the video that was asked for is not there; take its end. */
static void
report_range (FlowRun *run, gdouble length, const gchar *text)
{
  MLFlowIssue *issue = ml_flow_issue_new (plan_node (run,
          run->plan->chain_source)->id, NULL, "test-range", FALSE, "%s",
      text);
  JsonArray *part = json_array_new ();
  JsonNode *n = json_node_new (JSON_NODE_ARRAY);

  json_array_add_double_element (part, MAX (0, length - (run->to_s -
              run->from_s)));
  json_array_add_double_element (part, length > 0 ? length : run->to_s -
      run->from_s);
  json_node_take_array (n, part);
  ml_flow_issue_set_fix (issue, "value", n, "setting", "part", NULL);
  report (run, issue);
}

static gboolean
seek_to_test (FlowRun *run)
{
  gint64 from = (gint64) (run->from_s * GST_SECOND), length;

  /* A seek behind the end gives the last picture. */
  if (gst_element_query_duration (run->pipeline, GST_FORMAT_TIME, &length) &&
      from >= length) {
    gdouble s = (gdouble) length / GST_SECOND;
    gchar *text = g_strdup_printf ("the video ends after %.1f s", s);
    report_range (run, s, text);
    g_free (text);
    return FALSE;
  }
  /* A little later, or rounding leaves a piece of 1 ns of the picture
   * before. */
  if (from > 0)
    from += GST_USECOND;
  if (gst_element_seek (run->pipeline, 1.0, GST_FORMAT_TIME,
          GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE, GST_SEEK_TYPE_SET,
          from, GST_SEEK_TYPE_SET, (gint64) (run->to_s * GST_SECOND)))
    return TRUE;
  report_range (run, 0, "this video cannot start at another place than the "
      "beginning");
  return FALSE;
}

/* The first pictures are there. */
static void
on_ready (FlowRun *run)
{
  gint64 length;

  run->t_seen = g_get_monotonic_time ();        /* models are loaded now */

  if (!run->plan->live && gst_element_query_duration (run->pipeline,
          GST_FORMAT_TIME, &length)) {
    g_mutex_lock (&run->lock);
    run->length = (gdouble) length / GST_SECOND;
    g_mutex_unlock (&run->lock);
  }
  if (run->test && !run->plan->live && !run->sought) {
    run->sought = TRUE;
    if (!seek_to_test (run)) {
      leave (run, ML_FLOW_END_ERROR);
      return;
    }
    run->round_start = count_all (run);
    if (!ml_runner_play (run->runner, GST_STATE_PLAYING)) {
      leave (run, ML_FLOW_END_ERROR);
      return;
    }
  }
  set_started (run);
}

static void
on_message (GstMessage *msg, gpointer data)
{
  FlowRun *run = data;

  if (GST_MESSAGE_TYPE (msg) == GST_MESSAGE_ASYNC_DONE) {
    on_ready (run);
  } else if (gst_message_has_name (msg, "ml-node-did")) {
    const FlowElement *e = element_of (run, GST_MESSAGE_SRC (msg));
    if (e && run->flow->cb.did)
      run->flow->cb.did (plan_node (run, e->node)->id,
          gst_structure_get_string (gst_message_get_structure (msg), "json"),
          run->flow->cb_data);
  } else if (gst_message_has_name (msg, "ml-source-reconnect")) {
    const FlowElement *e = element_of (run, GST_MESSAGE_SRC (msg));
    const GstStructure *st = gst_message_get_structure (msg);
    const gchar *code = gst_structure_get_string (st, "code");
    gint attempt = 0;
    gchar *text;

    gst_structure_get_int (st, "attempt", &attempt);
    text = g_strdup_printf ("source %u: %s, trying again (%d): %s", e ?
        e->source : 0, gst_structure_get_string (st, "text"), attempt,
        gst_structure_get_string (st, "uri"));
    g_clear_pointer (&run->camera, ml_flow_issue_free);
    run->camera = new_issue (run, e, code, FALSE, gst_structure_get_string
        (st, "text"));
    report (run, new_issue (run, e, code, TRUE, text));
    g_free (text);
  }
}

static gboolean
on_again (gpointer data)
{
  FlowRun *run = data;
  guint64 n = count_all (run);

  if (run->test || run->record || !g_atomic_int_get (&run->loops))
    return FALSE;
  /* Or it would turn round and round. */
  if (n == run->round_start)
    return FALSE;
  run->round_start = n;
  return gst_element_seek_simple (run->pipeline, GST_FORMAT_TIME,
      GST_SEEK_FLAG_FLUSH, 0);
}

static void
on_ended (MLRunnerEnd why, gpointer data)
{
  FlowRun *run = data;
  gboolean stopped;

  g_mutex_lock (&run->lock);
  stopped = run->stopped;
  g_mutex_unlock (&run->lock);
  if (why == ML_RUNNER_EOS && !stopped && count_all (run) ==
      run->round_start) {
    if (run->plan->live)
      report (run, run->camera ? g_steal_pointer (&run->camera) :
          new_issue (run, g_ptr_array_index (run->plan->sources, 0),
              "camera-offline", FALSE, "no pictures came from the camera"));
    else if (run->test) {
      gchar *text = g_strdup_printf ("there are no pictures between %g and "
          "%g s", run->from_s, run->to_s);
      report_range (run, run->length, text);
      g_free (text);
    } else {
      report (run, new_issue (run, g_ptr_array_index (run->plan->sources,
                  0), "video-unreadable", FALSE, "no pictures came out"));
    }
    why = ML_RUNNER_ERROR;
  } else if (why == ML_RUNNER_TIMEOUT) {
    report (run, ml_flow_issue_new (NULL, NULL, "warning", TRUE,
            "the pictures on the way did not finish in time"));
  }
  leave (run, why == ML_RUNNER_ERROR ? ML_FLOW_END_ERROR : stopped ?
      ML_FLOW_END_STOPPED : ML_FLOW_END_DONE);
}

static void
on_picture (GstElement *sink, GstBuffer *buf, GstPad *pad, gpointer data)
{
  FlowRun *run = data;
  CVPixelBufferRef pb = ml_buffer_peek_pixel_buffer (buf, 0);

  (void) sink;
  (void) pad;
  if (pb && run->flow->cb.picture)
    run->flow->cb.picture (pb, run->flow->cb_data);
}

static const MLRunnerEvents events = {
  on_error, on_warning, on_message, on_again, on_tick, on_ended
};

/* Loads the models. FALSE: run->error is set. */
static gboolean
open_pipeline (FlowRun *run)
{
  const FlowElement *last = g_ptr_array_index (run->plan->chain,
      run->plan->chain->len - 1);
  GError *err = NULL;
  GstElement *e;

  run->pipeline = gst_parse_launch (run->text, &err);
  if (err) {
    gchar *text = ml_hide_passwords (err->message);
    report (run, ml_flow_issue_new (NULL, NULL, g_error_matches (err,
                GST_PARSE_ERROR, GST_PARSE_ERROR_NO_SUCH_ELEMENT) ?
            "engine-missing" : "failed", FALSE, "%s", text));
    g_free (text);
    g_error_free (err);
    return FALSE;
  }
  gst_object_ref_sink (run->pipeline);
  run->runner = ml_runner_new (run->pipeline, &events, run, 1, last->name,
      "src");

  e = gst_bin_get_by_name (GST_BIN (run->pipeline), last->name);
  run->read_pad = gst_element_get_static_pad (e, "src");
  gst_object_unref (e);
  run->read_probe = gst_pad_add_probe (run->read_pad,
      GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM |
      GST_PAD_PROBE_TYPE_EVENT_FLUSH, on_read, run, NULL);
  add_clocks (run, run->plan->chain);
  add_clocks (run, run->plan->show);
  if (run->flow->show == ML_FLOW_SHOW_PICTURES) {
    e = gst_bin_get_by_name (GST_BIN (run->pipeline), "END");
    if (g_object_class_find_property (G_OBJECT_GET_CLASS (e),
            "signal-handoffs"))
      g_signal_connect (e, "handoff", G_CALLBACK (on_picture), run);
    gst_object_unref (e);
  }
  run->t_last = run->t_seen = g_get_monotonic_time ();
  return ml_runner_play (run->runner, run->test && !run->plan->live ?
      GST_STATE_PAUSED : GST_STATE_PLAYING);
}

static void
close_pipeline (FlowRun *run)
{
  if (run->test_timer) {
    g_source_destroy (run->test_timer);
    g_clear_pointer (&run->test_timer, g_source_unref);
  }
  if (run->runner)
    ml_runner_free (run->runner);
  if (run->read_pad) {
    gst_pad_remove_probe (run->read_pad, run->read_probe);
    gst_object_unref (run->read_pad);
  }
  g_ptr_array_set_size (run->clocks, 0);
  g_mutex_lock (&run->lock);
  run->runner = NULL;
  run->read_pad = NULL;
  gst_clear_object (&run->pipeline);
  g_mutex_unlock (&run->lock);
}

static gpointer
run_thread (gpointer data)
{
  FlowRun *run = data;
  gboolean opened, tell;

  g_main_context_push_thread_default (run->context);
  opened = open_pipeline (run);
  if (opened) {
    if (run->plan->live)        /* pictures come when the camera answers */
      set_started (run);
    if (run->plan->live && run->test) {
      run->test_timer = g_timeout_source_new ((guint) ((run->to_s -
                  run->from_s) * 1000));
      g_source_set_callback (run->test_timer, on_test_over, run, NULL);
      g_source_attach (run->test_timer, run->context);
    }
    g_main_loop_run (run->loop);
  }
  close_pipeline (run);

  g_mutex_lock (&run->lock);
  run->going = FALSE;
  /* An end before the first picture without an error is a start, too. */
  tell = opened && (run->started || !run->error);
  run->started |= tell;
  g_cond_broadcast (&run->cond);
  g_mutex_unlock (&run->lock);
  if (tell && run->flow->cb.ended)
    run->flow->cb.ended (run->why, run->flow->cb_data);
  g_main_context_pop_thread_default (run->context);
  return NULL;
}

gboolean
ml_flow_run_start (MLFlow *flow, FlowPlan *plan, gboolean test,
    gdouble from_s, gdouble to_s, GError **error)
{
  FlowRun *run;
  gint64 until;
  gboolean ok;

  if (!gst_is_initialized ())
    gst_init (NULL, NULL);
  if (!gst_registry_find_feature (gst_registry_get (), "mlstreammux",
          GST_TYPE_ELEMENT_FACTORY)) {
    MLFlowIssue *issue = ml_flow_issue_new (NULL, NULL, "engine-missing",
        FALSE, "mlstream GStreamer plugin not found: set GST_PLUGIN_PATH to "
        "the directory of libgstmlstream.dylib");

    g_set_error_literal (error, ML_FLOW_ERROR, ML_FLOW_ERROR_FAILED,
        issue->text);
    if (flow->cb.issue)
      flow->cb.issue (issue, flow->cb_data);
    ml_flow_issue_free (issue);
    ml_flow_plan_free (plan);
    return FALSE;
  }

  run = g_new0 (FlowRun, 1);
  run->flow = flow;
  run->plan = plan;
  run->test = test;
  run->record = flow->show == ML_FLOW_SHOW_FILE && plan->show->len;
  run->from_s = from_s;
  run->to_s = to_s;
  run->text = ml_flow_plan_text (plan, flow->show, flow->show_path, test);
  run->clocks = g_ptr_array_new_with_free_func (clock_free);
  run->context = g_main_context_new ();
  run->loop = g_main_loop_new (run->context, FALSE);
  run->loops = plan->loop;
  run->reporting = !test || plan->live;
  run->going = TRUE;
  g_mutex_init (&run->lock);
  g_cond_init (&run->cond);
  ml_flow_run_watch (run, flow->watch);
  flow->run = run;
  run->thread = g_thread_new ("mlflow", run_thread, run);

  until = g_get_monotonic_time () + START_TIMEOUT_S * G_TIME_SPAN_SECOND;
  g_mutex_lock (&run->lock);
  while (!run->started && run->going)
    if (!g_cond_wait_until (&run->cond, &run->lock, until)) {
      run->started = TRUE;      /* slow: `issue` and `ended` say the rest */
      break;
    }
  ok = run->started;
  if (!ok)
    g_propagate_error (error, g_steal_pointer (&run->error));
  g_mutex_unlock (&run->lock);
  if (!ok)
    g_clear_pointer (&flow->run, ml_flow_run_free);
  return ok;
}

static gboolean
finish_now (gpointer data)
{
  FlowRun *run = data;
  ml_runner_finish (run->runner);
  return G_SOURCE_REMOVE;
}

void
ml_flow_run_stop (FlowRun *run)
{
  GSource *s;

  if (!run->thread)
    return;
  g_return_if_fail (g_thread_self () != run->thread);
  g_mutex_lock (&run->lock);
  run->stopped = TRUE;
  g_mutex_unlock (&run->lock);
  s = g_idle_source_new ();
  g_source_set_callback (s, finish_now, run, NULL);
  g_source_attach (s, run->context);
  g_source_unref (s);
  g_thread_join (g_steal_pointer (&run->thread));
}

void
ml_flow_run_free (FlowRun *run)
{
  ml_flow_run_stop (run);
  ml_flow_plan_free (run->plan);
  g_ptr_array_unref (run->clocks);
  g_main_loop_unref (run->loop);
  g_main_context_unref (run->context);
  g_mutex_clear (&run->lock);
  g_cond_clear (&run->cond);
  g_clear_error (&run->error);
  g_clear_pointer (&run->camera, ml_flow_issue_free);
  g_free (run->watch);
  g_free (run->text);
  g_free (run);
}

gboolean
ml_flow_run_is_going (FlowRun *run)
{
  gboolean going;
  g_mutex_lock (&run->lock);
  going = run->going;
  g_mutex_unlock (&run->lock);
  return going;
}

gdouble
ml_flow_run_get_length (FlowRun *run)
{
  gdouble length;
  g_mutex_lock (&run->lock);
  length = run->length;
  g_mutex_unlock (&run->lock);
  return length;
}

void
ml_flow_run_watch (FlowRun *run, const gchar *node)
{
  g_mutex_lock (&run->lock);
  g_free (run->watch);
  run->watch = g_strdup (node);
  g_mutex_unlock (&run->lock);
  g_atomic_int_set (&run->watching, node != NULL);
}

/* ---- other settings while it runs ----------------------------------------- */

static void
set_property (GObject *o, GParamSpec *pspec, const gchar *v)
{
  if (pspec->value_type == G_TYPE_STRING)
    g_object_set (o, pspec->name, v, NULL);
  else
    gst_util_set_object_arg (o, pspec->name, v);
}

static gboolean
update_element (GstElement *pipeline, FlowElement *now,
    const FlowElement *next)
{
  GstElement *e;
  gboolean ok = TRUE;

  if (now->props->len != next->props->len)
    return FALSE;
  for (guint i = 0; i < now->props->len; i += 2)
    if (!g_str_equal (g_ptr_array_index (now->props, i),
            g_ptr_array_index (next->props, i)))
      return FALSE;
  e = gst_bin_get_by_name (GST_BIN (pipeline), now->name);
  if (!e)                       /* Show without a picture */
    return TRUE;
  for (guint i = 0; i < now->props->len; i += 2) {
    const gchar *v = g_ptr_array_index (next->props, i + 1);
    gchar **old = (gchar **) &g_ptr_array_index (now->props, i + 1);
    GParamSpec *pspec;

    if (g_str_equal (*old, v))
      continue;
    pspec = g_object_class_find_property (G_OBJECT_GET_CLASS (e),
        g_ptr_array_index (now->props, i));
    if (pspec && (pspec->flags & GST_PARAM_MUTABLE_PLAYING)) {
      set_property (G_OBJECT (e), pspec, v);
      g_free (*old);
      *old = g_strdup (v);
    } else {
      ok = FALSE;
    }
  }
  gst_object_unref (e);
  return ok;
}

static gboolean
update_elements (GstElement *pipeline, GPtrArray *now, GPtrArray *next)
{
  gboolean ok = now->len == next->len;

  for (guint i = 0; i < now->len && i < next->len; i++)
    ok &= update_element (pipeline, g_ptr_array_index (now, i),
        g_ptr_array_index (next, i));
  return ok;
}

gboolean
ml_flow_run_update (FlowRun *run, const FlowPlan *plan)
{
  GstElement *pipeline;
  gboolean ok;

  g_mutex_lock (&run->lock);
  pipeline = run->pipeline ? gst_object_ref (run->pipeline) : NULL;
  g_mutex_unlock (&run->lock);
  if (!pipeline)
    return TRUE;
  g_atomic_int_set (&run->loops, plan->loop);
  ok = run->plan->live == plan->live;
  ok &= update_elements (pipeline, run->plan->sources, plan->sources);
  ok &= update_elements (pipeline, run->plan->chain, plan->chain);
  ok &= update_elements (pipeline, run->plan->show, plan->show);
  gst_object_unref (pipeline);
  return ok;
}
