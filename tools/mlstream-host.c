/*
 * mlstream-host: runs one flow for an application, in a process of its own.
 * When a flow crashes, the application lives on; when the application is
 * gone, the flow stops and closes its files.
 *
 *   mlstream-host [--pictures NAME]
 *
 * NAME is a picture port (mlstream/mlpictureport.h) of the application.
 * Everything else is JSON, one object a line: commands on the standard
 * input, answers on the standard output. Messages for people go to the
 * standard error.
 *
 * Commands. "n" is a number of your own; the answer has it, too:
 *   {"do": "start", "n": 1, "flow": {...}, "dir": "/a/b", "pictures": true,
 *    "watch": "car"}         dir: where the paths in the flow begin
 *   {"do": "test", "n": 2, "flow": {...}, "dir": "/a/b", "source": 0,
 *    "from": 5, "to": 7}     watch: if not given, all nodes
 *   {"do": "set", "n": 3, "node": "car", "set": {"s": 0.6}}
 *   {"do": "watch", "n": 4, "node": "car"}            null: none, "*": all
 *   {"do": "password", "n": 5, "host": "me@10.0.0.5", "password": "..."}
 *                            for every flow from now on; host null: any;
 *                            "10.0.0.5": all names there
 *   {"do": "probe", "n": 6, "file": "/a/b.mp4", "at": 3}
 *   {"do": "probe", "n": 7, "camera": "rtsp://..."}   what is in this video?
 *   {"do": "stop", "n": 8}
 *
 * Answers. First of all comes
 *   {"is": "hello", "version": "0.3.0", "protocol": 1}
 * and then one for each command, in their order:
 *   {"is": "started", "n": 1, "length": 12.5}      start, test; seconds
 *   {"is": "probed", "n": 6, "width": 1920, "height": 1080, "length": 12.5}
 *   {"is": "ok", "n": 3, "restart": false}         all others
 *   {"is": "error", "n": 3, "text": "..."}         it did not work
 * and, of a flow that start, test or probe has begun ("run" is their "n"):
 *   {"is": "rows", "run": 1, "node": "car", "source": 0, ...}
 *   {"is": "stats", "run": 1, "fps": [30], ...}    see mlstream/mlflow.h
 *   {"is": "did", "run": 1, "node": "save", "count": 12, "file": "/a/b.csv",
 *    "rows": [{...}]}                            what Save and Send have done
 *   {"is": "issue", "run": 1, "code": "...", "text": "...", "warning": true,
 *    "node": "car", "setting": "m", "source": 0, "fix": {...}}
 *   {"is": "ended", "run": 1, "why": "done"}       stopped, error
 * Rows and issues can come before "started". After "error" there is no
 * "ended". A new start or test stops what runs, and its "ended" comes first.
 *
 * The rows and the pictures of a test are all sent, however slow the
 * application is. When a flow just runs, it does not wait: pictures and rows
 * are dropped.
 *
 * The end of the standard input is the same as quitting the application.
 */
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>
#include <json-glib/json-glib.h>
#include <mlstream/mlflow.h>
#include <mlstream/mlpictureport.h>
#include <mlstream/mlutil.h>

#include "mlflow-private.h"

#define PROTOCOL 1
#define MAX_LINE (64 * 1024 * 1024)
#define MAX_WAITING (8 * 1024 * 1024)   /* bytes that are not written yet */
#define PROBE_S 15
/* To finish what is on its way after the application is gone. */
#define LAST_S 15

typedef struct {
  MLFlow *flow;
  gint64 n;
  gboolean test;
  gboolean probe;
  /* probe: the first picture */
  GMutex lock;
  GCond cond;
  gboolean seen, over;
  MLFlowPicture first;
} Run;

typedef struct {
  gchar *host, *password;
} Password;

static MLPicturePort *pictures;
static GPtrArray *passwords;
static Run *running;            /* main thread */

/* ---- writing ------------------------------------------------------------- */

