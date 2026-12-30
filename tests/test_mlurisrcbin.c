/*
 * Integration tests for mlurisrcbin: file URIs, RTSP, and reconnection
 * (server killed and restarted, stream EOS, server never there), cameras that
 * are slow, missing or not to blame, and an application EOS on a live source
 * finishing the pipeline.
 * RTSP cameras are simulated with tools/rtsp-test-server ($RTSP_TEST_SERVER).
 */
#include <glib/gstdio.h>
#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <mlstream/mlbatchmeta.h>
#include <signal.h>

static const gchar *server_bin;
static gchar *tmp_dir;

/* ---- fake camera --------------------------------------------------------- */

typedef struct {
  GPid pid;
  gint port;
} Server;

static void
server_start (Server *s, gint port, const gchar *source)
{
  gchar *port_s = g_strdup_printf ("%d", port);
  gchar *argv[] = { (gchar *) server_bin, "--port", port_s, (gchar *) source,
    NULL
  };
  GError *err = NULL;
  gint out_fd;

  s->port = port;
  g_assert_true (g_spawn_async_with_pipes (NULL, argv, NULL,
          G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL,
          &s->pid, NULL, &out_fd, NULL, &err));
  g_assert_no_error (err);

  /* wait for "ready" */
  GIOChannel *ch = g_io_channel_unix_new (out_fd);
  gchar *line = NULL;
  gboolean ready = FALSE;
  while (!ready && g_io_channel_read_line (ch, &line, NULL, NULL, NULL) ==
      G_IO_STATUS_NORMAL) {
    ready = g_str_has_prefix (line, "ready");
    g_free (line);
  }
  g_io_channel_shutdown (ch, FALSE, NULL);
  g_io_channel_unref (ch);
  g_assert_true (ready);
  g_free (port_s);
}

static void
server_kill (Server *s)
{
  kill (s->pid, SIGKILL);
  waitpid (s->pid, NULL, 0);
  g_spawn_close_pid (s->pid);
  s->pid = 0;
}

static gint
pick_port (void)
{
  return 20000 + g_random_int_range (0, 20000);
}

/* ---- pipeline driver ----------------------------------------------------- */

typedef struct {
  GstElement *pipe;
  GstElement *sink;
  guint frames;
  gint64 last_frame_num;
  GstClockTime last_pts;        /* mux output = running time */
  guint pts_back;               /* batches not after the previous one */
  guint reconnects;
  guint error;                  /* ERROR messages */
  gboolean eos;
  gchar *error_msg;
} Run;

static void
run_start (Run *r, const gchar *src_props)
{
  GError *err = NULL;
  gchar *desc = g_strdup_printf ("mlurisrcbin name=src %s ! m.sink_0 "
      "mlstreammux name=m width=320 height=240 ! appsink name=sink "
      "sync=false", src_props);

  memset (r, 0, sizeof (*r));
  r->last_frame_num = -1;
  r->last_pts = GST_CLOCK_TIME_NONE;
  r->pipe = gst_parse_launch (desc, &err);
  g_assert_no_error (err);
  r->sink = gst_bin_get_by_name (GST_BIN (r->pipe), "sink");
  gst_element_set_state (r->pipe, GST_STATE_PLAYING);
  g_free (desc);
}

static void
drain_bus (Run *r)
{
  GstBus *bus = gst_element_get_bus (r->pipe);
  GstMessage *m;

  while ((m = gst_bus_pop (bus))) {
    if (GST_MESSAGE_TYPE (m) == GST_MESSAGE_ERROR) {
      GError *e = NULL;
      gst_message_parse_error (m, &e, NULL);
      r->error++;
      g_free (r->error_msg);
      r->error_msg = g_strdup_printf ("%s: %s",
          GST_OBJECT_NAME (GST_MESSAGE_SRC (m)), e->message);
      g_printerr ("bus error from %s\n", r->error_msg);
      g_error_free (e);
    } else if (GST_MESSAGE_TYPE (m) == GST_MESSAGE_EOS) {
      r->eos = TRUE;
    } else if (GST_MESSAGE_TYPE (m) == GST_MESSAGE_ELEMENT &&
        gst_message_has_name (m, "ml-source-reconnect")) {
      r->reconnects++;
    }
    gst_message_unref (m);
  }
  gst_object_unref (bus);
}

