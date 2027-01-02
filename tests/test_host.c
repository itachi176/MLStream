/* mlstream-host, from the side of the application: commands and answers,
 * pictures, and what happens when one of the two dies. */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>

#include <glib/gstdio.h>
#include <gst/gst.h>
#include <json-glib/json-glib.h>
#include <mlstream/mlpictureport.h>

static const gchar *exe;        /* mlstream-host */
static gchar *self;             /* this program */
static gchar *tmp;

typedef struct {
  GPid pid;
  int in;
  FILE *out;
  gchar *answer;                /* the last line */
  guint rows, issues;
} Host;

static void
host_start (Host *h, const gchar *pictures)
{
  const gchar *argv[] = { exe, pictures ? "--pictures" : NULL, pictures,
    NULL
  };
  int out;
  GError *err = NULL;

  memset (h, 0, sizeof (*h));
  g_spawn_async_with_pipes (NULL, (gchar **) argv, NULL,
      G_SPAWN_DO_NOT_REAP_CHILD, NULL, NULL, &h->pid, &h->in, &out, NULL,
      &err);
  g_assert_no_error (err);
  fcntl (h->in, F_SETFD, FD_CLOEXEC);
  h->out = fdopen (out, "r");
}

static void
tell (Host *h, const gchar *format, ...)
{
  va_list args;
  gchar *text;

  va_start (args, format);
  text = g_strdup_vprintf (format, args);
  va_end (args);
  g_strdelimit (text, "'", '"');
  g_assert_cmpint (write (h->in, text, strlen (text)), ==,
      (gssize) strlen (text));
  g_assert_cmpint (write (h->in, "\n", 1), ==, 1);
  g_free (text);
}

/* Reads until an answer of this kind; every line must be JSON. */
static JsonObject *
wait_for (Host *h, const gchar *is)
{
  static JsonNode *last;
  char *line = NULL;
  size_t size = 0;

  while (getline (&line, &size, h->out) > 0) {
    const gchar *what;
    g_clear_pointer (&last, json_node_unref);
    last = json_from_string (line, NULL);
    if (!last)
      g_error ("not JSON: %s", line);
    what = json_object_get_string_member (json_node_get_object (last), "is");
    h->rows += g_str_equal (what, "rows");
    if (g_str_equal (what, "issue")) {
      g_test_message ("%s", line);
      h->issues++;
    }
    if (g_str_equal (what, is)) {
      free (line);
      return json_node_get_object (last);
    }
    if (g_str_equal (what, "error") || g_str_equal (what, "ended"))
      g_error ("waiting for %s: %s", is, line);
  }
  g_error ("waiting for %s: the host is gone", is);
  return NULL;
}

static gint
host_end (Host *h)
{
  gint status;

  close (h->in);
  g_assert_cmpint (waitpid (h->pid, &status, 0), ==, h->pid);
  fclose (h->out);
  return status;
}

#define NUMBER(o, key) json_object_get_int_member (o, key)

#define FLOW(end) "{'version': 1, 'nodes': [{'id': 'in', 'type': 'source', " \
    "'set': {'v': ['clip.mp4'], 'end': '" end "'}}, {'id': 's', 'type': " \
    "'save', 'set': {'file': 'out.csv', 'when': 'all'}}, {'id': 'out', " \
    "'type': 'show'}], 'wires': [['in', 's'], ['in', 'out']]}"

/* ---- commands ------------------------------------------------------------- */

