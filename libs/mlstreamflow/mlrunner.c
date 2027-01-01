/*
 * A pipeline from start to end: messages, EOS and what comes after it,
 * pictures per second. What mlstream-app and flows have in common.
 */
#include "mlflow-private.h"

#include <mach-o/dyld.h>

#define EOS_TIMEOUT_S 10

struct _MLRunner {
  GstElement *pipeline;
  MLRunnerEvents on;
  gpointer data;
  guint tick_s;
  gboolean finishing, over;

  GstBus *bus;
  GSource *timer, *timeout;
  GstPad *count_pad;
  gulong count_probe;

  guint64 count[ML_MAX_BATCH_SIZE];     /* atomic */
  guint64 last_count[ML_MAX_BATCH_SIZE];
  gint64 t_start, t_last;
};

/* A timer in the main context of this thread, not always the default one. */
static GSource *
add_timer (guint seconds, GSourceFunc func, gpointer data)
{
  GSource *s = g_timeout_source_new_seconds (seconds);

  g_source_set_callback (s, func, data, NULL);
  g_source_attach (s, g_main_context_get_thread_default ());
  return s;
}

static void
clear_timer (GSource **s)
{
  if (*s)
    g_source_destroy (*s);
  g_clear_pointer (s, g_source_unref);
}

static void
end (MLRunner *self, MLRunnerEnd why)
{
  if (self->over)
    return;
  self->over = TRUE;
  clear_timer (&self->timer);
  clear_timer (&self->timeout);
  self->on.ended (why, self->data);
}

static gboolean
on_message (GstBus *bus, GstMessage *msg, gpointer data)
{
  MLRunner *self = data;
  GError *e = NULL;
  gchar *debug = NULL;
  const GstStructure *details = NULL;

  (void) bus;
  if (self->over)
    return G_SOURCE_CONTINUE;
  switch (GST_MESSAGE_TYPE (msg)) {
    case GST_MESSAGE_ERROR:
      gst_message_parse_error (msg, &e, &debug);
      gst_message_parse_error_details (msg, &details);
      self->on.error (GST_MESSAGE_SRC (msg), e, debug, details, self->data);
      end (self, ML_RUNNER_ERROR);
      break;
    case GST_MESSAGE_WARNING:
      gst_message_parse_warning (msg, &e, &debug);
      gst_message_parse_warning_details (msg, &details);
      self->on.warning (GST_MESSAGE_SRC (msg), e, debug, details,
          self->data);
      break;
    case GST_MESSAGE_EOS:
      if (self->finishing || !self->on.again || !self->on.again (self->data))
        end (self, ML_RUNNER_EOS);
      break;
    default:
      if (self->on.message)
        self->on.message (msg, self->data);
      break;
  }
  g_clear_error (&e);
  g_free (debug);
  return G_SOURCE_CONTINUE;
}

static GstPadProbeReturn
count_pictures (GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
  MLRunner *self = data;
  MLBatchMeta *b = ml_buffer_get_batch_meta (GST_PAD_PROBE_INFO_BUFFER (info));

  (void) pad;
  for (guint i = 0; b && i < ml_batch_meta_get_num_frames (b); i++) {
    guint id = ml_batch_meta_get_frame (b, i)->source_id;
    if (id < ML_MAX_BATCH_SIZE)
      __atomic_add_fetch (&self->count[id], 1, __ATOMIC_RELAXED);
  }
  return GST_PAD_PROBE_OK;
}

static gboolean
on_tick (gpointer data)
{
  MLRunner *self = data;
  self->on.tick (self->data);
  return G_SOURCE_CONTINUE;
}

static gboolean
on_timeout (gpointer data)
{
  end (data, ML_RUNNER_TIMEOUT);
  return G_SOURCE_REMOVE;
}

MLRunner *
ml_runner_new (GstElement *pipeline, const MLRunnerEvents *events,
    gpointer data, guint tick_s, const gchar *count_at,
    const gchar *count_pad)
{
  MLRunner *self = g_new0 (MLRunner, 1);
  GstElement *e;

  self->pipeline = gst_object_ref (pipeline);
  self->on = *events;
  self->data = data;
  self->tick_s = tick_s;
  if (count_at && (e = gst_bin_get_by_name (GST_BIN (pipeline), count_at))) {
    self->count_pad = gst_element_get_static_pad (e, count_pad);
    self->count_probe = gst_pad_add_probe (self->count_pad,
        GST_PAD_PROBE_TYPE_BUFFER, count_pictures, self, NULL);
    gst_object_unref (e);
  }
  self->bus = gst_element_get_bus (pipeline);
  gst_bus_add_watch (self->bus, on_message, self);
  return self;
}