/* A thread of its own writes: a slow application must not slow down a flow. */
static struct {
  GMutex lock;
  GCond cond;
  GQueue lines;                 /* gchar * */
  gsize bytes;
  gboolean gone;                /* nobody reads any more */
  gboolean over;
  int fd;
  GThread *thread;
} out;

static gboolean
write_all (const gchar *text, gsize len)
{
  while (len) {
    gssize n = write (out.fd, text, len);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      return FALSE;
    text += n;
    len -= (gsize) n;
  }
  return TRUE;
}

static gpointer
writer (gpointer data)
{
  (void) data;
  g_mutex_lock (&out.lock);
  for (;;) {
    gchar *line;
    gsize len;
    gboolean ok;

    while (!out.lines.length && !out.over)
      g_cond_wait (&out.cond, &out.lock);
    line = g_queue_pop_head (&out.lines);
    if (!line)
      break;
    g_mutex_unlock (&out.lock);
    len = strlen (line);
    ok = write_all (line, len);
    g_free (line);
    g_mutex_lock (&out.lock);
    out.bytes -= len;
    out.gone |= !ok;
    g_cond_broadcast (&out.cond);
  }
  g_mutex_unlock (&out.lock);
  return NULL;
}

typedef enum {
  MUST,                         /* never dropped, never waits */
  WAITS,                        /* until there is room */
  MAY                           /* dropped when there is no room */
} Care;

/* Takes a complete line. */
static void
say_line (gchar *line, Care care)
{
  gsize len = strlen (line);

  g_mutex_lock (&out.lock);
  while (care == WAITS && !out.gone && out.bytes > MAX_WAITING)
    g_cond_wait (&out.cond, &out.lock);
  if (out.gone || (care == MAY && out.bytes > MAX_WAITING)) {
    g_free (line);
  } else {
    g_queue_push_tail (&out.lines, line);
    out.bytes += len;
    g_cond_broadcast (&out.cond);
  }
  g_mutex_unlock (&out.lock);
}

/* Takes o. */
static void
say (JsonObject *o)
{
  gchar *text = ml_flow_json_object_text (o);

  say_line (g_strconcat (text, "\n", NULL), MUST);
  g_free (text);
  json_object_unref (o);
}

static JsonObject *
answer (const gchar *is, const gchar *key, gint64 n)
{
  JsonObject *o = json_object_new ();

  json_object_set_string_member (o, "is", is);
  json_object_set_int_member (o, key, n);
  return o;
}

static void
say_error (gint64 n, const gchar *text)
{
  JsonObject *o = answer ("error", "n", n);
  gchar *safe = ml_hide_passwords (text);

  json_object_set_string_member (o, "text", safe);
  g_free (safe);
  say (o);
}

/* ---- what a flow says ------------------------------------------------------ */

/* json: {...}, as it is */
static void
say_json (const Run *run, const gchar *is, const gchar *json, Care care)
{
  say_line (g_strdup_printf ("{\"is\":\"%s\",\"run\":%" G_GINT64_FORMAT
          "%s%s\n", is, run->n, json[1] == '}' ? "" : ",", json + 1), care);
}

static void
on_rows (const gchar *node, const gchar *json, gpointer data)
{
  const Run *run = data;

  (void) node;
  say_json (run, "rows", json, run->test ? WAITS : MAY);
}

static void
on_stats (const gchar *json, gpointer data)
{
  say_json (data, "stats", json, MAY);
}

static void
on_did (const gchar *node, const gchar *json, gpointer data)
{
  const Run *run = data;
  JsonNode *n = json_node_init_string (json_node_alloc (), node);
  gchar *id = ml_flow_json_text (n);

  say_line (g_strdup_printf ("{\"is\":\"did\",\"run\":%" G_GINT64_FORMAT
          ",\"node\":%s,%s\n", run->n, id, json + 1), MUST);
  g_free (id);
  json_node_unref (n);
}

