/*
 * Send: each result to an address, as an HTTP POST with one JSON object: the
 * line that Save would write.
 *
 *   {"to": "http://localhost:5678/webhook", "when": "change", "tries": 3,
 *    "rest": 1}
 *
 * A thread sends; the pipeline never waits for it. No answer, or another one
 * than 2xx: again after 1, 2, 4 ... seconds, `tries` times. When 1,000 wait,
 * the oldest goes. What is lost is counted and said.
 *
 * At the end of the flow what waits goes without rests, for as long as the
 * other side answers, but not for more than eight seconds.
 */
#include "../mlflow-private.h"

#include <curl/curl.h>
#include <math.h>
#include <string.h>
#include <mlstream/mlutil.h>

#define MAX_WAITING 1000
#define CONNECT_S 5
#define ANSWER_S 10
#define MAX_PAUSE_S 60
#define END_S 8
#define WARN_EVERY_S 10
#define SAY_EVERY_MS 500

typedef struct {
  MLFlowNode parent;
  gboolean change, dry;
  MLFlowNews *news;
  GPtrArray *rows;              /* scratch */

  GThread *thread;
  GMutex lock;
  GCond cond;
  /* lock */
  gchar *to;
  guint tries;
  gdouble rest;
  GQueue texts;
  gboolean busy, answers;       /* one is on its way; the last one arrived */
  gboolean hurry;
  gint closing;                 /* atomic, too: for curl */
  guint lost;                   /* not said yet */
  gchar *why;
  gint64 warned;
  FlowDone done;                /* thread */
} MLFlowSend;

typedef struct {
  MLFlowNodeClass parent_class;
} MLFlowSendClass;

G_DEFINE_TYPE (MLFlowSend, ml_flow_send, ML_TYPE_FLOW_NODE);

static const MLFlowOption whens[] = {
  {"change", "result changes"}, {"all", "every image"}, {NULL}
};
static const MLFlowSetting settings[] = {
  {"to", "Address", ML_FLOW_SETTING_TEXT,
      "\"http://localhost:5678/webhook\""},
  {"when", "When", ML_FLOW_SETTING_PICK, "\"change\"", .options = whens},
  {"tries", "If no answer, try again", ML_FLOW_SETTING_NUMBER, "3", 0, 10, 1,
      "times"},
  {"rest", "Wait between two messages", ML_FLOW_SETTING_NUMBER, "1", 0, 60,
      0.1, "s", .more = TRUE},
  /* a test of the flow: send nothing */
  {"dry", "Send nothing", ML_FLOW_SETTING_ON, "false", .hidden = TRUE},
  {NULL}
};
static const MLFlowNodeInfo info = {
  "send", "Send", "Send results to an address", NULL, settings,
  .group = "Output", .flags = ML_FLOW_NODE_IS_OUTPUT
};

static gboolean
is_address (const gchar *to)
{
  GUri *uri = g_uri_parse (to, G_URI_FLAGS_NONE, NULL);
  const gchar *host = uri ? g_uri_get_host (uri) : NULL;
  gboolean ok = host && *host && (g_str_equal (g_uri_get_scheme (uri),
          "http") || g_str_equal (g_uri_get_scheme (uri), "https"));

  if (uri)
    g_uri_unref (uri);
  return ok;
}

static gboolean
send_configure (MLFlowNode *node, JsonObject *set, GError **error)
{
  MLFlowSend *self = (MLFlowSend *) node;
  const gchar *to = json_object_get_string_member (set, "to");

  if (!is_address (to)) {
    gchar *shown = ml_hide_passwords (to);
    g_set_error (error, ML_FLOW_ERROR, ML_FLOW_ERROR_BAD_SETTING,
        "to: '%s': expected an address like http://localhost:5678/webhook",
        shown);
    g_free (shown);
    return FALSE;
  }
  self->change = g_str_equal (json_object_get_string_member (set, "when"),
      "change");
  self->dry = json_object_get_boolean_member (set, "dry");
  g_mutex_lock (&self->lock);
  if (g_strcmp0 (self->to, to) != 0) {
    g_free (self->to);
    self->to = g_strdup (to);
  }
  self->tries = (guint) json_object_get_int_member (set, "tries");
  self->rest = json_object_get_double_member (set, "rest");
  g_cond_broadcast (&self->cond);
  g_mutex_unlock (&self->lock);
  return TRUE;
}

