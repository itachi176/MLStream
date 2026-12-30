/*
 * mlstream-app: run a complete multi-stream pipeline from an INI config
 * (MLStream's deepstream-app).
 *
 *   mlstream-app -c configs/app_samples.ini
 *   mlstream-app -c app.ini --dry-run      print the pipeline, don't run
 *
 * The config describes the sources and the stages; the app builds
 *
 *   [sourceN] mlurisrcbin ! queue -> mlstreammux -> [primary-gie] mlinfer
 *     -> [tracker] mltracker -> [secondary-gieN] mlinfer -> [tiled-display] mltiler
 *     -> [osd] mlosd -> [sinkN] (tee if several)
 *
 * Groups and keys (names follow deepstream-app where they exist):
 *
 *   [application]   enable-perf-measurement=1  perf-measurement-interval-sec=5
 *   [sourceN]       enable  uri  num-sources  reconnect-interval
 *                   reconnect-attempts  data-timeout  latency  rtsp-protocols
 *   [streammux]     width  height  batched-push-timeout  enable-padding
 *                   sync-inputs
 *   [primary-gie]   enable  config-file  interval
 *   [tracker]       enable  algorithm (bytetrack|sort|iou)
 *                   track-high-thresh  track-low-thresh  new-track-thresh
 *                   match-iou  max-age  min-hits  class-agnostic
 *   [secondary-gieN] enable  config-file  interval   (after the tracker;
 *                   operate-on-gie-id etc. are in the model config file)
 *   [tiled-display] enable  rows  columns  width  height
 *   [osd]           enable  display-fps  display-bbox  display-text
 *                   border-width  text-size
 *   [sinkN]         enable  type=fakesink|display|file|rtsp (or 1|2|3|4)
 *                   sync  output-file  bitrate (bit/s)  codec=h264|h265
 *                   rtsp-port  rtsp-path  udp-port
 *
 * Input paths (uri without scheme, config-file) are relative to the config
 * file; output-file is relative to the current directory. Unknown keys are
 * reported and ignored, so deepstream-app configs need little editing. A
 * value that cannot be read is an error.
 *
 * Passwords in the URIs are not printed, except by --dry-run: its output is
 * a command to run.
 *
 * type=rtsp serves the result (grid with boxes) at
 * rtsp://<this Mac>:<rtsp-port>/<rtsp-path> (default 8554, /mlstream), as
 * deepstream-app does: encoder -> RTP -> local UDP (udp-port) -> RTSP server.
 *
 * Ctrl+C sends EOS (recordings are finalised), a second Ctrl+C quits.
 */
#include <glib-unix.h>
#include <gst/gst.h>
#include <gst/gstmacos.h>
#include <gst/rtsp-server/rtsp-server.h>
#include <ifaddrs.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <mach-o/dyld.h>
#include <mlstream/mlbatchmeta.h>
#include <mlstream/mlutil.h>

#include "mlconfig-private.h"

#define MAX_SOURCES 16          /* frames per batch, see mlstreammux */

typedef struct {
  gint rtsp_port;
  gint udp_port;                /* local RTP hop: udpsink -> server udpsrc */
  gchar *path;
  const gchar *codec;           /* "h264" / "h265" */
} RtspOut;

static void
rtsp_out_free (gpointer p)
{
  RtspOut *o = p;
  g_free (o->path);
  g_free (o);
}

typedef struct {
  GKeyFile *kf;
  gchar *config_path;
  gchar *config_dir;
  gboolean dry_run;
  GError *bad_value;            /* first one that could not be read */

  /* built */
  GString *desc;
  guint num_sources;
  gchar **uris;                 /* per source id, for messages */
  gboolean has_display;
  GPtrArray *rtsp_outs;         /* RtspOut, [sinkN] type=rtsp */
  gchar *perf_element;          /* element whose pad carries the batches */
  const gchar *perf_pad;

  /* running */
  GstElement *pipeline;
  GMainLoop *loop;
  gint exit_code;
  gboolean interrupted;
  guint perf_interval;
  guint64 frames[MAX_SOURCES];  /* atomically updated by the probe */
  guint64 last_frames[MAX_SOURCES];
  gint64 t_start, t_last;
} App;

/* ---- config helpers ----------------------------------------------------- */

typedef struct {
  const gchar *key;
  const gchar *prop;            /* element property, NULL = handled by app */
} Key;