static void
test_commands (void)
{
  Host h;
  JsonObject *o;

  host_start (&h, NULL);
  o = wait_for (&h, "hello");
  g_assert_cmpint (NUMBER (o, "protocol"), ==, 1);
  g_assert_cmpstr (json_object_get_string_member (o, "version"), !=, "");

  /* what makes no sense is answered, and the host goes on */
  tell (&h, "no JSON");
  wait_for (&h, "error");
  tell (&h, "{'do': 'dance', 'n': 7}");
  g_assert_cmpint (NUMBER (wait_for (&h, "error"), "n"), ==, 7);
  tell (&h, "{'do': 'set', 'n': 8, 'node': 's', 'set': {}}");
  wait_for (&h, "error");
  tell (&h, "{'do': 'start', 'n': 9, 'flow': {'version': 9}}");
  wait_for (&h, "error");
  tell (&h, "{'do': 'start', 'n': 10, 'flow': {'version': 1, 'nodes': []}}");
  wait_for (&h, "error");
  g_assert_cmpuint (h.issues, ==, 1);   /* no-source */
  tell (&h, "{'do': 'password', 'n': 11, 'host': null, 'password': 'x'}");
  wait_for (&h, "ok");
  tell (&h, "{'do': 'stop', 'n': 12}");
  g_assert_cmpint (NUMBER (wait_for (&h, "ok"), "n"), ==, 12);

  /* run, change, run again in place of it */
  tell (&h, "{'do': 'start', 'n': 13, 'dir': '%s', 'watch': 's', 'flow': "
      FLOW ("loop") "}", tmp);
  g_assert_cmpint (NUMBER (wait_for (&h, "started"), "n"), ==, 13);
  tell (&h, "{'do': 'set', 'n': 14, 'node': 's', 'set': {'when': 'nope'}}");
  wait_for (&h, "error");
  tell (&h, "{'do': 'set', 'n': 15, 'node': 'in', 'set': {'size': '720p'}}");
  g_assert_true (json_object_get_boolean_member (wait_for (&h, "ok"),
          "restart"));
  g_assert_cmpint (NUMBER (wait_for (&h, "stats"), "run"), ==, 13);
  g_assert_cmpuint (h.rows, >, 0);
  tell (&h, "{'do': 'start', 'n': 16, 'dir': '%s', 'flow': " FLOW ("stop")
      "}", tmp);
  o = wait_for (&h, "ended");
  g_assert_cmpint (NUMBER (o, "run"), ==, 13);
  g_assert_cmpstr (json_object_get_string_member (o, "why"), ==, "stopped");
  wait_for (&h, "started");
  o = wait_for (&h, "ended");
  g_assert_cmpint (NUMBER (o, "run"), ==, 16);
  g_assert_cmpstr (json_object_get_string_member (o, "why"), ==, "done");
  g_assert_cmpint (host_end (&h), ==, 0);
}

/* ---- pictures --------------------------------------------------------------- */

typedef struct {
  GMutex lock;
  guint n[3];                   /* of each kind */
  guint64 last;
  MLPictureAbout about;
  gint delay;                   /* us; atomic */
} Seen;

static void
on_picture (const MLPictureAbout *about, CVPixelBufferRef pb, gpointer data)
{
  Seen *s = data;

  g_assert_cmpuint (about->kind, <, 3);
  g_assert_cmpuint (CVPixelBufferGetWidth (pb), >, 0);
  g_assert_cmpint (CVPixelBufferLockBaseAddress (pb,
          kCVPixelBufferLock_ReadOnly), ==, 0);
  g_assert_nonnull (CVPixelBufferGetBaseAddressOfPlane (pb, 0));
  CVPixelBufferUnlockBaseAddress (pb, kCVPixelBufferLock_ReadOnly);
  g_usleep ((gulong) g_atomic_int_get (&s->delay));
  g_mutex_lock (&s->lock);
  if (about->kind == ML_PICTURE_FRAME && s->n[about->kind])
    g_assert_cmpuint (about->image, ==, s->last + 1);
  s->last = about->image;
  s->n[about->kind]++;
  s->about = *about;
  g_mutex_unlock (&s->lock);
}

static MLPicturePort *
listen_for (Seen *s)
{
  GError *err = NULL;
  MLPicturePort *port;

  memset (s, 0, sizeof (*s));
  g_mutex_init (&s->lock);
  port = ml_picture_port_listen (on_picture, s, &err);
  g_assert_no_error (err);
  return port;
}

static guint
count (Seen *s, MLPictureKind kind)
{
  guint n;
  g_mutex_lock (&s->lock);
  n = s->n[kind];
  g_mutex_unlock (&s->lock);
  return n;
}