/* Pull until `want` more frames arrived or `secs` passed. */
static guint
run_pull (Run *r, guint want, gdouble secs)
{
  gint64 until = g_get_monotonic_time () + (gint64) (secs * G_USEC_PER_SEC);
  guint got = 0;

  while (got < want && g_get_monotonic_time () < until) {
    GstSample *s = gst_app_sink_try_pull_sample (GST_APP_SINK (r->sink),
        100 * GST_MSECOND);
    drain_bus (r);
    if (!s) {
      if (gst_app_sink_is_eos (GST_APP_SINK (r->sink))) {
        /* the bus EOS follows the sink's shortly */
        gint64 t = g_get_monotonic_time () + 2 * G_USEC_PER_SEC;
        while (!r->eos && g_get_monotonic_time () < t) {
          g_usleep (20000);
          drain_bus (r);
        }
        break;
      }
      continue;
    }
    GstClockTime pts = GST_BUFFER_PTS (gst_sample_get_buffer (s));
    if (GST_CLOCK_TIME_IS_VALID (r->last_pts) && pts <= r->last_pts)
      r->pts_back++;
    r->last_pts = pts;
    MLBatchMeta *b = ml_buffer_get_batch_meta (gst_sample_get_buffer (s));
    for (guint i = 0; b && i < ml_batch_meta_get_num_frames (b); i++) {
      r->last_frame_num = ml_batch_meta_get_frame (b, i)->frame_num;
      got++;
    }
    gst_sample_unref (s);
  }
  r->frames += got;
  drain_bus (r);
  return got;
}

/* Wait (without frames) until a condition on the bus, max secs. */
static void
run_wait_bus (Run *r, gdouble secs, guint min_reconnects)
{
  gint64 until = g_get_monotonic_time () + (gint64) (secs * G_USEC_PER_SEC);
  while (g_get_monotonic_time () < until && !r->error &&
      r->reconnects < min_reconnects) {
    GstSample *s = gst_app_sink_try_pull_sample (GST_APP_SINK (r->sink),
        100 * GST_MSECOND);
    if (s)
      gst_sample_unref (s);
    drain_bus (r);
  }
}

/* Minimum latency reported by the source (what the mux and sinks wait). */
static GstClockTime
run_latency (Run *r)
{
  GstElement *src = gst_bin_get_by_name (GST_BIN (r->pipe), "src");
  GstPad *pad = gst_element_get_static_pad (src, "src");
  GstQuery *q = gst_query_new_latency ();
  GstClockTime min = 0;

  g_assert_true (gst_pad_query (pad, q));
  gst_query_parse_latency (q, NULL, &min, NULL);
  gst_query_unref (q);
  gst_object_unref (pad);
  gst_object_unref (src);
  return min;
}

static void
run_stop (Run *r)
{
  gst_element_set_state (r->pipe, GST_STATE_NULL);
  gst_object_unref (r->sink);
  gst_object_unref (r->pipe);
  g_free (r->error_msg);
}

/* ---- clips ---------------------------------------------------------------- */