static const Key source_keys[] = {
  {"enable", NULL}, {"uri", NULL}, {"num-sources", NULL}, {"type", NULL},
  {"reconnect-interval", "reconnect-interval"},
  {"rtsp-reconnect-interval-sec", "reconnect-interval"},
  {"reconnect-attempts", "reconnect-attempts"},
  {"rtsp-reconnect-attempts", "reconnect-attempts"},
  {"data-timeout", "data-timeout"},
  {"latency", "latency"},
  {"rtsp-protocols", "rtsp-protocols"},
  {NULL, NULL}
};
static const Key mux_keys[] = {
  {"width", "width"}, {"height", "height"}, {"batch-size", NULL},
  {"batched-push-timeout", "batched-push-timeout"},
  {"enable-padding", "enable-padding"}, {"sync-inputs", "sync-inputs"},
  {NULL, NULL}
};
static const Key gie_keys[] = {
  {"enable", NULL}, {"config-file", NULL}, {"interval", "interval"},
  {NULL, NULL}
};
static const Key tracker_keys[] = {
  {"enable", NULL},
  {"algorithm", "algorithm"},
  {"track-high-thresh", "track-high-thresh"},
  {"track-low-thresh", "track-low-thresh"},
  {"new-track-thresh", "new-track-thresh"},
  {"match-iou", "match-iou"},
  {"max-age", "max-age"},
  {"min-hits", "min-hits"},
  {"class-agnostic", "class-agnostic"},
  {NULL, NULL}
};
static const Key tiler_keys[] = {
  {"enable", NULL}, {"rows", "rows"}, {"columns", "columns"},
  {"width", "width"}, {"height", "height"}, {NULL, NULL}
};
static const Key osd_keys[] = {
  {"enable", NULL}, {"display-fps", "display-fps"},
  {"display-bbox", "display-bbox"}, {"display-text", "display-text"},
  {"border-width", "border-width"}, {"text-size", "text-size"},
  {NULL, NULL}
};
static const Key sink_keys[] = {
  {"enable", NULL}, {"type", NULL}, {"sync", NULL}, {"output-file", NULL},
  {"bitrate", NULL}, {"codec", NULL}, {"rtsp-port", NULL},
  {"udp-port", NULL}, {"rtsp-path", NULL}, {NULL, NULL}
};
static const Key app_keys[] = {
  {"enable-perf-measurement", NULL}, {"perf-measurement-interval-sec", NULL},
  {NULL, NULL}
};

static const Key *
find_key (const Key *keys, const gchar *k)
{
  for (; keys->key; keys++)
    if (g_str_equal (keys->key, k))
      return keys;
  return NULL;
}

/* Warn about keys this group doesn't know (typos, deepstream-only keys). */
static void
check_keys (App *app, const gchar *group, const Key *keys)
{
  gchar **ks = g_key_file_get_keys (app->kf, group, NULL, NULL);
  for (gchar **k = ks; k && *k; k++)
    if (!find_key (keys, *k))
      g_printerr ("warning: [%s] %s: unknown key, ignored\n", group, *k);
  g_strfreev (ks);
}

static gchar *
get_str (App *app, const gchar *group, const gchar *key)
{
  gchar *v = g_key_file_get_string (app->kf, group, key, NULL);
  if (v)
    g_strstrip (v);
  return v;
}

static gint
get_int (App *app, const gchar *group, const gchar *key, gint def)
{
  return cfg_int (app->kf, group, key, def, &app->bad_value);
}

/* 0, 1 (deepstream-app has a 2 as well), true, false, yes, no. */
static gboolean
get_flag (App *app, const gchar *group, const gchar *key, gboolean def)
{
  gchar *v = cfg_string (app->kf, group, key, NULL);
  gboolean on = def;
  gint64 n;

  if (!v)
    return def;
  if (g_ascii_string_to_signed (v, 10, G_MININT, G_MAXINT, &n, NULL))
    on = n != 0;
  else if (!g_ascii_strcasecmp (v, "true") || !g_ascii_strcasecmp (v, "yes"))
    on = TRUE;
  else if (!g_ascii_strcasecmp (v, "false") || !g_ascii_strcasecmp (v, "no"))
    on = FALSE;
  else
    cfg_bad_value (group, key, v, "0 or 1", &app->bad_value);
  g_free (v);
  return on;
}

/* Group enabled: present and enable != 0 (enable defaults to 1). */
static gboolean
group_enabled (App *app, const gchar *group)
{
  return g_key_file_has_group (app->kf, group) &&
      get_flag (app, group, "enable", TRUE);
}

/* Quote a value for gst_parse_launch (and the shell, for --dry-run). */
static void
append_quoted (GString *s, const gchar *v)
{
  g_string_append_c (s, '"');
  for (; *v; v++) {
    if (*v == '"' || *v == '\\')
      g_string_append_c (s, '\\');
    g_string_append_c (s, *v);
  }
  g_string_append_c (s, '"');
}

/* Append " prop=value" for every key of the group that maps to a property. */
static void
append_props (App *app, const gchar *group, const Key *keys)
{
  gchar **ks = g_key_file_get_keys (app->kf, group, NULL, NULL);
  for (gchar **k = ks; k && *k; k++) {
    const Key *key = find_key (keys, *k);
    if (!key || !key->prop)
      continue;
    gchar *v = get_str (app, group, *k);
    g_string_append_printf (app->desc, " %s=", key->prop);
    append_quoted (app->desc, v);
    g_free (v);
  }
  g_strfreev (ks);
}

static gboolean
has_prop_key (App *app, const gchar *group, const Key *keys,
    const gchar *prop)
{
  for (; keys->key; keys++)
    if (keys->prop && g_str_equal (keys->prop, prop) &&
        g_key_file_has_key (app->kf, group, keys->key, NULL))
      return TRUE;
  return FALSE;
}

/* Relative input paths are relative to the config file. */
static gchar *
resolve_path (App *app, const gchar *p)
{
  gchar *expanded = g_str_has_prefix (p, "~/") ?
      g_build_filename (g_get_home_dir (), p + 2, NULL) : g_strdup (p);
  gchar *abs = g_path_is_absolute (expanded) ? g_strdup (expanded) :
      g_build_filename (app->config_dir, expanded, NULL);
  gchar *canon = g_canonicalize_filename (abs, NULL);
  g_free (expanded);
  g_free (abs);
  return canon;
}

