/*
 * mlstream-flow: check and run a flow, the JSON file that MLStream Studio
 * makes (docs/FLOW_CONTRACT.md).
 *
 *   mlstream-flow cars.json                    run it, Show in a window
 *   mlstream-flow cars.json --check            what is wrong with it
 *   mlstream-flow cars.json --describe         the same as gst-launch-1.0
 *   mlstream-flow cars.json --rows             what every node puts out
 *   mlstream-flow cars.json --rows=track       only this one
 *   mlstream-flow cars.json --test 5-7 --source 1 --rows
 *                                              two seconds of one video
 *   mlstream-flow --catalog                    all nodes and settings, JSON
 *
 * Rows are JSON lines on the standard output; everything else goes to the
 * standard error then. Exit code 1: the flow has errors, or it failed.
 *
 * Cameras with a name but no password in their address (rtsp://me@host/...)
 * get it from MLSTREAM_PASSWORD_<HOST> (192_168_1_20) or MLSTREAM_PASSWORD.
 */
#include <signal.h>
#include <stdlib.h>
#include <unistd.h>

#include <gst/gst.h>
#include <gst/gstmacos.h>

#include "mlflow-private.h"

typedef struct {
  GMutex lock;
  GCond cond;
  gboolean over;
  MLFlowEnd why;
  gint ticks;
  gboolean said;                /* why it failed */
} App;

/* The signal handler only writes here. */
static int wake[2];

static void
on_signal (int sig)
{
  static volatile sig_atomic_t again;

  (void) sig;
  if (again)
    _exit (130);
  again = 1;
  (void) !write (wake[1], "x", 1);
}

static void
print_issue (const MLFlowIssue *s)
{
  g_printerr ("%s: %s%s%s%s%s [%s]\n", s->warning ? "warning" : "error",
      s->node ? s->node : "", s->node ? ": " : "",
      s->setting ? s->setting : "", s->setting ? ": " : "", s->text, s->code);
}

static void
on_issue (const MLFlowIssue *issue, gpointer data)
{
  ((App *) data)->said |= !issue->warning;
  print_issue (issue);
}

static void
on_rows (const gchar *node, const gchar *json, gpointer data)
{
  (void) node;
  (void) data;
  g_print ("%s\n", json);
}

static void
on_stats (const gchar *json, gpointer data)
{
  App *app = data;

  if (++app->ticks % 5 == 0)
    g_printerr ("%s\n", json);
}

static void
on_ended (MLFlowEnd why, gpointer data)
{
  App *app = data;

  g_mutex_lock (&app->lock);
  app->over = TRUE;
  app->why = why;
  g_mutex_unlock (&app->lock);
  (void) !write (wake[1], "e", 1);
}

static gboolean
parse_range (const gchar *s, gdouble *from, gdouble *to)
{
  gchar *end;

  *from = g_ascii_strtod (s, &end);
  if (end == s || *end != '-')
    return FALSE;
  s = end + 1;
  *to = g_ascii_strtod (s, &end);
  return end != s && !*end && *from >= 0 && *to > *from;
}

static gint
run (MLFlow *flow, const gchar *test, gint source)
{
  static const MLFlowCallbacks callbacks = {
    .rows = on_rows, .stats = on_stats, .issue = on_issue, .ended = on_ended
  };
  App app = { 0 };
  gdouble from = 0, to = 0;
  GError *err = NULL;
  gboolean ok;
  gchar c = 0;

  if (test && !parse_range (test, &from, &to)) {
    g_printerr ("--test: expected FROM-TO in seconds, like 5-7.5\n");
    return 2;
  }
  g_mutex_init (&app.lock);
  if (pipe (wake) != 0)
    return 1;
  signal (SIGINT, on_signal);
  signal (SIGTERM, on_signal);
  ml_flow_set_callbacks (flow, &callbacks, &app);
  ok = test ? ml_flow_test (flow, (guint) source, from, to, &err) :
      ml_flow_start (flow, &err);
  if (!ok) {
    if (!app.said)
      g_printerr ("error: %s\n", err->message);
    g_error_free (err);
    return 1;
  }
  while (read (wake[0], &c, 1) < 0);
  if (c == 'x') {
    g_printerr ("\nstopping (Ctrl+C again to quit now)...\n");
    ml_flow_stop (flow);
  }
  ml_flow_stop (flow);          /* waits for its thread */
  g_printerr (app.why == ML_FLOW_END_DONE ? "done\n" :
      app.why == ML_FLOW_END_STOPPED ? "stopped\n" : "failed\n");
  return app.why == ML_FLOW_END_ERROR ? 1 : 0;
}