static void
on_issue (const MLFlowIssue *x, gpointer data)
{
  Run *run = data;
  JsonObject *o = answer ("issue", "run", run->n);

  json_object_set_string_member (o, "code", x->code);
  json_object_set_string_member (o, "text", x->text);
  json_object_set_boolean_member (o, "warning", x->warning);
  if (x->node && !run->probe)
    json_object_set_string_member (o, "node", x->node);
  if (x->setting)
    json_object_set_string_member (o, "setting", x->setting);
  if (x->source >= 0)
    json_object_set_int_member (o, "source", x->source);
  if (x->fix)
    json_object_set_member (o, "fix", json_from_string (x->fix, NULL));
  say (o);
  /* A flow tries again and again; who looks at a camera wants to know now. */
  if (run->probe && g_str_has_prefix (x->code, "camera-")) {
    g_mutex_lock (&run->lock);
    run->over = TRUE;
    g_cond_broadcast (&run->cond);
    g_mutex_unlock (&run->lock);
  }
}

static void
on_ended (MLFlowEnd why, gpointer data)
{
  static const gchar *const names[] = { "done", "stopped", "error" };
  Run *run = data;
  JsonObject *o;

  g_mutex_lock (&run->lock);
  run->over = TRUE;
  g_cond_broadcast (&run->cond);
  g_mutex_unlock (&run->lock);
  if (run->probe)
    return;
  o = answer ("ended", "run", run->n);
  json_object_set_string_member (o, "why", names[why]);
  say (o);
}

static void
send_picture (const Run *run, MLPictureKind kind, const MLFlowPicture *p,
    CVPixelBufferRef picture, gboolean wait)
{
  MLPictureAbout about = { .kind = kind, .run = (guint64) run->n,
    .image = p->image, .video_time = p->video_time, .source = p->source,
    .width = p->width, .height = p->height
  };

  if (pictures)
    ml_picture_port_send (pictures, &about, picture, wait);
}

static void
on_picture (CVPixelBufferRef picture, gpointer data)
{
  MLFlowPicture p = { 0, 0, -1, (guint) CVPixelBufferGetWidth (picture),
    (guint) CVPixelBufferGetHeight (picture)
  };

  send_picture (data, ML_PICTURE_SHOW, &p, picture, FALSE);
}

static void
on_frame (const MLFlowPicture *p, CVPixelBufferRef picture, gpointer data)
{
  Run *run = data;
  gboolean first;

  if (!run->probe) {
    send_picture (run, ML_PICTURE_FRAME, p, picture, TRUE);
    return;
  }
  g_mutex_lock (&run->lock);
  first = !run->seen;
  g_mutex_unlock (&run->lock);
  if (!first)
    return;
  send_picture (run, ML_PICTURE_PROBE, p, picture, TRUE);
  g_mutex_lock (&run->lock);
  run->seen = TRUE;
  run->first = *p;
  g_cond_broadcast (&run->cond);
  g_mutex_unlock (&run->lock);
}

/* ---- commands --------------------------------------------------------------- */

static const gchar *
text_of (JsonObject *o, const gchar *key)
{
  JsonNode *n = json_object_get_member (o, key);

  return n && JSON_NODE_HOLDS_VALUE (n) && json_node_get_value_type (n) ==
      G_TYPE_STRING ? json_node_get_string (n) : NULL;
}

static gdouble
number_of (JsonObject *o, const gchar *key, gdouble other)
{
  JsonNode *n = json_object_get_member (o, key);
  GType t = n && JSON_NODE_HOLDS_VALUE (n) ? json_node_get_value_type (n) :
      G_TYPE_INVALID;

  return t == G_TYPE_INT64 || t == G_TYPE_DOUBLE ? json_node_get_double (n) :
      other;
}

static gboolean
yes (JsonObject *o, const gchar *key)
{
  JsonNode *n = json_object_get_member (o, key);

  return n && JSON_NODE_HOLDS_VALUE (n) && json_node_get_value_type (n) ==
      G_TYPE_BOOLEAN && json_node_get_boolean (n);
}

static JsonObject *
object_of (JsonObject *o, const gchar *key)
{
  JsonNode *n = json_object_get_member (o, key);

  return n && JSON_NODE_HOLDS_OBJECT (n) ? json_node_get_object (n) : NULL;
}