static void
wait_pictures (Seen *s, MLPictureKind kind, guint n)
{
  for (guint i = 0; i < 300; i++) {
    if (count (s, kind) >= n)
      return;
    g_usleep (10000);
  }
  g_error ("%u pictures, not %u", count (s, kind), n);
}

/* All pictures and rows of a test come, also to a slow application. */
static void
test_part (void)
{
  Seen s;
  MLPicturePort *port = listen_for (&s);
  Host h;

  host_start (&h, ml_picture_port_get_name (port));
  wait_for (&h, "hello");
  g_atomic_int_set (&s.delay, 20000);
  tell (&h, "{'do': 'test', 'n': 1, 'dir': '%s', 'from': 0.5, 'to': 1.5, "
      "'flow': " FLOW ("stop") "}", tmp);
  g_assert_cmpfloat_with_epsilon (json_object_get_double_member (wait_for
          (&h, "started"), "length"), 2.0, 0.05);
  wait_for (&h, "ended");
  wait_pictures (&s, ML_PICTURE_FRAME, 30);
  g_assert_cmpuint (count (&s, ML_PICTURE_FRAME), ==, 30);
  g_assert_cmpuint (s.about.run, ==, 1);
  g_assert_cmpuint (s.about.width, ==, 320);
  g_assert_cmpuint (s.about.height, ==, 240);
  g_assert_cmpuint (h.rows, >=, 30);
  g_assert_cmpint (host_end (&h), ==, 0);
  ml_picture_port_free (port);
}

/* A flow that runs does not wait for a slow application. */
static void
test_show (void)
{
  for (guint slow = 0; slow < 2; slow++) {
    Seen s;
    MLPicturePort *port = listen_for (&s);
    JsonObject *o;
    gint64 t;
    Host h;

    g_atomic_int_set (&s.delay, slow ? 200000 : 0);
    host_start (&h, ml_picture_port_get_name (port));
    wait_for (&h, "hello");
    t = g_get_monotonic_time ();
    tell (&h, "{'do': 'start', 'n': 1, 'dir': '%s', 'pictures': true, "
        "'flow': " FLOW ("stop") "}", tmp);
    wait_for (&h, "started");
    o = wait_for (&h, "did");
    g_assert_cmpint (NUMBER (o, "run"), ==, 1);
    g_assert_cmpstr (json_object_get_string_member (o, "node"), ==, "s");
    g_assert_cmpint (NUMBER (o, "count"), >, 0);
    g_assert_true (g_str_has_suffix (json_object_get_string_member (o,
                "file"), "/out.csv"));
    wait_for (&h, "ended");
    t = g_get_monotonic_time () - t;
    g_test_message ("%u pictures in %g s", count (&s, ML_PICTURE_SHOW), t / 1e6);
    g_assert_cmpint (t, <, 5 * G_TIME_SPAN_SECOND);
    g_assert_cmpuint (count (&s, ML_PICTURE_SHOW), >, slow ? 3 : 50);
    if (slow)
      g_assert_cmpuint (count (&s, ML_PICTURE_SHOW), <, 30);
    g_assert_cmpint (host_end (&h), ==, 0);
    ml_picture_port_free (port);
  }
}

static void
test_probe (void)
{
  Seen s;
  MLPicturePort *port = listen_for (&s);
  gint64 t;
  JsonObject *o;
  Host h;

  host_start (&h, ml_picture_port_get_name (port));
  wait_for (&h, "hello");
  tell (&h, "{'do': 'probe', 'n': 1, 'dir': '%s', 'file': 'clip.mp4', "
      "'at': 1}", tmp);
  o = wait_for (&h, "probed");
  g_assert_cmpint (NUMBER (o, "width"), ==, 320);
  g_assert_cmpint (NUMBER (o, "height"), ==, 240);
  g_assert_cmpfloat_with_epsilon (json_object_get_double_member (o,
          "length"), 2.0, 0.05);
  wait_pictures (&s, ML_PICTURE_PROBE, 1);
  g_assert_cmpfloat_with_epsilon (s.about.video_time, 1.0, 0.05);

  tell (&h, "{'do': 'probe', 'n': 2, 'dir': '%s', 'file': 'no.mp4'}", tmp);
  wait_for (&h, "error");
  g_assert_cmpuint (h.issues, ==, 1);
  t = g_get_monotonic_time ();
  tell (&h, "{'do': 'probe', 'n': 3, 'camera': 'rtsp://127.0.0.1:1/x'}");
  wait_for (&h, "error");
  g_assert_cmpuint (h.issues, >, 1);
  g_assert_cmpint (g_get_monotonic_time () - t, <, 5 * G_TIME_SPAN_SECOND);
  g_assert_cmpuint (count (&s, ML_PICTURE_PROBE), ==, 1);
  g_assert_cmpint (host_end (&h), ==, 0);
  ml_picture_port_free (port);
}