static gchar *
resolve_uri (App *app, const gchar *u)
{
  if (gst_uri_is_valid (u))
    return g_strdup (u);
  gchar *path = resolve_path (app, u);
  gchar *uri = gst_filename_to_uri (path, NULL);
  g_free (path);
  return uri;
}

/* Groups named <prefix><N>, sorted by N. */
static gint
cmp_group_index (gconstpointer a, gconstpointer b, gpointer prefix_len)
{
  gsize n = GPOINTER_TO_SIZE (prefix_len);
  return (gint) (g_ascii_strtoull (*(gchar **) a + n, NULL, 10) -
      g_ascii_strtoull (*(gchar **) b + n, NULL, 10));
}

static GPtrArray *
numbered_groups (App *app, const gchar *prefix)
{
  GPtrArray *out = g_ptr_array_new ();
  gchar **groups = g_key_file_get_groups (app->kf, NULL);
  gsize n = strlen (prefix);

  for (gchar **g = groups; *g; g++) {
    const gchar *rest = *g + n;
    if (g_str_has_prefix (*g, prefix) && *rest &&
        strspn (rest, "0123456789") == strlen (rest))
      g_ptr_array_add (out, g_strdup (*g));
  }
  g_strfreev (groups);
  g_ptr_array_sort_with_data (out, cmp_group_index, GSIZE_TO_POINTER (n));
  g_ptr_array_set_free_func (out, g_free);
  return out;
}

/* ---- pipeline description ----------------------------------------------- */

/* [primary-gie] / [secondary-gieN] -> mlinfer name=<name>. The primary
 * runs in its own thread (queue before), the secondaries share the
 * tracker's. */
static gboolean
append_gie (App *app, const gchar *group, const gchar *name, gboolean queue,
    GError **err)
{
  gchar *cfg = get_str (app, group, "config-file");
  gchar *path;

  if (!cfg) {
    g_set_error (err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_KEY_NOT_FOUND,
        "[%s] needs config-file", group);
    return FALSE;
  }
  path = resolve_path (app, cfg);
  g_free (cfg);
  if (!g_file_test (path, G_FILE_TEST_IS_REGULAR)) {
    g_set_error (err, G_FILE_ERROR, G_FILE_ERROR_NOENT,
        "[%s] config-file %s not found", group, path);
    g_free (path);
    return FALSE;
  }
  g_string_append_printf (app->desc, "%s ! mlinfer name=%s config-file=",
      queue ? " ! queue max-size-buffers=4" : "", name);
  append_quoted (app->desc, path);
  append_props (app, group, gie_keys);
  g_free (path);
  return TRUE;
}

/* type=file / type=rtsp: picture -> hardware H.264/H.265 encoder. */
static gboolean
append_encoder (App *app, const gchar *group, gboolean rtsp,
    const gchar **codec_name, GError **err)
{
  gchar *c = get_str (app, group, "codec");
  gboolean h265 = c && (g_str_equal (c, "2") || !g_ascii_strcasecmp (c,
          "h265") || !g_ascii_strcasecmp (c, "hevc"));
  gboolean h264 = !c || g_str_equal (c, "1") || !g_ascii_strcasecmp (c,
      "h264");
  gint bitrate = get_int (app, group, "bitrate", rtsp ? 4000000 : 8000000);

  if (!h264 && !h265) {
    g_set_error (err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
        "[%s] codec=%s: use h264 (1) or h265 (2)", group, c);
    g_free (c);
    return FALSE;
  }
  g_free (c);
  *codec_name = h265 ? "h265" : "h264";
  /* streams: no B-frames and a keyframe every second, so a viewer can join
   * at any time and the latency stays low */
  g_string_append_printf (app->desc, "mldownload ! videoconvert ! "
      "video/x-raw,format=NV12 ! vtenc_%s realtime=true "
      "allow-frame-reordering=false bitrate=%d%s ! %sparse",
      *codec_name, MAX (bitrate / 1000, 1),
      rtsp ? " max-keyframe-interval-duration=1000000000" : "", *codec_name);
  return TRUE;
}

