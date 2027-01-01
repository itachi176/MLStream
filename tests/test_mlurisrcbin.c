/*
 * Integration tests for mlurisrcbin: file URIs, RTSP, and reconnection
 * (server killed and restarted, stream EOS, server never there), cameras that
 * are slow, missing or not to blame, whose clock is wrong, or that need TCP
 * or a password, all of these at once, and an application EOS on a live
 * source finishing the pipeline.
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

/* faults: options of rtsp-test-server, e.g. "--no-udp" */
static void
server_start_with (Server *s, gint port, const gchar *faults,
    const gchar *source)
{
  gchar *port_s = g_strdup_printf ("%d", port);
  gchar **opts = g_strsplit (faults, " ", -1);
  gchar *argv[16] = { (gchar *) server_bin, "--port", port_s };
  guint n = 3;
  GError *err = NULL;
  gint out_fd;

  for (guint i = 0; opts[i] && n < G_N_ELEMENTS (argv) - 2; i++)
    argv[n++] = opts[i];
  argv[n++] = (gchar *) source;
  argv[n] = NULL;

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
  g_strfreev (opts);
  g_free (port_s);
}

static void
server_start (Server *s, gint port, const gchar *source)
{
  server_start_with (s, port, "", source);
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

#define MAX_CAMERAS 8

typedef struct {
  GstElement *pipe;
  GstElement *sink;
  guint frames;
  guint from[MAX_CAMERAS];      /* the same, of each camera */
  gint64 last_frame_num;
  GstClockTime last_pts;        /* mux output = running time */
  guint pts_back;               /* batches not after the previous one */
  guint reconnects;
  guint error;                  /* ERROR messages */
  gboolean eos;
  gchar *error_msg;
  const gchar *secret;          /* must not be in any message */
} Run;

static void
run_start_in (Run *r, const gchar *src_props, GstState state)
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
  gst_element_set_state (r->pipe, state);
  g_free (desc);
}

static void
run_start (Run *r, const gchar *src_props)
{
  run_start_in (r, src_props, GST_STATE_PLAYING);
}

/* Everything an application can print of a message. */
static gchar *
message_text (GstMessage *m)
{
  const GstStructure *st = gst_message_get_structure (m);
  gchar *fields = st ? gst_structure_to_string (st) : NULL;
  gchar *debug = NULL, *text;
  GError *e = NULL;

  if (GST_MESSAGE_TYPE (m) == GST_MESSAGE_ERROR)
    gst_message_parse_error (m, &e, &debug);
  else if (GST_MESSAGE_TYPE (m) == GST_MESSAGE_WARNING)
    gst_message_parse_warning (m, &e, &debug);
  text = g_strdup_printf ("%s %s %s %s", GST_MESSAGE_TYPE_NAME (m),
      fields ? fields : "", e ? e->message : "", debug ? debug : "");
  g_clear_error (&e);
  g_free (debug);
  g_free (fields);
  return text;
}