/* The port alone: thousands of dropped pictures, and a listener that is
 * gone. */
static void
test_port (void)
{
  Seen s;
  MLPicturePort *port = listen_for (&s), *to;
  MLPictureAbout about = { .kind = ML_PICTURE_SHOW, .width = 64 };
  CVPixelBufferRef pb;
  guint sent = 0;
  GError *err = NULL;

  g_assert_null (ml_picture_port_connect ("mlstream.no.such.port", &err));
  g_assert_nonnull (err);
  g_clear_error (&err);
  to = ml_picture_port_connect (ml_picture_port_get_name (port), &err);
  g_assert_no_error (err);
  /* not in an IOSurface: it makes a copy that is */
  g_assert_cmpint (CVPixelBufferCreate (NULL, 64, 64,
          kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, NULL, &pb), ==, 0);
  g_atomic_int_set (&s.delay, 1000);
  for (guint i = 0; i < 5000; i++)
    sent += ml_picture_port_send (to, &about, pb, FALSE);
  g_assert_cmpuint (sent, >, 0);
  g_assert_cmpuint (sent, <, 5000);
  g_atomic_int_set (&s.delay, 0);
  for (guint i = 0; i < 100; i++)
    g_assert_true (ml_picture_port_send (to, &about, pb, TRUE));
  wait_pictures (&s, ML_PICTURE_SHOW, sent + 100);
  ml_picture_port_free (port);
  g_assert_false (ml_picture_port_send (to, &about, pb, TRUE));
  ml_picture_port_free (to);
  CVPixelBufferRelease (pb);
}

/* ---- one of the two dies -------------------------------------------------------- */

/* This program as an application: starts a flow and waits to be killed. */
static int
fake_app (void)
{
  Host h;

  host_start (&h, NULL);
  wait_for (&h, "hello");
  tell (&h, "{'do': 'start', 'n': 1, 'dir': '%s', 'watch': '*', 'flow': "
      FLOW ("loop") "}", tmp);
  wait_for (&h, "started");
  wait_for (&h, "stats");
  printf ("%d\n", h.pid);
  fflush (stdout);
  for (;;)
    pause ();                   /* and reads nothing */
}

static void
test_app_dies (void)
{
  gchar *argv[] = { self, "--fake-app", tmp, NULL };
  gchar *path = g_build_filename (tmp, "out.csv", NULL), *text;
  GPid app;
  int out, host;
  FILE *f;
  gint64 t;
  gsize len;
  GError *err = NULL;

  g_unlink (path);
  g_spawn_async_with_pipes (NULL, argv, NULL, G_SPAWN_DO_NOT_REAP_CHILD,
      NULL, NULL, &app, NULL, &out, NULL, &err);
  g_assert_no_error (err);
  f = fdopen (out, "r");
  g_assert_cmpint (fscanf (f, "%d", &host), ==, 1);
  fclose (f);
  g_usleep (2 * G_USEC_PER_SEC);        /* its answers pile up */
  g_assert_cmpint (kill (host, 0), ==, 0);

  kill (app, SIGKILL);
  waitpid (app, NULL, 0);
  t = g_get_monotonic_time ();
  while (kill (host, 0) == 0 && g_get_monotonic_time () - t <
      20 * G_TIME_SPAN_SECOND)
    g_usleep (10000);
  t = g_get_monotonic_time () - t;
  g_test_message ("the host has stopped after %g s", t / 1e6);
  g_assert_cmpint (t, <, 2 * G_TIME_SPAN_SECOND);

  g_assert_true (g_file_get_contents (path, &text, &len, NULL));
  g_assert_cmpuint (len, >, 100);
  g_assert_cmpint (text[len - 1], ==, '\n');    /* no half line */
  g_free (text);
  g_free (path);
}