static gboolean
append_sink (App *app, const gchar *group, GError **err)
{
  gchar *type = get_str (app, group, "type");
  const gchar *t = type ? type : "display";
  const gchar *codec;
  gboolean ok = TRUE;

  check_keys (app, group, sink_keys);
  if (g_str_equal (t, "1") || g_str_equal (t, "fakesink")) {
    g_string_append_printf (app->desc, "fakesink sync=%s async=false",
        get_flag (app, group, "sync", FALSE) ? "true" : "false");
  } else if (g_str_equal (t, "2") || g_str_equal (t, "display")) {
    g_string_append_printf (app->desc, "mldownload ! videoconvert ! "
        "osxvideosink sync=%s", get_flag (app, group, "sync", TRUE) ?
        "true" : "false");
    app->has_display = TRUE;
  } else if (g_str_equal (t, "3") || g_str_equal (t, "file")) {
    gchar *out = get_str (app, group, "output-file");
    if (!out) {
      g_set_error (err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_KEY_NOT_FOUND,
          "[%s] type=file needs output-file", group);
      ok = FALSE;
    } else if ((ok = append_encoder (app, group, FALSE, &codec, err))) {
      const gchar *mux = g_str_has_suffix (out, ".mov") ? "qtmux" : "mp4mux";
      g_string_append_printf (app->desc, " ! %s ! filesink sync=%s "
          "location=", mux, get_flag (app, group, "sync", FALSE) ?
          "true" : "false");
      append_quoted (app->desc, out);
    }
    g_free (out);
  } else if (g_str_equal (t, "4") || g_str_equal (t, "rtsp")) {
    /* As deepstream-app: RTP over local UDP to an RTSP server in this
     * process, which serves it (shared) to any number of viewers. */
    RtspOut *o = g_new0 (RtspOut, 1);
    gchar *path = get_str (app, group, "rtsp-path");

    o->rtsp_port = get_int (app, group, "rtsp-port", 8554);
    o->udp_port = get_int (app, group, "udp-port",
        5400 + (gint) app->rtsp_outs->len);
    o->path = g_strdup_printf ("%s%s", path && path[0] == '/' ? "" : "/",
        path ? path : "mlstream");
    g_free (path);
    g_ptr_array_add (app->rtsp_outs, o);
    for (guint i = 0; i + 1 < app->rtsp_outs->len; i++) {
      RtspOut *p = g_ptr_array_index (app->rtsp_outs, i);
      if (p->udp_port == o->udp_port || (p->rtsp_port == o->rtsp_port &&
              g_str_equal (p->path, o->path))) {
        g_set_error (err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
            "[%s] udp-port or rtsp-port + rtsp-path already used by "
            "another sink", group);
        return FALSE;
      }
    }
    if ((ok = append_encoder (app, group, TRUE, &codec, err))) {
      o->codec = codec;
      g_string_append_printf (app->desc, " ! rtp%spay config-interval=-1 "
          "pt=96 ! udpsink host=127.0.0.1 port=%d async=false sync=%s",
          codec, o->udp_port, get_flag (app, group, "sync", TRUE) ?
          "true" : "false");
    }
  } else {
    g_set_error (err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
        "[%s] type=%s: use fakesink (1), display (2), file (3) or "
        "rtsp (4)", group, t);
    ok = FALSE;
  }
  g_free (type);
  return ok;
}