static void
run_free (Run *run)
{
  if (!run)
    return;
  ml_flow_free (run->flow);     /* stops it */
  g_mutex_clear (&run->lock);
  g_cond_clear (&run->cond);
  g_free (run);
}

static void
stop (void)
{
  g_clear_pointer (&running, run_free);
}

static Run *
run_new (JsonObject *flow, const gchar *dir, gint64 n, GError **error)
{
  static const MLFlowCallbacks callbacks = {
    on_rows, on_picture, on_stats, on_issue, on_ended, on_frame, on_did
  };
  gchar *json = ml_flow_json_object_text (flow);
  MLFlow *f = ml_flow_new_from_json (json, dir, error);
  Run *run;

  g_free (json);
  if (!f)
    return NULL;
  for (guint i = 0; i < passwords->len; i++) {
    const Password *p = g_ptr_array_index (passwords, i);
    ml_flow_set_password (f, p->host, p->password);
  }
  run = g_new0 (Run, 1);
  run->flow = f;
  run->n = n;
  g_mutex_init (&run->lock);
  g_cond_init (&run->cond);
  ml_flow_set_callbacks (f, &callbacks, run);
  return run;
}

static void
do_start (JsonObject *cmd, gint64 n, gboolean test)
{
  JsonObject *flow = object_of (cmd, "flow"), *o;
  GError *err = NULL;
  gboolean ok;
  Run *run;

  stop ();
  if (!flow) {
    say_error (n, "flow: expected {...}");
    return;
  }
  run = run_new (flow, text_of (cmd, "dir"), n, &err);
  if (!run) {
    say_error (n, err->message);
    g_error_free (err);
    return;
  }
  run->test = test;
  ml_flow_set_show (run->flow, yes (cmd, "pictures") && !test ?
      ML_FLOW_SHOW_PICTURES : ML_FLOW_SHOW_NOTHING, NULL);
  ml_flow_watch (run->flow, json_object_has_member (cmd, "watch") ?
      text_of (cmd, "watch") : test ? "*" : NULL);
  ok = test ? ml_flow_test (run->flow, (guint) CLAMP (number_of
          (cmd, "source", 0), 0, 1000),
      number_of (cmd, "from", 0), number_of (cmd, "to", 2), &err) :
      ml_flow_start (run->flow, &err);
  if (!ok) {
    say_error (n, err->message);
    g_error_free (err);
    run_free (run);
    return;
  }
  running = run;
  o = answer ("started", "n", n);
  json_object_set_double_member (o, "length",
      ml_flow_get_length (run->flow));
  say (o);
}

/* A flow with only a source, until its first picture. */
static void
do_probe (JsonObject *cmd, gint64 n)
{
  const gchar *file = text_of (cmd, "file"), *camera = text_of (cmd,
      "camera");
  gdouble at = MAX (number_of (cmd, "at", 0), 0);
  JsonNode *flow;
  JsonObject *set;
  JsonArray *list;
  gint64 until;
  GError *err = NULL;
  Run *run;

  if (!file == !camera) {
    say_error (n, "expected a file or a camera");
    return;
  }
  /* file or camera: into the settings of the source */
  flow = json_from_string ("{\"version\": 1, \"nodes\": [{\"id\": \"in\", "
      "\"type\": \"source\", \"set\": {}}, {\"id\": \"out\", \"type\": "
      "\"show\"}], \"wires\": [[\"in\", \"out\"]]}", NULL);
  set = json_object_get_object_member (json_array_get_object_element
      (json_object_get_array_member (json_node_get_object (flow), "nodes"),
          0), "set");
  json_object_set_string_member (set, "from", file ? "file" : "rtsp");
  list = json_array_new ();
  json_array_add_string_element (list, file ? file : camera);
  json_object_set_array_member (set, file ? "v" : "url", list);

  run = run_new (json_node_get_object (flow), text_of (cmd, "dir"), n, &err);
  json_node_unref (flow);
  if (run) {
    run->test = run->probe = TRUE;
    /* of a camera: as long as it takes */
    ml_flow_test (run->flow, 0, file ? at : 0, file ? at + 0.5 : PROBE_S,
        &err);
  }
  if (err) {
    say_error (n, err->message);
    g_error_free (err);
    run_free (run);
    return;
  }
  until = g_get_monotonic_time () + (PROBE_S + 5) * G_TIME_SPAN_SECOND;
  g_mutex_lock (&run->lock);
  while (!run->seen && !run->over)
    if (!g_cond_wait_until (&run->cond, &run->lock, until))
      break;
  g_mutex_unlock (&run->lock);
  ml_flow_stop (run->flow);
  if (run->seen) {
    JsonObject *o = answer ("probed", "n", n);
    json_object_set_int_member (o, "width", run->first.width);
    json_object_set_int_member (o, "height", run->first.height);
    json_object_set_double_member (o, "length",
        ml_flow_get_length (run->flow));
    say (o);
  } else {
    say_error (n, "no picture came");
  }
  run_free (run);
}