/* ---- the thread that sends -------------------------------------------------------- */

static size_t
ignore_answer (char *data, size_t size, size_t n, void *user)
{
  (void) data;
  (void) user;
  return size * n;
}

static int
on_progress (void *data, curl_off_t a, curl_off_t b, curl_off_t c,
    curl_off_t d)
{
  (void) a;
  (void) b;
  (void) c;
  (void) d;
  return g_atomic_int_get (&((MLFlowSend *) data)->closing);
}

static CURL *
new_curl (MLFlowSend *self, struct curl_slist *headers)
{
  CURL *c = curl_easy_init ();

  curl_easy_setopt (c, CURLOPT_HTTPHEADER, headers);
  curl_easy_setopt (c, CURLOPT_WRITEFUNCTION, ignore_answer);
  curl_easy_setopt (c, CURLOPT_CONNECTTIMEOUT, (long) CONNECT_S);
  curl_easy_setopt (c, CURLOPT_TIMEOUT, (long) ANSWER_S);
  curl_easy_setopt (c, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt (c, CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt (c, CURLOPT_XFERINFOFUNCTION, on_progress);
  curl_easy_setopt (c, CURLOPT_XFERINFODATA, self);
  return c;
}

/* NULL: it has arrived. */
static gchar *
post (CURL *c, const gchar *to, const gchar *text)
{
  long status = 0;
  CURLcode r;

  curl_easy_setopt (c, CURLOPT_URL, to);
  curl_easy_setopt (c, CURLOPT_POSTFIELDS, text);
  curl_easy_setopt (c, CURLOPT_POSTFIELDSIZE, (long) strlen (text));
  r = curl_easy_perform (c);
  if (r != CURLE_OK)
    return g_strdup (curl_easy_strerror (r));
  curl_easy_getinfo (c, CURLINFO_RESPONSE_CODE, &status);
  return status >= 200 && status < 300 ? NULL :
      g_strdup_printf ("it answered with status %ld", status);
}

/* With the lock. Takes `why`. */
static void
lose (MLFlowSend *self, guint n, gchar *why)
{
  self->lost += n;
  if (why) {
    g_free (self->why);
    self->why = why;
  }
}

/* With the lock: how many are lost, now and then. */
static void
say_lost (MLFlowSend *self, gboolean now)
{
  gint64 t = g_get_monotonic_time ();
  gchar *to, *why;
  guint n = self->lost;
  GError *err;

  if (!n || (!now && self->warned && t - self->warned < WARN_EVERY_S *
          G_TIME_SPAN_SECOND))
    return;
  self->warned = t;
  self->lost = 0;
  to = ml_hide_passwords (self->to);
  why = g_strdup (self->why);
  g_mutex_unlock (&self->lock);
  err = g_error_new (ML_FLOW_ERROR, ML_FLOW_ERROR_SEND, "%u message%s to %s "
      "lost: %s", n, n == 1 ? "" : "s", to, why ? why :
      "there were too many");
  ml_flow_node_warn_error (ML_FLOW_NODE (self), err);
  g_error_free (err);
  g_free (to);
  g_free (why);
  g_mutex_lock (&self->lock);
}

/* With the lock: what has arrived. */
static void
say_done (MLFlowSend *self)
{
  gchar *to, *text;

  if (!self->hurry && !self->closing && g_get_monotonic_time () <
      self->done.t_said + SAY_EVERY_MS * G_TIME_SPAN_MILLISECOND)
    return;
  to = ml_hide_passwords (self->to);
  text = ml_flow_done_say (&self->done, "to", to);
  g_free (to);
  if (!text)
    return;
  g_mutex_unlock (&self->lock);
  ml_flow_node_did (ML_FLOW_NODE (self), text);
  g_free (text);
  g_mutex_lock (&self->lock);
}

/* Takes text. */
static void
add_done (MLFlowSend *self, gchar *text)
{
  JsonNode *n = json_from_string (text, NULL);

  ml_flow_done_add (&self->done, json_node_get_object (n));
  json_node_unref (n);
  g_free (text);
}

/* With the lock. Not in a hurry: so long, or until something changes. */
static void
pause_for (MLFlowSend *self, gdouble seconds)
{
  gint64 until = g_get_monotonic_time () + (gint64) (seconds * 1e6);

  while (!self->closing && !self->hurry && g_cond_wait_until (&self->cond,
          &self->lock, until));
}

static gpointer
send_thread (gpointer data)
{
  MLFlowSend *self = data;
  struct curl_slist *headers = curl_slist_append (NULL,
      "Content-Type: application/json");
  CURL *c = new_curl (self, headers);

  g_mutex_lock (&self->lock);
  while (!self->closing) {
    gchar *text = g_queue_pop_head (&self->texts), *why = NULL;

    if (!text) {
      if (self->lost || self->done.count != self->done.said)
        g_cond_wait_until (&self->cond, &self->lock, g_get_monotonic_time () +
            G_TIME_SPAN_SECOND);
      else
        g_cond_wait (&self->cond, &self->lock);
      say_lost (self, FALSE);
      say_done (self);
      continue;
    }
    self->busy = TRUE;
    for (guint i = 0; !self->closing; i++) {
      gchar *to = g_strdup (self->to), *bad;

      g_mutex_unlock (&self->lock);
      bad = post (c, to, text);
      g_free (to);
      g_mutex_lock (&self->lock);
      self->answers = !bad;
      if (!bad && !self->lost)
        g_clear_pointer (&self->why, g_free);
      if (bad && self->closing) {       /* cut off by us */
        g_free (bad);
        bad = g_strdup (why ? why : self->why ? self->why :
            "the flow has stopped");
      }
      g_free (why);
      why = bad;
      if (!why || i >= self->tries)
        break;
      if (!self->hurry)
        pause_for (self, MIN (ldexp (1, (int) i), MAX_PAUSE_S));
      if (self->hurry) {        /* no more waiting now; later, maybe */
        g_queue_push_head (&self->texts, g_steal_pointer (&text));
        g_free (self->why);
        self->why = g_steal_pointer (&why);
        break;
      }
    }
    if (text && (why || !self->answers))
      lose (self, 1, why);
    else if (text)
      add_done (self, g_steal_pointer (&text));
    g_free (text);
    say_done (self);            /* before finish () goes on */
    self->busy = FALSE;
    g_cond_broadcast (&self->cond);
    if (!self->closing)         /* then stop() says it, with the others */
      say_lost (self, FALSE);
    if (self->answers && self->rest > 0)
      pause_for (self, self->rest);
    while (self->hurry && !self->answers && !self->closing)
      g_cond_wait (&self->cond, &self->lock);
  }
  say_done (self);
  g_mutex_unlock (&self->lock);
  ml_flow_done_clear (&self->done);
  curl_easy_cleanup (c);
  curl_slist_free_all (headers);
  return NULL;
}

/* ---- the node ---------------------------------------------------------------------- */

static void
send_stop (MLFlowNode *node)
{
  MLFlowSend *self = (MLFlowSend *) node;
  gchar *text;
  guint n = 0;

  if (!self->thread)
    return;
  g_mutex_lock (&self->lock);
  g_atomic_int_set (&self->closing, TRUE);
  g_cond_broadcast (&self->cond);
  g_mutex_unlock (&self->lock);
  g_thread_join (g_steal_pointer (&self->thread));
  g_mutex_lock (&self->lock);
  while ((text = g_queue_pop_head (&self->texts))) {
    g_free (text);
    n++;
  }
  if (n)
    lose (self, n, self->why ? NULL : g_strdup ("the flow has stopped"));
  say_lost (self, TRUE);
  g_mutex_unlock (&self->lock);
}

static gboolean
send_start (MLFlowNode *node, GError **error)
{
  static gsize once = 0;
  MLFlowSend *self = (MLFlowSend *) node;

  (void) error;
  if (self->dry)
    return TRUE;
  if (g_once_init_enter (&once)) {
    curl_global_init (CURL_GLOBAL_DEFAULT);
    g_once_init_leave (&once, 1);
  }
  send_stop (node);
  self->closing = self->hurry = self->busy = FALSE;
  self->answers = TRUE;
  self->warned = 0;
  g_clear_pointer (&self->why, g_free);
  self->thread = g_thread_new ("mlsend", send_thread, self);
  return TRUE;
}

static void
send_process (MLFlowNode *node, MLFlowFrame *frame)
{
  MLFlowSend *self = (MLFlowSend *) node;

  ml_flow_frame_pass_rows (frame, 0);
  if (!self->thread)
    return;
  ml_flow_news_pick (self->news, frame, self->change, self->rows);
  for (guint i = 0; i < self->rows->len; i++) {
    JsonObject *o = ml_flow_row_json (frame, g_ptr_array_index (self->rows,
            i));
    gchar *text = ml_flow_json_object_text (o);

    json_object_unref (o);
    g_mutex_lock (&self->lock);
    if (self->texts.length >= MAX_WAITING) {
      g_free (g_queue_pop_head (&self->texts));
      lose (self, 1, NULL);
    }
    g_queue_push_tail (&self->texts, text);
    g_cond_broadcast (&self->cond);
    g_mutex_unlock (&self->lock);
  }
}

static void
send_finish (MLFlowNode *node, MLBatchMeta *late, guint port)
{
  MLFlowSend *self = (MLFlowSend *) node;
  gint64 until = g_get_monotonic_time () + END_S * G_TIME_SPAN_SECOND;

  (void) late;
  (void) port;
  if (!self->thread)
    return;
  g_mutex_lock (&self->lock);
  self->hurry = TRUE;
  g_cond_broadcast (&self->cond);
  while ((self->texts.length || self->busy) && (self->answers ||
          self->busy))
    if (!g_cond_wait_until (&self->cond, &self->lock, until))
      break;
  self->hurry = FALSE;
  g_cond_broadcast (&self->cond);
  g_mutex_unlock (&self->lock);
}

static void
send_reset (MLFlowNode *node, guint source)
{
  ml_flow_news_forget (((MLFlowSend *) node)->news, source);
}

static void
send_finalize (GObject *object)
{
  MLFlowSend *self = (MLFlowSend *) object;

  send_stop ((MLFlowNode *) self);
  ml_flow_news_free (self->news);
  g_ptr_array_unref (self->rows);
  g_mutex_clear (&self->lock);
  g_cond_clear (&self->cond);
  g_free (self->to);
  g_free (self->why);
  G_OBJECT_CLASS (ml_flow_send_parent_class)->finalize (object);
}

static void
ml_flow_send_class_init (MLFlowSendClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = send_finalize;
  klass->parent_class.info = &info;
  klass->parent_class.configure = send_configure;
  klass->parent_class.process = send_process;
  klass->parent_class.reset = send_reset;
  klass->parent_class.start = send_start;
  klass->parent_class.stop = send_stop;
  klass->parent_class.finish = send_finish;
}

static void
ml_flow_send_init (MLFlowSend *self)
{
  self->news = ml_flow_news_new ();
  self->rows = g_ptr_array_new ();
  g_queue_init (&self->texts);
  g_mutex_init (&self->lock);
  g_cond_init (&self->cond);
}