static gboolean
build_description (App *app, GError **err)
{
  GPtrArray *sources = numbered_groups (app, "source");
  GPtrArray *sinks = numbered_groups (app, "sink");
  GPtrArray *sgies = numbered_groups (app, "secondary-gie");
  GPtrArray *src_frag = g_ptr_array_new_with_free_func (g_free);
  GPtrArray *uris = g_ptr_array_new ();
  GPtrArray *enabled_sinks = g_ptr_array_new ();
  gboolean ok = FALSE, tiler;
  gchar *last = g_strdup ("mux");

  app->desc = g_string_new (NULL);
  app->rtsp_outs = g_ptr_array_new_with_free_func (rtsp_out_free);

  /* known groups */
  {
    static const gchar *known[] = { "application", "streammux",
      "primary-gie", "tracker", "tiled-display", "osd", NULL
    };
    gchar **groups = g_key_file_get_groups (app->kf, NULL);
    for (gchar **g = groups; *g; g++) {
      gboolean k = g_strv_contains (known, *g);
      for (guint i = 0; !k && i < sources->len; i++)
        k = g_str_equal (*g, g_ptr_array_index (sources, i));
      for (guint i = 0; !k && i < sinks->len; i++)
        k = g_str_equal (*g, g_ptr_array_index (sinks, i));
      for (guint i = 0; !k && i < sgies->len; i++)
        k = g_str_equal (*g, g_ptr_array_index (sgies, i));
      if (!k)
        g_printerr ("warning: [%s]: unknown group, ignored\n", *g);
    }
    g_strfreev (groups);
  }
  if (g_key_file_has_group (app->kf, "application"))
    check_keys (app, "application", app_keys);
  if (get_flag (app, "application", "enable-perf-measurement", TRUE))
    app->perf_interval = (guint) MAX (get_int (app, "application",
            "perf-measurement-interval-sec", 5), 0);

  /* sources */
  for (guint i = 0; i < sources->len; i++) {
    const gchar *g = g_ptr_array_index (sources, i);
    gchar *uri_s;
    gint n;

    check_keys (app, g, source_keys);
    if (!group_enabled (app, g))
      continue;
    uri_s = get_str (app, g, "uri");
    if (!uri_s || !*uri_s) {
      g_set_error (err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_KEY_NOT_FOUND,
          "[%s] needs uri", g);
      g_free (uri_s);
      goto out;
    }
    n = get_int (app, g, "num-sources", 1);
    for (gint k = 0; k < n; k++) {
      GString *f = g_string_new (NULL);
      gchar *uri = resolve_uri (app, uri_s);

      g_string_append_printf (f, "mlurisrcbin name=src%u uri=", uris->len);
      append_quoted (f, uri);
      {
        GString *saved = app->desc;
        app->desc = f;
        append_props (app, g, source_keys);
        app->desc = saved;
      }
      g_string_append_printf (f, " ! queue ! mux.sink_%u", uris->len);
      g_ptr_array_add (src_frag, g_string_free (f, FALSE));
      g_ptr_array_add (uris, uri);
    }
    g_free (uri_s);
  }
  if (uris->len == 0) {
    g_set_error (err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_GROUP_NOT_FOUND,
        "no enabled [sourceN] group with a uri");
    goto out;
  }
  if (uris->len > MAX_SOURCES) {
    g_set_error (err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
        "%u sources: at most %d per pipeline", uris->len, MAX_SOURCES);
    goto out;
  }
  app->num_sources = uris->len;

  /* streammux; batch-size follows the number of sources */
  g_string_append_printf (app->desc, "mlstreammux name=mux batch-size=%u",
      app->num_sources);
  if (g_key_file_has_group (app->kf, "streammux")) {
    check_keys (app, "streammux", mux_keys);
    if (g_key_file_has_key (app->kf, "streammux", "batch-size", NULL))
      g_printerr ("warning: [streammux] batch-size: set to the number of "
          "sources (%u)\n", app->num_sources);
    append_props (app, "streammux", mux_keys);
  }
  if (!has_prop_key (app, "streammux", mux_keys, "width"))
    g_string_append (app->desc, " width=1920");
  if (!has_prop_key (app, "streammux", mux_keys, "height"))
    g_string_append (app->desc, " height=1080");

  /* primary inference (own thread on each side) */
  if (g_key_file_has_group (app->kf, "primary-gie"))
    check_keys (app, "primary-gie", gie_keys);
  if (group_enabled (app, "primary-gie")) {
    if (!append_gie (app, "primary-gie", "pgie", TRUE, err))
      goto out;
    g_free (last);
    last = g_strdup ("pgie");
  }

  /* tracker: right after inference, in its thread (metadata only) */
  if (g_key_file_has_group (app->kf, "tracker"))
    check_keys (app, "tracker", tracker_keys);
  if (group_enabled (app, "tracker")) {
    gchar *algo = get_str (app, "tracker", "algorithm");
    if (algo && !g_strv_contains ((const gchar *[]) { "bytetrack", "sort",
                "iou", "0", "1", "2", NULL }, algo)) {
      g_set_error (err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
          "[tracker] algorithm=%s: expected bytetrack, sort or iou", algo);
      g_free (algo);
      goto out;
    }
    g_free (algo);
    if (!group_enabled (app, "primary-gie"))
      g_printerr ("warning: [tracker] without [primary-gie]: nothing to "
          "track unless objects are added another way\n");
    g_string_append (app->desc, " ! mltracker name=tracker");
    append_props (app, "tracker", tracker_keys);
    g_free (last);
    last = g_strdup ("tracker");
  }

  /* secondary inference: on the (tracked) objects, in [secondary-gieN]
   * order; what to run on is in each model config file */
  for (guint i = 0; i < sgies->len; i++) {
    const gchar *g = g_ptr_array_index (sgies, i);
    gchar *name;
    check_keys (app, g, gie_keys);
    if (!group_enabled (app, g))
      continue;
    if (!group_enabled (app, "primary-gie"))
      g_printerr ("warning: [%s] without [primary-gie]: no objects to run "
          "on unless they are added another way\n", g);
    name = g_strdup_printf ("sgie%s", g + strlen ("secondary-gie"));
    if (!append_gie (app, g, name, FALSE, err)) {
      g_free (name);
      goto out;
    }
    g_free (last);
    last = name;
  }
  if (group_enabled (app, "primary-gie") || group_enabled (app, "tracker") ||
      g_str_has_prefix (last, "sgie"))
    g_string_append (app->desc, " ! queue max-size-buffers=4");

  /* perf counting point: the batch as it leaves inference (or the mux) */
  app->perf_element = g_strdup (last);
  app->perf_pad = "src";

  /* sinks decide whether a single picture is needed */
  for (guint i = 0; i < sinks->len; i++)
    if (group_enabled (app, g_ptr_array_index (sinks, i)))
      g_ptr_array_add (enabled_sinks, g_ptr_array_index (sinks, i));
  if (enabled_sinks->len == 0) {
    g_set_error (err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_GROUP_NOT_FOUND,
        "no enabled [sinkN] group");
    goto out;
  }

  if (g_key_file_has_group (app->kf, "tiled-display"))
    check_keys (app, "tiled-display", tiler_keys);
  tiler = !g_key_file_has_group (app->kf, "tiled-display") ||
      group_enabled (app, "tiled-display");
  if (tiler) {
    g_string_append (app->desc, " ! mltiler name=tiler");
    append_props (app, "tiled-display", tiler_keys);
    if (!has_prop_key (app, "tiled-display", tiler_keys, "width"))
      g_string_append (app->desc, " width=1280");
    if (!has_prop_key (app, "tiled-display", tiler_keys, "height"))
      g_string_append (app->desc, " height=720");
  } else {
    for (guint i = 0; i < enabled_sinks->len; i++) {
      gchar *t = get_str (app, g_ptr_array_index (enabled_sinks, i), "type");
      gboolean fake = t && (g_str_equal (t, "1") ||
          g_str_equal (t, "fakesink"));
      g_free (t);
      if (!fake) {
        g_set_error (err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
            "[%s] shows or records a picture: needs [tiled-display] "
            "enabled (only fakesink takes the raw batch)",
            (gchar *) g_ptr_array_index (enabled_sinks, i));
        goto out;
      }
    }
  }

  if (g_key_file_has_group (app->kf, "osd"))
    check_keys (app, "osd", osd_keys);
  if (group_enabled (app, "osd")) {
    if (!tiler) {
      g_printerr ("warning: [osd] needs [tiled-display]: skipped\n");
    } else {
      g_string_append (app->desc, " ! mlosd name=osd");
      append_props (app, "osd", osd_keys);
    }
  }

  /* sinks: one directly, several through a tee */
  if (enabled_sinks->len == 1) {
    g_string_append (app->desc, " ! ");
    if (!append_sink (app, g_ptr_array_index (enabled_sinks, 0), err))
      goto out;
  } else {
    g_string_append (app->desc, " ! tee name=t");
    for (guint i = 0; i < enabled_sinks->len; i++) {
      g_string_append (app->desc, "  t. ! queue ! ");
      if (!append_sink (app, g_ptr_array_index (enabled_sinks, i), err))
        goto out;
    }
  }

  for (guint i = 0; i < src_frag->len; i++)
    g_string_append_printf (app->desc, "  %s",
        (gchar *) g_ptr_array_index (src_frag, i));

  app->uris = g_new0 (gchar *, uris->len + 1);
  for (guint i = 0; i < uris->len; i++)
    app->uris[i] = g_ptr_array_index (uris, i);
  g_ptr_array_set_size (uris, 0);
  ok = TRUE;

out:
  if (app->bad_value) {         /* rather than what may follow from it */
    g_clear_error (err);
    g_propagate_error (err, g_steal_pointer (&app->bad_value));
    ok = FALSE;
  }
  g_ptr_array_set_free_func (uris, g_free);
  g_ptr_array_unref (uris);
  g_ptr_array_unref (src_frag);
  g_ptr_array_unref (enabled_sinks);
  g_ptr_array_unref (sources);
  g_ptr_array_unref (sinks);
  g_ptr_array_unref (sgies);
  g_free (last);
  return ok;
}