static void
password_free (gpointer p)
{
  Password *x = p;

  g_free (x->host);
  g_free (x->password);
  g_free (x);
}

static void
do_password (JsonObject *cmd, gint64 n)
{
  const gchar *password = text_of (cmd, "password");
  Password *p;

  if (!password) {
    say_error (n, "password: expected a text");
    return;
  }
  p = g_new0 (Password, 1);
  p->host = g_strdup (text_of (cmd, "host"));
  p->password = g_strdup (password);
  for (guint i = 0; i < passwords->len; i++)
    if (g_strcmp0 (((Password *) g_ptr_array_index (passwords, i))->host,
            p->host) == 0) {
      g_ptr_array_remove_index (passwords, i);
      break;
    }
  g_ptr_array_add (passwords, p);
  if (running)
    ml_flow_set_password (running->flow, p->host, p->password);
  say (answer ("ok", "n", n));
}

static void
do_set (JsonObject *cmd, gint64 n)
{
  const gchar *node = text_of (cmd, "node");
  JsonObject *set = object_of (cmd, "set"), *o;
  GError *err = NULL;
  gchar *json;

  if (!running || !node || !set) {
    say_error (n, running ? "expected a node and its settings" :
        "no flow is running");
    return;
  }
  json = ml_flow_json_object_text (set);
  ml_flow_set (running->flow, node, json, &err);
  g_free (json);
  if (err) {
    say_error (n, err->message);
    g_error_free (err);
    return;
  }
  o = answer ("ok", "n", n);
  json_object_set_boolean_member (o, "restart",
      ml_flow_needs_restart (running->flow));
  say (o);
}

static void
do_command (const gchar *line)
{
  GError *err = NULL;
  JsonNode *root = json_from_string (line, &err);
  JsonObject *cmd = root && JSON_NODE_HOLDS_OBJECT (root) ?
      json_node_get_object (root) : NULL;
  const gchar *what = cmd ? text_of (cmd, "do") : NULL;
  gint64 n = cmd ? (gint64) number_of (cmd, "n", 0) : 0;

  if (!what) {
    say_error (n, "expected {\"do\": ...}");
  } else if (g_str_equal (what, "start") || g_str_equal (what, "test")) {
    do_start (cmd, n, *what == 't');
  } else if (g_str_equal (what, "probe")) {
    do_probe (cmd, n);
  } else if (g_str_equal (what, "password")) {
    do_password (cmd, n);
  } else if (g_str_equal (what, "set")) {
    do_set (cmd, n);
  } else if (g_str_equal (what, "watch")) {
    if (running)
      ml_flow_watch (running->flow, text_of (cmd, "node"));
    say (answer ("ok", "n", n));
  } else if (g_str_equal (what, "stop")) {
    stop ();
    say (answer ("ok", "n", n));
  } else {
    say_error (n, "unknown command");
  }
  g_clear_error (&err);
  if (root)
    json_node_unref (root);
}

/* ---- reading ------------------------------------------------------------- */

static int wake[2];             /* a signal */
static GAsyncQueue *commands;   /* gchar *; "": the end */

static void
on_signal (int sig)
{
  (void) sig;
  (void) !write (wake[1], "x", 1);
}