static void
test_host_dies (void)
{
  Host h;
  gint status;
  char *line = NULL;
  size_t size = 0;

  host_start (&h, NULL);
  wait_for (&h, "hello");
  tell (&h, "{'do': 'start', 'n': 1, 'dir': '%s', 'flow': " FLOW ("loop")
      "}", tmp);
  wait_for (&h, "started");
  kill (h.pid, SIGKILL);
  while (getline (&line, &size, h.out) > 0);    /* ends */
  free (line);
  status = host_end (&h);
  g_assert_true (WIFSIGNALED (status));
}

/* Ctrl-C and kill: the same as the end of the input. */
static void
test_signal (void)
{
  Host h;
  gint status;

  host_start (&h, NULL);
  wait_for (&h, "hello");
  tell (&h, "{'do': 'start', 'n': 1, 'dir': '%s', 'flow': " FLOW ("loop")
      "}", tmp);
  wait_for (&h, "started");
  kill (h.pid, SIGTERM);
  g_assert_cmpstr (json_object_get_string_member (wait_for (&h, "ended"),
          "why"), ==, "stopped");
  status = host_end (&h);
  g_assert_true (WIFEXITED (status));
  g_assert_cmpint (WEXITSTATUS (status), ==, 0);
}

static gboolean
make_clip (void)
{
  gchar *text = g_strdup_printf ("videotestsrc num-buffers=60 ! "
      "video/x-raw,width=320,height=240,framerate=30/1 ! vtenc_h264 "
      "realtime=false ! h264parse ! mp4mux ! filesink location=\"%s/clip.mp4\"",
      tmp);
  GstElement *p = gst_parse_launch (text, NULL);
  GstBus *bus = gst_element_get_bus (p);
  GstMessage *msg;
  gboolean ok;

  gst_element_set_state (p, GST_STATE_PLAYING);
  msg = gst_bus_timed_pop_filtered (bus, 20 * GST_SECOND, GST_MESSAGE_EOS |
      GST_MESSAGE_ERROR);
  ok = msg && GST_MESSAGE_TYPE (msg) == GST_MESSAGE_EOS;
  gst_clear_message (&msg);
  gst_element_set_state (p, GST_STATE_NULL);
  gst_object_unref (bus);
  gst_object_unref (p);
  g_free (text);
  return ok;
}

int
main (int argc, char **argv)
{
  static const gchar *const files[] = { "clip.mp4", "out.csv" };
  gint ret;

  exe = g_getenv ("MLSTREAM_HOST");
  self = argv[0];
  signal (SIGPIPE, SIG_IGN);
  if (argc == 3 && g_str_equal (argv[1], "--fake-app")) {
    tmp = argv[2];
    return fake_app ();
  }
  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/host/port", test_port);
  tmp = g_dir_make_tmp ("mlhost-XXXXXX", NULL);
  if (exe && make_clip ()) {
    g_test_add_func ("/host/commands", test_commands);
    g_test_add_func ("/host/part", test_part);
    g_test_add_func ("/host/show", test_show);
    g_test_add_func ("/host/probe", test_probe);
    g_test_add_func ("/host/app-dies", test_app_dies);
    g_test_add_func ("/host/host-dies", test_host_dies);
    g_test_add_func ("/host/signal", test_signal);
  }
  ret = g_test_run ();
  for (guint i = 0; i < G_N_ELEMENTS (files); i++) {
    gchar *path = g_build_filename (tmp, files[i], NULL);
    g_unlink (path);
    g_free (path);
  }
  g_rmdir (tmp);
  g_free (tmp);
  return ret;
}