/* ---- running ------------------------------------------------------------ */

static GstPadProbeReturn
perf_probe (GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
  App *app = data;
  MLBatchMeta *b = ml_buffer_get_batch_meta (GST_PAD_PROBE_INFO_BUFFER (info));

  for (guint i = 0; b && i < ml_batch_meta_get_num_frames (b); i++) {
    guint id = ml_batch_meta_get_frame (b, i)->source_id;
    if (id < MAX_SOURCES)
      __atomic_add_fetch (&app->frames[id], 1, __ATOMIC_RELAXED);
  }
  return GST_PAD_PROBE_OK;
}

static void
print_perf (App *app, gboolean final)
{
  gint64 now = g_get_monotonic_time ();
  gdouble dt = (now - app->t_last) / 1e6, total = (now - app->t_start) / 1e6;
  gdouble sum = 0;
  GString *s = g_string_new (final ? "**PERF (total):" : "**PERF:");

  for (guint i = 0; i < app->num_sources; i++) {
    guint64 f = __atomic_load_n (&app->frames[i], __ATOMIC_RELAXED);
    gdouble fps = dt > 0 ? (f - app->last_frames[i]) / dt : 0;
    gdouble avg = total > 0 ? f / total : 0;
    if (final)
      g_string_append_printf (s, "  %.2f", avg);
    else
      g_string_append_printf (s, "  %.2f (%.2f)", fps, avg);
    sum += final ? avg : fps;
    app->last_frames[i] = f;
  }
  g_string_append_printf (s, "   | %.1f fps total", sum);
  g_print ("%s\n", s->str);
  g_string_free (s, TRUE);
  app->t_last = now;
}

static gboolean
on_perf_timer (gpointer data)
{
  print_perf (data, FALSE);
  return G_SOURCE_CONTINUE;
}

static gboolean
on_eos_timeout (gpointer data)
{
  App *app = data;
  g_printerr ("no EOS after 10 s, quitting\n");
  g_main_loop_quit (app->loop);
  return G_SOURCE_REMOVE;
}

static gboolean
on_sigint (gpointer data)
{
  App *app = data;

  if (app->interrupted) {
    g_printerr ("quitting\n");
    g_main_loop_quit (app->loop);
    return G_SOURCE_CONTINUE;
  }
  app->interrupted = TRUE;
  g_printerr ("\nstopping (EOS, Ctrl+C again to quit now)...\n");
  gst_element_send_event (app->pipeline, gst_event_new_eos ());
  g_timeout_add_seconds (10, on_eos_timeout, app);
  return G_SOURCE_CONTINUE;
}

static gboolean
on_bus (GstBus *bus, GstMessage *msg, gpointer data)
{
  App *app = data;

  switch (GST_MESSAGE_TYPE (msg)) {
    case GST_MESSAGE_ERROR:{
      GError *e = NULL;
      gchar *dbg = NULL;
      gst_message_parse_error (msg, &e, &dbg);
      g_printerr ("ERROR from %s: %s\n", GST_OBJECT_NAME (msg->src),
          e->message);
      if (dbg)
        g_printerr ("  %s\n", dbg);
      g_error_free (e);
      g_free (dbg);
      app->exit_code = 1;
      g_main_loop_quit (app->loop);
      break;
    }
    case GST_MESSAGE_WARNING:{
      GError *e = NULL;
      gst_message_parse_warning (msg, &e, NULL);
      g_printerr ("WARNING from %s: %s\n", GST_OBJECT_NAME (msg->src),
          e->message);
      g_error_free (e);
      break;
    }
    case GST_MESSAGE_EOS:
      g_print ("end of stream\n");
      g_main_loop_quit (app->loop);
      break;
    case GST_MESSAGE_ELEMENT:
      if (gst_message_has_name (msg, "ml-source-reconnect")) {
        const GstStructure *st = gst_message_get_structure (msg);
        gint attempt = 0;
        gst_structure_get_int (st, "attempt", &attempt);
        g_printerr ("[%s] reconnecting (attempt %d): %s\n",
            GST_OBJECT_NAME (msg->src), attempt,
            gst_structure_get_string (st, "uri"));
      }
      break;
    default:
      break;
  }
  return G_SOURCE_CONTINUE;
}