gboolean
ml_runner_play (MLRunner *self, GstState state)
{
  GstMessage *msg;
  GError *e = NULL;
  gchar *debug = NULL;
  const GstStructure *details = NULL;

  if (gst_element_set_state (self->pipeline, state) ==
      GST_STATE_CHANGE_FAILURE) {
    self->over = TRUE;
    msg = gst_bus_pop_filtered (self->bus, GST_MESSAGE_ERROR);
    if (msg) {
      gst_message_parse_error (msg, &e, &debug);
      gst_message_parse_error_details (msg, &details);
    } else {
      g_set_error (&e, GST_CORE_ERROR, GST_CORE_ERROR_STATE_CHANGE,
          "pipeline failed to start");
    }
    self->on.error (msg ? GST_MESSAGE_SRC (msg) : NULL, e, debug, details,
        self->data);
    if (msg)
      gst_message_unref (msg);
    g_error_free (e);
    g_free (debug);
    return FALSE;
  }
  if (!self->t_start) {
    self->t_start = self->t_last = g_get_monotonic_time ();
    if (self->tick_s)
      self->timer = add_timer (self->tick_s, on_tick, self);
  }
  return TRUE;
}

void
ml_runner_finish (MLRunner *self)
{
  if (self->finishing || self->over)
    return;
  self->finishing = TRUE;
  gst_element_send_event (self->pipeline, gst_event_new_eos ());
  self->timeout = add_timer (EOS_TIMEOUT_S, on_timeout, self);
}

/* Elements may have something to say when they stop (messages that could not
 * be sent). What came before belongs to the end that has been told. */
static void
hear_last_words (MLRunner *self)
{
  GstMessage *msg;

  gst_bus_set_flushing (self->bus, TRUE);
  gst_bus_set_flushing (self->bus, FALSE);
  gst_element_set_state (self->pipeline, GST_STATE_READY);
  while ((msg = gst_bus_pop_filtered (self->bus, GST_MESSAGE_WARNING))) {
    GError *e = NULL;
    gchar *debug = NULL;
    const GstStructure *details = NULL;

    gst_message_parse_warning (msg, &e, &debug);
    gst_message_parse_warning_details (msg, &details);
    self->on.warning (GST_MESSAGE_SRC (msg), e, debug, details, self->data);
    g_clear_error (&e);
    g_free (debug);
    gst_message_unref (msg);
  }
}

void
ml_runner_free (MLRunner *self)
{
  self->over = TRUE;
  clear_timer (&self->timer);
  clear_timer (&self->timeout);
  gst_bus_remove_watch (self->bus);
  hear_last_words (self);
  gst_element_set_state (self->pipeline, GST_STATE_NULL);
  gst_object_unref (self->bus);
  if (self->count_pad) {
    gst_pad_remove_probe (self->count_pad, self->count_probe);
    gst_object_unref (self->count_pad);
  }
  gst_object_unref (self->pipeline);
  g_free (self);
}

guint64
ml_runner_get_count (MLRunner *self, guint source)
{
  g_return_val_if_fail (source < ML_MAX_BATCH_SIZE, 0);
  return __atomic_load_n (&self->count[source], __ATOMIC_RELAXED);
}

gchar *
ml_runner_perf_text (MLRunner *self, guint n_sources, gboolean total)
{
  gint64 now = g_get_monotonic_time ();
  gdouble dt = (now - self->t_last) / 1e6, all = (now - self->t_start) / 1e6;
  gdouble sum = 0;
  GString *s = g_string_new (total ? "**PERF (total):" : "**PERF:");

  for (guint i = 0; i < n_sources; i++) {
    guint64 n = ml_runner_get_count (self, i);
    gdouble fps = dt > 0 ? (n - self->last_count[i]) / dt : 0;
    gdouble avg = all > 0 ? n / all : 0;
    if (total)
      g_string_append_printf (s, "  %.2f", avg);
    else
      g_string_append_printf (s, "  %.2f (%.2f)", fps, avg);
    sum += total ? avg : fps;
    self->last_count[i] = n;
  }
  g_string_append_printf (s, "   | %.1f fps total", sum);
  self->t_last = now;
  return g_string_free (s, FALSE);
}

void
ml_runner_find_plugin (void)
{
  char exe[4096];
  uint32_t size = sizeof (exe);
  static const gchar *rel[] = {
    "../plugins/mlstream",                     /* build tree: build/tools */
    "../lib/gstreamer-1.0",                    /* meson install */
    "../share/gstreamer-1.0/plugins",          /* binary package */
    NULL
  };

  if (_NSGetExecutablePath (exe, &size) != 0)
    return;
  gchar *dir = g_path_get_dirname (exe);
  gboolean found = FALSE;
  for (const gchar **r = rel; *r && !found; r++) {
    gchar *p = g_build_filename (dir, *r, NULL);
    gchar *canon = g_canonicalize_filename (p, NULL);
    gchar *lib = g_build_filename (canon, "libgstmlstream.dylib", NULL);
    if (g_file_test (lib, G_FILE_TEST_EXISTS)) {
      const gchar *cur = g_getenv ("GST_PLUGIN_PATH");
      gchar *v = cur && *cur ? g_strjoin (":", canon, cur, NULL) :
          g_strdup (canon);
      g_setenv ("GST_PLUGIN_PATH", v, TRUE);
      g_free (v);
      found = TRUE;
    }
    g_free (lib);
    g_free (canon);
    g_free (p);
  }
  g_free (dir);
}