static gchar *
make_clip (guint frames)
{
  gchar *path = g_strdup_printf ("%s/clip_%u.mp4", tmp_dir, frames);
  gchar *desc = g_strdup_printf ("videotestsrc num-buffers=%u ! "
      "video/x-raw,width=320,height=240,framerate=30/1 ! "
      "vtenc_h264 realtime=false allow-frame-reordering=true ! h264parse ! "
      "mp4mux ! filesink location=%s", frames, path);
  GError *err = NULL;
  GstElement *p = gst_parse_launch (desc, &err);
  GstBus *bus;
  GstMessage *m;

  g_assert_no_error (err);
  bus = gst_element_get_bus (p);
  gst_element_set_state (p, GST_STATE_PLAYING);
  m = gst_bus_timed_pop_filtered (bus, 30 * GST_SECOND,
      GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
  g_assert_true (m && GST_MESSAGE_TYPE (m) == GST_MESSAGE_EOS);
  gst_message_unref (m);
  gst_element_set_state (p, GST_STATE_NULL);
  gst_object_unref (bus);
  gst_object_unref (p);
  g_free (desc);
  return path;
}

/* ---- tests ---------------------------------------------------------------- */

static void
test_file_uri (void)
{
  gchar *clip = make_clip (45);
  gchar *uri = gst_filename_to_uri (clip, NULL);
  gchar *props = g_strdup_printf ("uri=%s", uri);
  Run r;

  run_start (&r, props);
  run_pull (&r, 1000, 20);
  /* vtenc may drop one frame under load */
  g_assert_cmpuint (r.frames, >=, 44);
  g_assert_true (r.eos);
  g_assert_false (r.error);
  g_assert_cmpuint (r.reconnects, ==, 0);
  run_stop (&r);
  g_free (props);
  g_free (uri);
  g_free (clip);
}

static void
test_rtsp (void)
{
  Server s;
  Run r;
  gchar *props;

  server_start (&s, pick_port (), "test");
  props = g_strdup_printf ("uri=rtsp://127.0.0.1:%d/cam0", s.port);
  run_start (&r, props);
  g_assert_cmpuint (run_pull (&r, 60, 15), ==, 60);
  g_assert_false (r.error);
  run_stop (&r);
  server_kill (&s);
  g_free (props);
}

/* Server dies mid-stream: no pipeline error, reconnect attempts while it is
 * down, frames resume once it is back. */
static void
test_reconnect_after_server_restart (void)
{
  Server s;
  Run r;
  gint port = pick_port ();
  gchar *props = g_strdup_printf ("uri=rtsp://127.0.0.1:%d/cam0 "
      "reconnect-interval=1 data-timeout=2", port);

  server_start (&s, port, "test");
  run_start (&r, props);
  g_assert_cmpuint (run_pull (&r, 30, 15), ==, 30);
  gint64 before = r.last_frame_num;

  server_kill (&s);
  run_wait_bus (&r, 10, 1);
  g_assert_false (r.error);
  g_assert_cmpuint (r.reconnects, >=, 1);

  server_start (&s, port, "test");
  g_assert_cmpuint (run_pull (&r, 30, 20), ==, 30);
  g_assert_false (r.error);
  /* same source pad, frame numbering continues */
  g_assert_cmpint (r.last_frame_num, >, before);
  /* running time continues across the reconnect */
  g_assert_cmpuint (r.pts_back, ==, 0);

  run_stop (&r);
  server_kill (&s);
  g_free (props);
}

/* A finite stream ends (EOS): mlurisrcbin reconnects and it plays again. */
static void
test_reconnect_on_eos (void)
{
  gchar *clip = make_clip (30);       /* 1 s */
  Server s;
  Run r;
  gint port = pick_port ();
  gchar *props = g_strdup_printf ("uri=rtsp://127.0.0.1:%d/cam0 "
      "reconnect-interval=1 latency=100", port);

  server_start (&s, port, clip);
  run_start (&r, props);
  /* more frames than the clip has: it must have restarted */
  g_assert_cmpuint (run_pull (&r, 50, 20), ==, 50);
  g_assert_cmpuint (r.reconnects, >=, 1);
  g_assert_false (r.error);
  g_assert_false (r.eos);
  /* no frame lost at the end of each connection (held for reordering) and
   * running time keeps increasing across reconnects */
  g_assert_cmpuint (r.pts_back, ==, 0);
  /* it reports the B-frame delay too, not only the network's */
  g_assert_cmpuint (run_latency (&r), >=, 130 * GST_MSECOND);
  run_stop (&r);
  server_kill (&s);
  g_free (props);
  g_free (clip);
}

/* Nobody listening: after reconnect-attempts the bin gives up with an error
 * (and never before). */
static void
test_give_up (void)
{
  Run r;
  gchar *props = g_strdup_printf ("uri=rtsp://127.0.0.1:%d/cam0 "
      "reconnect-interval=1 reconnect-attempts=2 data-timeout=1", pick_port ());

  run_start (&r, props);
  run_wait_bus (&r, 20, 1000);
  g_assert_true (r.error);
  g_assert_nonnull (strstr (r.error_msg, "giving up"));
  g_assert_cmpuint (r.reconnects, ==, 2);
  /* one error: the watchdog does not start over */
  g_usleep (2 * G_USEC_PER_SEC);
  drain_bus (&r);
  g_assert_cmpuint (r.error, ==, 1);
  run_stop (&r);
  g_free (props);
}

/* Application EOS (gst-launch -e, recording apps) must finish the pipeline
 * instead of being taken for "the camera ended" and reconnected, both while
 * streaming and while a reconnect is pending (source torn down). */
static void
check_app_eos (Run *r)
{
  guint reconnects = r->reconnects;
  gint64 until = g_get_monotonic_time () + 5 * G_USEC_PER_SEC;

  g_assert_true (gst_element_send_event (r->pipe, gst_event_new_eos ()));
  while (!r->eos && !r->error && g_get_monotonic_time () < until) {
    GstSample *smp = gst_app_sink_try_pull_sample (GST_APP_SINK (r->sink),
        100 * GST_MSECOND);
    if (smp)
      gst_sample_unref (smp);
    drain_bus (r);
  }
  g_assert_true (r->eos);
  g_assert_false (r->error);
  g_assert_cmpuint (r->reconnects, ==, reconnects);
}

/* With sound: the audio track is not used, but must not be waited for. */
static void
test_app_eos (void)
{
  Server s;
  Run r;
  gint port = pick_port ();
  gchar *props = g_strdup_printf ("uri=rtsp://127.0.0.1:%d/cam0 "
      "reconnect-interval=1", port);

  server_start (&s, port, "test-audio");
  run_start (&r, props);
  g_assert_cmpuint (run_pull (&r, 30, 15), ==, 30);
  check_app_eos (&r);
  run_stop (&r);
  server_kill (&s);
  g_free (props);
}

static void
test_app_eos_while_reconnecting (void)
{
  Server s;
  Run r;
  gint port = pick_port ();
  gchar *props = g_strdup_printf ("uri=rtsp://127.0.0.1:%d/cam0 "
      "reconnect-interval=30 data-timeout=1", port);

  server_start (&s, port, "test");
  run_start (&r, props);
  g_assert_cmpuint (run_pull (&r, 30, 15), ==, 30);
  server_kill (&s);
  run_wait_bus (&r, 10, 1);             /* now waiting 30 s to reconnect */
  g_assert_cmpuint (r.reconnects, ==, 1);
  check_app_eos (&r);
  run_stop (&r);
  g_free (props);
}

/* A camera that cannot be reached must not hold back the others, nor the end
 * of the pipeline. */
static void
test_offline_camera (void)
{
  Server s;
  Run r;
  gchar *props;

  server_start (&s, pick_port (), "test");
  props = g_strdup_printf ("uri=rtsp://127.0.0.1:%d/cam0 ! m.sink_1 "
      "mlurisrcbin uri=rtsp://127.0.0.1:%d/none reconnect-interval=30",
      s.port, pick_port ());
  run_start (&r, props);
  g_assert_cmpuint (run_pull (&r, 60, 15), ==, 60);
  check_app_eos (&r);
  run_stop (&r);
  server_kill (&s);
  g_free (props);
}

/* A camera that takes 2 s to answer: its frames get the running time they
 * arrive at. Starting from 0 they would be 2 s late in every sink, and never
 * in the same batch as another camera's. */
static void
test_slow_connection (void)
{
  Server s;
  Run r;
  gchar *props;

  server_start (&s, pick_port (), "test");
  props = g_strdup_printf ("uri=rtsp://127.0.0.1:%d/cam0", s.port);
  kill (s.pid, SIGSTOP);
  run_start (&r, props);
  g_usleep (2 * G_USEC_PER_SEC);
  kill (s.pid, SIGCONT);
  g_assert_cmpuint (run_pull (&r, 10, 15), ==, 10);
  g_assert_cmpuint (r.reconnects, ==, 0);
  g_assert_cmpuint (r.last_pts + GST_SECOND, >,
      gst_element_get_current_running_time (r.pipe));
  run_stop (&r);
  server_kill (&s);
  g_free (props);
}

/* Downstream takes no frame for longer than data-timeout: not the camera's
 * fault, no reconnect. Stopping meanwhile must not hang either. */
static void
test_blocked_downstream (void)
{
  Server s;
  Run r;
  gchar *props;

  server_start (&s, pick_port (), "test");
  props = g_strdup_printf ("uri=rtsp://127.0.0.1:%d/cam0 data-timeout=1 "
      "reconnect-interval=1", s.port);
  run_start (&r, props);
  g_object_set (r.sink, "max-buffers", 1, NULL);
  g_assert_cmpuint (run_pull (&r, 10, 15), ==, 10);
  g_usleep (3 * G_USEC_PER_SEC);
  g_assert_cmpuint (run_pull (&r, 30, 15), ==, 30);
  g_assert_cmpuint (r.reconnects, ==, 0);
  g_assert_false (r.error);
  g_usleep (3 * G_USEC_PER_SEC);
  run_stop (&r);
  server_kill (&s);
  g_free (props);
}

int
main (int argc, char **argv)
{
  int ret;

  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);

  server_bin = g_getenv ("RTSP_TEST_SERVER");
  g_assert_nonnull (server_bin);
  tmp_dir = g_dir_make_tmp ("mlurisrcbin-test-XXXXXX", NULL);

  g_test_add_func ("/urisrcbin/file-uri", test_file_uri);
  g_test_add_func ("/urisrcbin/rtsp", test_rtsp);
  g_test_add_func ("/urisrcbin/reconnect-after-server-restart",
      test_reconnect_after_server_restart);
  g_test_add_func ("/urisrcbin/reconnect-on-eos", test_reconnect_on_eos);
  g_test_add_func ("/urisrcbin/give-up", test_give_up);
  g_test_add_func ("/urisrcbin/app-eos", test_app_eos);
  g_test_add_func ("/urisrcbin/app-eos-while-reconnecting",
      test_app_eos_while_reconnecting);
  g_test_add_func ("/urisrcbin/offline-camera", test_offline_camera);
  g_test_add_func ("/urisrcbin/slow-connection", test_slow_connection);
  g_test_add_func ("/urisrcbin/blocked-downstream", test_blocked_downstream);
  ret = g_test_run ();

  GDir *d = g_dir_open (tmp_dir, 0, NULL);
  const gchar *n;
  while (d && (n = g_dir_read_name (d))) {
    gchar *p = g_build_filename (tmp_dir, n, NULL);
    g_remove (p);
    g_free (p);
  }
  if (d)
    g_dir_close (d);
  g_rmdir (tmp_dir);
  return ret;
}