/* IPv4 addresses viewers on the network can use. */
static GPtrArray *
local_addresses (void)
{
  GPtrArray *out = g_ptr_array_new_with_free_func (g_free);
  struct ifaddrs *ifs, *i;

  if (getifaddrs (&ifs) != 0)
    return out;
  for (i = ifs; i; i = i->ifa_next) {
    char buf[INET_ADDRSTRLEN];
    if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET ||
        !(i->ifa_flags & IFF_UP) || (i->ifa_flags & IFF_LOOPBACK))
      continue;
    if (inet_ntop (AF_INET, &((struct sockaddr_in *) i->ifa_addr)->sin_addr,
            buf, sizeof (buf)))
      g_ptr_array_add (out, g_strdup (buf));
  }
  freeifaddrs (ifs);
  return out;
}

/* One RTSP server per rtsp-port, one mount per rtsp sink. Returns FALSE if
 * a port cannot be used. */
static gboolean
start_rtsp_servers (App *app, GPtrArray *servers, GArray *watch_ids)
{
  GPtrArray *addrs = NULL;

  for (guint i = 0; i < app->rtsp_outs->len; i++) {
    RtspOut *o = g_ptr_array_index (app->rtsp_outs, i);
    GstRTSPServer *server = NULL;
    GstRTSPMountPoints *mounts;
    GstRTSPMediaFactory *factory;
    gchar *launch;

    for (guint k = 0; k < servers->len; k++) {
      GstRTSPServer *s = g_ptr_array_index (servers, k);
      if (gst_rtsp_server_get_bound_port (s) == o->rtsp_port)
        server = s;
    }
    if (!server) {
      gchar *service = g_strdup_printf ("%d", o->rtsp_port);
      guint id;
      server = gst_rtsp_server_new ();
      gst_rtsp_server_set_service (server, service);
      g_free (service);
      id = gst_rtsp_server_attach (server, NULL);
      if (id == 0) {
        g_printerr ("ERROR: cannot serve RTSP on port %d (in use?)\n",
            o->rtsp_port);
        g_object_unref (server);
        if (addrs)
          g_ptr_array_unref (addrs);
        return FALSE;
      }
      g_array_append_val (watch_ids, id);
      g_ptr_array_add (servers, server);
    }

    /* re-payloaded (no decoding): the server wants a payloader as pay0 */
    launch = g_strdup_printf ("( udpsrc port=%d buffer-size=2097152 "
        "caps=\"application/x-rtp, media=video, clock-rate=90000, "
        "encoding-name=%s, payload=96\" ! rtp%sdepay ! rtp%spay name=pay0 "
        "pt=96 config-interval=-1 )", o->udp_port,
        g_str_equal (o->codec, "h265") ? "H265" : "H264", o->codec, o->codec);
    factory = gst_rtsp_media_factory_new ();
    gst_rtsp_media_factory_set_launch (factory, launch);
    gst_rtsp_media_factory_set_shared (factory, TRUE);
    g_free (launch);
    mounts = gst_rtsp_server_get_mount_points (server);
    gst_rtsp_mount_points_add_factory (mounts, o->path, factory);
    g_object_unref (mounts);

    if (!addrs)
      addrs = local_addresses ();
    g_print ("RTSP output: rtsp://127.0.0.1:%d%s\n", o->rtsp_port, o->path);
    for (guint k = 0; k < addrs->len; k++)
      g_print ("             rtsp://%s:%d%s\n",
          (gchar *) g_ptr_array_index (addrs, k), o->rtsp_port, o->path);
  }
  if (addrs)
    g_ptr_array_unref (addrs);
  return TRUE;
}