/* Whatever hangs then: a model that loads, a program in a node. */
static gpointer
last_seconds (gpointer data)
{
  (void) data;
  g_usleep (LAST_S * G_USEC_PER_SEC);
  _exit (3);
}

static void
take_lines (GString *text)
{
  gchar *end;

  while ((end = memchr (text->str, '\n', text->len))) {
    gsize len = (gsize) (end - text->str);
    if (len)
      g_async_queue_push (commands, g_strndup (text->str, len));
    g_string_erase (text, 0, (gssize) len + 1);
  }
}

/* Until the application is gone: also when somebody else still has the other
 * end of the pipe. */
static gpointer
reader (gpointer data)
{
  pid_t parent = getppid ();
  GString *text = g_string_new (NULL);
  static gchar buf[65536];

  (void) data;
  for (;;) {
    struct pollfd p[] = { {STDIN_FILENO, POLLIN, 0}, {wake[0], POLLIN, 0} };
    gssize n;

    if (poll (p, 2, 500) < 0 && errno != EINTR)
      break;
    if (p[1].revents || getppid () != parent)
      break;
    if (!p[0].revents)
      continue;
    n = read (STDIN_FILENO, buf, sizeof (buf));
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0 || text->len > MAX_LINE)
      break;
    g_string_append_len (text, buf, n);
    take_lines (text);
  }
  g_string_free (text, TRUE);
  g_thread_unref (g_thread_new ("last-seconds", last_seconds, NULL));
  /* Nothing that a flow says can matter now, so it need not wait. */
  g_mutex_lock (&out.lock);
  if (getppid () != parent)
    out.gone = TRUE;
  g_cond_broadcast (&out.cond);
  g_mutex_unlock (&out.lock);
  g_async_queue_push_front (commands, g_strdup (""));
  return NULL;
}

int
main (int argc, char **argv)
{
  gchar *port = NULL, *line;
  GOptionEntry entries[] = {
    {"pictures", 0, 0, G_OPTION_ARG_STRING, &port,
        "Send pictures to this port of the application", "NAME"},
    {NULL}
  };
  GOptionContext *ctx = g_option_context_new (NULL);
  GError *err = NULL;
  JsonObject *hello;

  /* Only answers go to the standard output, whatever a library prints. */
  out.fd = dup (STDOUT_FILENO);
  dup2 (STDERR_FILENO, STDOUT_FILENO);
  signal (SIGPIPE, SIG_IGN);

  g_option_context_add_main_entries (ctx, entries, NULL);
  g_option_context_set_summary (ctx, "Runs a flow for an application: JSON "
      "lines in and out.");
  g_option_context_add_group (ctx, gst_init_get_option_group ());
  if (!g_option_context_parse (ctx, &argc, &argv, &err)) {
    g_printerr ("%s\n", err->message);
    return 2;
  }
  g_option_context_free (ctx);
  if (port && !(pictures = ml_picture_port_connect (port, &err))) {
    g_printerr ("%s\n", err->message);
    return 2;
  }
  if (pipe (wake) != 0)
    return 2;
  signal (SIGINT, on_signal);
  signal (SIGTERM, on_signal);

  passwords = g_ptr_array_new_with_free_func (password_free);
  commands = g_async_queue_new_full (g_free);
  out.thread = g_thread_new ("answers", writer, NULL);
  hello = json_object_new ();
  json_object_set_string_member (hello, "is", "hello");
  json_object_set_string_member (hello, "version", MLSTREAM_VERSION);
  json_object_set_int_member (hello, "protocol", PROTOCOL);
  say (hello);
  g_thread_unref (g_thread_new ("commands", reader, NULL));

  while (*(line = g_async_queue_pop (commands))) {
    do_command (line);
    g_free (line);
  }
  g_free (line);
  stop ();

  g_mutex_lock (&out.lock);
  out.over = TRUE;
  g_cond_broadcast (&out.cond);
  g_mutex_unlock (&out.lock);
  g_thread_join (out.thread);
  ml_picture_port_free (pictures);
  return 0;
}