static void
drain_bus (Run *r)
{
  GstBus *bus = gst_element_get_bus (r->pipe);
  GstMessage *m;

  while ((m = gst_bus_pop (bus))) {
    if (r->secret) {
      gchar *text = message_text (m);
      if (strstr (text, r->secret))
        g_error ("password in a message: %s", text);
      g_free (text);
    }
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
      const GstStructure *s = gst_message_get_structure (m);
      g_assert_true (g_str_has_prefix (gst_structure_get_string (s, "code"),
              "camera-"));
      g_assert_cmpstr (gst_structure_get_string (s, "text"), !=, "");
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
      MLFrameMeta *f = ml_batch_meta_get_frame (b, i);
      r->last_frame_num = f->frame_num;
      if (f->source_id < MAX_CAMERAS)
        r->from[f->source_id]++;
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

/* The next frames, against the time it is now: > 0 late, < 0 early. */
static void
run_lateness_ms (Run *r, gdouble *min, gdouble *max)
{
  *min = G_MAXDOUBLE;
  *max = -G_MAXDOUBLE;
  for (guint i = 0; i < 10; i++) {
    gdouble late;
    g_assert_cmpuint (run_pull (r, 1, 5), >, 0);
    late = GST_CLOCK_DIFF (r->last_pts,
        gst_element_get_current_running_time (r->pipe)) / 1e6;
    *min = MIN (*min, late);
    *max = MAX (*max, late);
  }
  g_test_message ("frames are %.0f..%.0f ms late", *min, *max);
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

/* Into the middle of a file, as a player does. (With sound: if the pictures
 * are lost, the demuxer waits for the sound that nobody plays yet.) */
static void
test_seek (void)
{
  gchar *path = g_build_filename (tmp_dir, "sound.mp4", NULL);
  gchar *desc = g_strdup_printf ("mp4mux name=mux ! filesink location=%s "
      "videotestsrc num-buffers=240 ! video/x-raw,width=320,height=240,"
      "framerate=30/1 ! vtenc_h264 realtime=false ! h264parse ! queue ! mux. "
      "audiotestsrc num-buffers=375 samplesperbuffer=1024 ! audio/x-raw,"
      "rate=48000 ! avenc_aac ! aacparse ! queue ! mux.", path);
  GError *err = NULL;
  GstElement *enc = gst_parse_launch (desc, &err);
  gchar *uri, *props;
  GstBus *bus;
  GstMessage *m;
  Run r;

  g_free (desc);
  if (err) {
    g_test_skip (err->message);
    g_error_free (err);
    gst_clear_object (&enc);
    g_free (path);
    return;
  }
  gst_element_set_state (enc, GST_STATE_PLAYING);
  bus = gst_element_get_bus (enc);
  m = gst_bus_timed_pop_filtered (bus, 30 * GST_SECOND,
      GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
  g_assert_true (m && GST_MESSAGE_TYPE (m) == GST_MESSAGE_EOS);
  gst_message_unref (m);
  gst_object_unref (bus);
  gst_element_set_state (enc, GST_STATE_NULL);
  gst_object_unref (enc);

  uri = gst_filename_to_uri (path, NULL);
  props = g_strdup_printf ("uri=%s", uri);
  /* at the end, and before anything was played */
  for (guint paused = 0; paused < 2; paused++) {
    run_start_in (&r, props, paused ? GST_STATE_PAUSED : GST_STATE_PLAYING);
    if (paused) {
      gst_element_get_state (r.pipe, NULL, NULL, 10 * GST_SECOND);
    } else {
      run_pull (&r, 1000, 20);
      g_assert_true (r.eos);
      r.eos = FALSE;
    }
    g_assert_true (gst_element_seek (r.pipe, 1.0, GST_FORMAT_TIME,
            GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE, GST_SEEK_TYPE_SET,
            5 * GST_SECOND, GST_SEEK_TYPE_SET, 7 * GST_SECOND));
    gst_element_set_state (r.pipe, GST_STATE_PLAYING);
    r.last_pts = GST_CLOCK_TIME_NONE;
    r.frames = 0;
    /* (the sink says "end" until the muxer has passed on the flush) */
    for (guint i = 0; i < 100 && r.frames < 58; i++) {
      g_usleep (20000);
      run_pull (&r, 1000, 2);
    }
    g_assert_cmpuint (r.frames, >=, 58);
    g_assert_cmpuint (r.frames, <=, 62);
    g_assert_cmpuint (r.pts_back, ==, 0);
    if (!paused)
      run_stop (&r);
  }
  run_stop (&r);
  g_unlink (path);
  g_free (props);
  g_free (uri);
  g_free (path);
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

/* Cameras that refuse the connection fail while the pipeline is still being
 * started. Their sources must not be started again while they are removed: a
 * critical warning (fatal in tests), a thread that stays for good, and
 * sometimes a crash. */
static void
test_refused_at_start (void)
{
  GString *desc = g_string_new ("mlstreammux name=m width=320 height=240 ! "
      "fakesink async=false");
  gint port = pick_port ();     /* where nobody listens */

  for (guint i = 0; i < MAX_CAMERAS; i++)
    g_string_append_printf (desc, " mlurisrcbin uri=rtsp://127.0.0.1:%d/cam%u "
        "reconnect-interval=1 ! m.sink_%u", port, i, i);
  for (guint i = 0; i < 20; i++) {
    GstElement *pipe = gst_parse_launch (desc->str, NULL);

    g_assert_nonnull (pipe);
    gst_element_set_state (pipe, GST_STATE_PLAYING);
    g_usleep (20000);
    gst_element_set_state (pipe, GST_STATE_NULL);
    gst_object_unref (pipe);
  }
  g_string_free (desc, TRUE);
}

/* Frames of each camera that leave the mux. */
static GstPadProbeReturn
count_frames (GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
  MLBatchMeta *b = ml_buffer_get_batch_meta (GST_PAD_PROBE_INFO_BUFFER (info));
  gint *from = data;

  for (guint i = 0; b && i < ml_batch_meta_get_num_frames (b); i++)
    g_atomic_int_inc (&from[ml_batch_meta_get_frame (b, i)->source_id]);
  return GST_PAD_PROBE_OK;
}

/* Cameras whose clock is 10 % slow and 4 % fast: after 7 s their timestamps
 * would be 700 ms late and 280 ms early. A display with both of them tells
 * the decoders to drop what comes too late: that was every frame of the slow
 * camera, for good. */
static void
test_clock_drift (void)
{
  static const gchar *faults[] = { "--clock 0.9", "--clock 1.04" };
  Server s[2];
  Run r[2];
  GstElement *display, *m;
  GstPad *pad;
  gint from[2] = { 0, 0 }, before[2];
  gchar *desc;

  for (guint i = 0; i < 2; i++) {
    gchar *props;
    server_start_with (&s[i], pick_port (), faults[i], "test");
    props = g_strdup_printf ("uri=rtsp://127.0.0.1:%d/cam0", s[i].port);
    run_start (&r[i], props);
    g_object_set (r[i].sink, "max-buffers", 1, "drop", TRUE, NULL);
    g_free (props);
  }
  desc = g_strdup_printf ("mlstreammux name=m width=320 height=240 ! "
      "fakesink sync=true qos=true max-lateness=5000000 "
      "mlurisrcbin uri=rtsp://127.0.0.1:%d/cam0 ! m.sink_0 "
      "mlurisrcbin uri=rtsp://127.0.0.1:%d/cam0 ! m.sink_1", s[0].port,
      s[1].port);
  display = gst_parse_launch (desc, NULL);
  g_assert_nonnull (display);
  m = gst_bin_get_by_name (GST_BIN (display), "m");
  pad = gst_element_get_static_pad (m, "src");
  gst_pad_add_probe (pad, GST_PAD_PROBE_TYPE_BUFFER, count_frames, from, NULL);
  gst_object_unref (pad);
  gst_object_unref (m);
  gst_element_set_state (display, GST_STATE_PLAYING);

  g_usleep (5 * G_USEC_PER_SEC);
  for (guint i = 0; i < 2; i++)
    before[i] = g_atomic_int_get (&from[i]);
  g_usleep (2 * G_USEC_PER_SEC);
  for (guint i = 0; i < 2; i++) {
    gint n = g_atomic_int_get (&from[i]) - before[i];
    g_test_message ("camera %u: %d frames in 2 s", i, n);
    g_assert_cmpint (n, >, 45);
  }
  gst_element_set_state (display, GST_STATE_NULL);
  gst_object_unref (display);
  g_free (desc);

  for (guint i = 0; i < 2; i++) {
    gdouble min, max;
    run_lateness_ms (&r[i], &min, &max);
    g_assert_cmpfloat (min, <, 350);
    g_assert_cmpfloat (max, >, -150);
    g_assert_cmpuint (r[i].pts_back, ==, 0);
    g_assert_cmpuint (r[i].reconnects, ==, 0);
    run_stop (&r[i]);
    server_kill (&s[i]);
  }
}

/* Cameras are told the right time while streaming: the video goes on. Over
 * UDP the timestamps restart at 0 then, over TCP they jump. */
static void
test_clock_set (void)
{
  static const struct
  {
    const gchar *fault, *protocol;
  } t[] = {
    {"--clock-set 60", "udp"}, {"--clock-set -60", "tcp"},
    {"--clock-set -2", "udp"},
  };
  Server s[G_N_ELEMENTS (t)];
  Run r[G_N_ELEMENTS (t)];
  gint64 until;

  for (guint i = 0; i < G_N_ELEMENTS (t); i++) {
    gchar *props;
    server_start_with (&s[i], pick_port (), t[i].fault, "test");
    props = g_strdup_printf ("uri=rtsp://127.0.0.1:%d/cam0 "
        "rtsp-protocols=%s", s[i].port, t[i].protocol);
    run_start (&r[i], props);
    g_free (props);
  }
  /* set after 3 s */
  until = g_get_monotonic_time () + (gint64) (5.5 * G_USEC_PER_SEC);
  while (g_get_monotonic_time () < until)
    for (guint i = 0; i < G_N_ELEMENTS (t); i++)
      run_pull (&r[i], 10, 0.02);
  for (guint i = 0; i < G_N_ELEMENTS (t); i++) {
    gdouble min, max;
    g_test_message ("%s, %s: %u frames", t[i].fault, t[i].protocol,
        r[i].frames);
    g_assert_cmpuint (r[i].frames, >, 130);
    run_lateness_ms (&r[i], &min, &max);
    g_assert_cmpfloat (min, <, 350);
    g_assert_cmpfloat (max, >, -150);
    g_assert_cmpuint (r[i].pts_back, ==, 0);
    g_assert_cmpuint (r[i].reconnects, ==, 0);
    run_stop (&r[i]);
    server_kill (&s[i]);
  }
}

/* RTP over UDP does not get through: TCP is tried before the connection
 * counts as dead. */
static void
test_udp_blocked (void)
{
  Server s;
  Run r;
  gchar *props;

  server_start_with (&s, pick_port (), "--no-udp", "test");
  props = g_strdup_printf ("uri=rtsp://127.0.0.1:%d/cam0 data-timeout=2",
      s.port);
  run_start (&r, props);
  g_assert_cmpuint (run_pull (&r, 30, 15), ==, 30);
  g_assert_cmpuint (r.reconnects, ==, 0);
  g_assert_false (r.error);
  run_stop (&r);
  server_kill (&s);
  g_free (props);
}

/* A camera with a password: it works, and no message has the password in
 * it, whatever happens to the connection. */
static void
test_password (void)
{
  Server s;
  Run r;
  gint port = pick_port ();
  gchar *props = g_strdup_printf ("uri=rtsp://admin:S3cr3tPw@127.0.0.1:%d/cam0"
      " reconnect-interval=1 reconnect-attempts=1 data-timeout=2", port);

  server_start_with (&s, port, "--login admin:S3cr3tPw", "test");
  run_start (&r, props);
  r.secret = "S3cr3tPw";
  g_assert_cmpuint (run_pull (&r, 30, 15), ==, 30);
  g_assert_cmpuint (r.reconnects, ==, 0);
  server_kill (&s);
  run_wait_bus (&r, 15, 1000);
  g_assert_cmpuint (r.reconnects, ==, 1);
  g_assert_nonnull (r.error_msg);
  g_assert_nonnull (strstr (r.error_msg, "rtsp://admin:***@127.0.0.1"));
  run_stop (&r);
  g_free (props);
}

/* The HTTP source tells the application about its request: the address, and
 * the login in a header. */
static void
test_http_login (void)
{
  GstElement *src = gst_element_factory_make ("mlurisrcbin", NULL);
  GstElement *child = GST_BIN_CHILDREN (src)->data;
  GstBus *bus = gst_bus_new ();
  GstStructure *headers = gst_structure_new ("request-headers",
      "Host", G_TYPE_STRING, "10.0.0.5",
      "Authorization", G_TYPE_STRING, "Basic YWRtaW46UzNjcjN0UHc=", NULL);
  GstMessage *m;
  gchar *text;

  gst_object_ref_sink (src);
  gst_element_set_bus (src, bus);
  gst_element_post_message (child, gst_message_new_element (GST_OBJECT (child),
          gst_structure_new ("http-headers",
              "uri", G_TYPE_STRING, "http://admin:S3cr3tPw@10.0.0.5/v.mp4",
              "http-status-code", G_TYPE_UINT, 200,
              "request-headers", GST_TYPE_STRUCTURE, headers, NULL)));
  m = gst_bus_pop (bus);
  g_assert_nonnull (m);
  g_assert_true (GST_MESSAGE_SRC (m) == GST_OBJECT (child));
  text = message_text (m);
  g_test_message ("%s", text);
  g_assert_null (strstr (text, "S3cr3tPw"));
  g_assert_null (strstr (text, "YWRtaW46"));
  g_assert_nonnull (strstr (text, "10.0.0.5/v.mp4"));
  g_assert_nonnull (strstr (text, "http-status-code=(uint)200"));
  g_assert_nonnull (strstr (text, "Host"));
  g_free (text);
  gst_message_unref (m);
  gst_structure_free (headers);
  gst_element_set_bus (src, NULL);
  gst_object_unref (bus);
  gst_object_unref (src);
}

/* Eight cameras, most of them with a problem: the good ones do not notice,
 * the others join as soon as they can. */
static void
test_many_cameras (void)
{
  enum { GOOD, OFFLINE, SLOW, NO_UDP, CLOCK, LOGIN, FAILS, SOUND };
  static const struct
  {
    const gchar *faults, *source;
  } cam[MAX_CAMERAS] = {
    [GOOD] = {"", "test"},
    [OFFLINE] = {NULL, NULL},
    [SLOW] = {"", "test"},
    [NO_UDP] = {"--no-udp", "test"},
    [CLOCK] = {"--clock 0.9", "test"},
    [LOGIN] = {"--login admin:S3cr3tPw", "test"},
    [FAILS] = {"", "test"},
    [SOUND] = {"", "test-audio"},
  };
  Server s[MAX_CAMERAS];
  GString *props = g_string_new (NULL);
  gdouble min, max;
  guint failed_at;
  gint port = pick_port ();
  Run r;

  /* the last one is linked to sink_0 by run_start () */
  for (gint i = MAX_CAMERAS - 1; i >= 0; i--) {
    s[i].port = port + i;
    if (cam[i].source)
      server_start_with (&s[i], s[i].port, cam[i].faults, cam[i].source);
    g_string_append_printf (props, "uri=rtsp://%s127.0.0.1:%d/cam0 "
        "data-timeout=3 reconnect-interval=1",
        i == LOGIN ? "admin:S3cr3tPw@" : "", s[i].port);
    if (i > 0)
      g_string_append_printf (props, " ! m.sink_%d mlurisrcbin ", i);
  }
  kill (s[SLOW].pid, SIGSTOP);
  run_start (&r, props->str);
  r.secret = "S3cr3tPw";

  /* nobody waits for the ones that need longer */
  run_pull (&r, G_MAXUINT, 3);
  g_assert_cmpuint (r.from[GOOD], >, 45);
  g_assert_cmpuint (r.from[CLOCK], >, 45);
  g_assert_cmpuint (r.from[LOGIN], >, 45);
  g_assert_cmpuint (r.from[FAILS], >, 45);
  g_assert_cmpuint (r.from[SOUND], >, 45);
  g_assert_cmpuint (r.from[SLOW], ==, 0);
  kill (s[SLOW].pid, SIGCONT);

  /* one goes away for 3 s */
  server_kill (&s[FAILS]);
  failed_at = r.from[FAILS];
  run_pull (&r, G_MAXUINT, 3);
  server_start (&s[FAILS], s[FAILS].port, "test");
  run_pull (&r, G_MAXUINT, 6);
  for (guint i = 0; i < MAX_CAMERAS; i++)
    g_test_message ("camera %u: %u frames", i, r.from[i]);
  g_assert_cmpuint (r.from[FAILS], >, failed_at + 30);
  g_assert_cmpuint (r.from[SLOW], >, 45);
  g_assert_cmpuint (r.from[NO_UDP], >, 45);
  g_assert_cmpuint (r.from[OFFLINE], ==, 0);

  /* 12 s at 30 fps, less the time to connect */
  g_assert_cmpuint (r.from[GOOD], >, 290);
  g_assert_cmpuint (r.from[SOUND], >, 290);
  g_assert_false (r.error);
  /* a batch has the time of its earliest frame: one late camera would make
   * all of them late */
  run_lateness_ms (&r, &min, &max);
  g_assert_cmpfloat (min, <, 350);
  g_assert_cmpfloat (max, >, -150);

  check_app_eos (&r);
  run_stop (&r);
  for (guint i = 0; i < MAX_CAMERAS; i++)
    if (cam[i].source)
      server_kill (&s[i]);
  g_string_free (props, TRUE);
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
  g_test_add_func ("/urisrcbin/seek", test_seek);
  g_test_add_func ("/urisrcbin/rtsp", test_rtsp);
  g_test_add_func ("/urisrcbin/reconnect-after-server-restart",
      test_reconnect_after_server_restart);
  g_test_add_func ("/urisrcbin/reconnect-on-eos", test_reconnect_on_eos);
  g_test_add_func ("/urisrcbin/give-up", test_give_up);
  g_test_add_func ("/urisrcbin/app-eos", test_app_eos);
  g_test_add_func ("/urisrcbin/app-eos-while-reconnecting",
      test_app_eos_while_reconnecting);
  g_test_add_func ("/urisrcbin/offline-camera", test_offline_camera);
  g_test_add_func ("/urisrcbin/refused-at-start", test_refused_at_start);
  g_test_add_func ("/urisrcbin/slow-connection", test_slow_connection);
  g_test_add_func ("/urisrcbin/blocked-downstream", test_blocked_downstream);
  g_test_add_func ("/urisrcbin/clock-drift", test_clock_drift);
  g_test_add_func ("/urisrcbin/clock-set", test_clock_set);
  g_test_add_func ("/urisrcbin/udp-blocked", test_udp_blocked);
  g_test_add_func ("/urisrcbin/password", test_password);
  g_test_add_func ("/urisrcbin/http-login", test_http_login);
  g_test_add_func ("/urisrcbin/many-cameras", test_many_cameras);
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