static gint
run (App *app)
{
  GError *err = NULL;
  GstBus *bus;
  guint perf_id = 0, sig_id;
  GPtrArray *servers = g_ptr_array_new_with_free_func (g_object_unref);
  GArray *watch_ids = g_array_new (FALSE, FALSE, sizeof (guint));

  if (!start_rtsp_servers (app, servers, watch_ids)) {
    g_ptr_array_unref (servers);
    g_array_unref (watch_ids);
    return 1;
  }

  app->pipeline = gst_parse_launch (app->desc->str, &err);
  if (err) {
    g_printerr ("pipeline: %s\n", err->message);
    g_clear_error (&err);
    gst_clear_object (&app->pipeline);
    for (guint i = 0; i < watch_ids->len; i++)
      g_source_remove (g_array_index (watch_ids, guint, i));
    g_ptr_array_unref (servers);
    g_array_unref (watch_ids);
    return 1;
  }

  if (app->perf_interval > 0) {
    GstElement *e = gst_bin_get_by_name (GST_BIN (app->pipeline),
        app->perf_element);
    GstPad *pad = gst_element_get_static_pad (e, app->perf_pad);
    gst_pad_add_probe (pad, GST_PAD_PROBE_TYPE_BUFFER, perf_probe, app, NULL);
    gst_object_unref (pad);
    gst_object_unref (e);
  }

  app->loop = g_main_loop_new (NULL, FALSE);
  bus = gst_element_get_bus (app->pipeline);
  gst_bus_add_watch (bus, on_bus, app);
  sig_id = g_unix_signal_add (SIGINT, on_sigint, app);

  if (gst_element_set_state (app->pipeline, GST_STATE_PLAYING) ==
      GST_STATE_CHANGE_FAILURE) {
    /* the bus has the reason */
    app->exit_code = 1;
    GstMessage *m = gst_bus_pop_filtered (bus, GST_MESSAGE_ERROR);
    if (m) {
      on_bus (bus, m, app);
      gst_message_unref (m);
    } else {
      g_printerr ("ERROR: pipeline failed to start\n");
    }
  } else {
    app->t_start = app->t_last = g_get_monotonic_time ();
    if (app->perf_interval > 0)
      perf_id = g_timeout_add_seconds (app->perf_interval, on_perf_timer,
          app);
    g_main_loop_run (app->loop);
    if (app->perf_interval > 0)
      print_perf (app, TRUE);
  }

  if (perf_id)
    g_source_remove (perf_id);
  g_source_remove (sig_id);
  gst_bus_remove_watch (bus);
  gst_object_unref (bus);
  gst_element_set_state (app->pipeline, GST_STATE_NULL);
  gst_object_unref (app->pipeline);
  g_main_loop_unref (app->loop);
  for (guint i = 0; i < watch_ids->len; i++)
    g_source_remove (g_array_index (watch_ids, guint, i));
  g_ptr_array_unref (servers);
  g_array_unref (watch_ids);
  return app->exit_code;
}

/* ---- main --------------------------------------------------------------- */

/* Find the mlstream plugin next to this executable (build tree, install
 * prefix, binary package) when GST_PLUGIN_PATH doesn't already have it. */
static void
setup_plugin_path (void)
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

static int
real_main (int argc, char **argv, gpointer data)
{
  App app = { 0 };
  gchar *config = NULL;
  gboolean dry_run = FALSE;
  GError *err = NULL;
  GOptionEntry entries[] = {
    {"config", 'c', 0, G_OPTION_ARG_FILENAME, &config,
        "Application config (INI)", "FILE"},
    {"dry-run", 'n', 0, G_OPTION_ARG_NONE, &dry_run,
        "Print the pipeline (gst-launch-1.0 syntax) and exit", NULL},
    {NULL}
  };
  GOptionContext *ctx = g_option_context_new ("- MLStream multi-stream app");
  gint ret = 1;

  g_option_context_add_main_entries (ctx, entries, NULL);
  g_option_context_add_group (ctx, gst_init_get_option_group ());
  if (!g_option_context_parse (ctx, &argc, &argv, &err)) {
    g_printerr ("%s\n", err->message);
    goto done;
  }
  if (!config) {
    gchar *help = g_option_context_get_help (ctx, TRUE, NULL);
    g_printerr ("%s", help);
    g_free (help);
    ret = 2;
    goto done;
  }

  app.kf = g_key_file_new ();
  if (!g_key_file_load_from_file (app.kf, config, G_KEY_FILE_NONE, &err)) {
    gchar *text = ml_hide_passwords (err->message);     /* quotes the line */
    g_printerr ("%s: %s\n", config, text);
    g_free (text);
    goto done;
  }
  {
    gchar *abs = g_canonicalize_filename (config, NULL);
    app.config_path = abs;
    app.config_dir = g_path_get_dirname (abs);
  }

  if (!build_description (&app, &err)) {
    g_printerr ("%s: %s\n", config, err->message);
    goto done;
  }

  if (dry_run) {
    gchar *shown = ml_hide_passwords (app.desc->str);
    if (!g_str_equal (shown, app.desc->str))
      g_printerr ("note: this command contains passwords\n");
    g_free (shown);
    g_print ("gst-launch-1.0 -e %s\n", app.desc->str);
    ret = 0;
    goto done;
  }

  if (!gst_registry_find_plugin (gst_registry_get (), "mlstream")) {
    g_printerr ("mlstream GStreamer plugin not found: set GST_PLUGIN_PATH "
        "to the directory of libgstmlstream.dylib\n");
    goto done;
  }

  g_print ("%u source%s:\n", app.num_sources, app.num_sources > 1 ? "s" : "");
  for (guint i = 0; i < app.num_sources; i++) {
    gchar *uri = ml_hide_passwords (app.uris[i]);
    g_print ("  src%-2u %s\n", i, uri);
    g_free (uri);
  }
  if (app.perf_interval > 0)
    g_print ("**PERF: FPS per source (average since start), every %u s\n",
        app.perf_interval);

  ret = run (&app);

done:
  g_clear_error (&err);
  g_option_context_free (ctx);
  if (app.desc)
    g_string_free (app.desc, TRUE);
  g_strfreev (app.uris);
  g_free (app.perf_element);
  if (app.rtsp_outs)
    g_ptr_array_unref (app.rtsp_outs);
  g_free (app.config_path);
  g_free (app.config_dir);
  if (app.kf)
    g_key_file_unref (app.kf);
  g_free (config);
  return ret;
}

int
main (int argc, char **argv)
{
  setup_plugin_path ();
  /* osxvideosink needs the Cocoa main loop on the main thread */
  return gst_macos_main ((GstMainFunc) real_main, argc, argv, NULL);
}