static gboolean
on_rows_option (const gchar *name, const gchar *value, gpointer data,
    GError **error)
{
  (void) name;
  (void) error;
  g_free (*(gchar **) data);
  *(gchar **) data = g_strdup (value ? value : "*");
  return TRUE;
}

static int
real_main (int argc, char **argv, gpointer data)
{
  gboolean check = FALSE, describe = FALSE, catalog = FALSE;
  gboolean no_window = FALSE, errors = FALSE;
  gchar *rows = NULL, *record = NULL, *test = NULL;
  gint source = 0, ret = 1;
  MLFlow *flow = NULL;
  GPtrArray *issues = NULL;
  GError *err = NULL;
  GOptionEntry entries[] = {
    {"check", 0, 0, G_OPTION_ARG_NONE, &check,
        "Say what is wrong with the flow, and exit", NULL},
    {"describe", 0, 0, G_OPTION_ARG_NONE, &describe,
        "Print the pipeline (gst-launch-1.0 syntax) and exit", NULL},
    {"catalog", 0, 0, G_OPTION_ARG_NONE, &catalog,
        "Print all nodes and settings as JSON and exit", NULL},
    {"rows", 0, G_OPTION_FLAG_OPTIONAL_ARG, G_OPTION_ARG_CALLBACK,
        (gpointer) on_rows_option,
        "Print what goes into and comes out of a node (without =NODE: all)",
        "NODE"},
    {"record", 0, 0, G_OPTION_ARG_FILENAME, &record,
        "Write what Show shows to a video instead of a window", "FILE.mp4"},
    {"no-window", 0, 0, G_OPTION_ARG_NONE, &no_window,
        "Run as fast as possible, without Show", NULL},
    {"test", 0, 0, G_OPTION_ARG_STRING, &test,
        "Run a part of one source, in seconds", "FROM-TO"},
    {"source", 0, 0, G_OPTION_ARG_INT, &source,
        "The source for --test, from 0", "N"},
    {NULL}
  };
  GOptionContext *ctx = g_option_context_new ("FLOW.json");
  GOptionGroup *group = g_option_group_new ("flow", "", "", &rows, NULL);

  (void) data;
  g_option_group_add_entries (group, entries);
  g_option_context_set_main_group (ctx, group);
  g_option_context_add_group (ctx, gst_init_get_option_group ());
  if (!g_option_context_parse (ctx, &argc, &argv, &err)) {
    g_printerr ("%s\n", err->message);
    ret = 2;
    goto done;
  }
  if (catalog) {
    gchar *text = ml_flow_catalog ();
    g_print ("%s\n", text);
    g_free (text);
    ret = 0;
    goto done;
  }
  if (argc != 2) {
    gchar *help = g_option_context_get_help (ctx, TRUE, NULL);
    g_printerr ("%s", help);
    g_free (help);
    ret = 2;
    goto done;
  }

  flow = ml_flow_new_from_file (argv[1], &err);
  if (!flow) {
    g_printerr ("%s\n", err->message);
    goto done;
  }
  issues = ml_flow_check (flow);
  for (guint i = 0; i < issues->len; i++) {
    MLFlowIssue *s = g_ptr_array_index (issues, i);
    print_issue (s);
    errors |= !s->warning;
  }
  if (errors)
    goto done;
  if (check) {
    g_printerr ("ok\n");
    ret = 0;
    goto done;
  }

  ml_flow_set_show (flow, record ? ML_FLOW_SHOW_FILE : no_window || test ?
      ML_FLOW_SHOW_NOTHING : ML_FLOW_SHOW_WINDOW, record);
  if (describe) {
    gchar *text = ml_flow_describe (flow, &err);
    g_print ("gst-launch-1.0 -e %s\n", text);
    g_free (text);
    ret = 0;
    goto done;
  }
  ml_flow_watch (flow, rows);
  ret = run (flow, test, source);

done:
  g_clear_error (&err);
  g_option_context_free (ctx);
  if (issues)
    g_ptr_array_unref (issues);
  ml_flow_free (flow);
  g_free (rows);
  g_free (record);
  g_free (test);
  return ret;
}

int
main (int argc, char **argv)
{
  ml_runner_find_plugin ();
  /* The window needs the Cocoa main loop on the main thread. */
  return gst_macos_main ((GstMainFunc) real_main, argc, argv, NULL);
}
