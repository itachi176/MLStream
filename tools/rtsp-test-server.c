/*
 * rtsp-test-server: fake RTSP cameras for testing mlurisrcbin / pipelines.
 *
 *   rtsp-test-server [--port 8554] [--size 640x360] [fault...] SOURCE...
 *
 * SOURCE is either
 *   test          a live test pattern (H.264 via VideoToolbox), endless
 *   test-audio    the same with an audio track (G.711), as most cameras have
 *   test-jpeg     the same as JPEG images, which we cannot read
 *   path/to/file  an H.264/HEVC .mp4/.mov, streamed in real time; when it
 *                 ends the client sees EOS (mlurisrcbin then reconnects and
 *                 the file starts again)
 *
 * Mounts rtsp://127.0.0.1:PORT/cam0, /cam1, ... (printed on stdout).
 *
 * What real cameras and networks do, for all the sources of one server:
 *   --clock 1.001        the camera's clock runs 0.1 % too fast
 *   --clock-set 60       after 3 s of streaming its clock is set 60 s ahead
 *   --no-udp             RTP over UDP gets lost, as behind a firewall
 *   --login user:pass    the camera asks for a password
 */
#include <stdio.h>
#include <gst/gst.h>
#include <gst/pbutils/pbutils.h>
#include <gst/rtsp-server/rtsp-server.h>

static gdouble clock_rate = 1.0;
static gint clock_set = 0;
static gboolean no_udp = FALSE;

/* ---- faults -------------------------------------------------------------- */

typedef struct {
  gboolean started;
  guint32 first;                /* RTP timestamp */
} CameraClock;

/* Only the RTP timestamps are changed: packets still leave at the right
 * time, as from a camera whose clock is wrong. */
static gboolean
set_rtp_time (GstBuffer **buf, guint idx, gpointer data)
{
  CameraClock *c = data;
  guint8 be[4];
  guint32 ts, elapsed;

  if (gst_buffer_extract (*buf, 4, be, 4) != 4)
    return TRUE;
  ts = GST_READ_UINT32_BE (be);
  if (!c->started) {
    c->started = TRUE;
    c->first = ts;
  }
  elapsed = ts - c->first;
  ts = c->first + (guint32) (guint64) (elapsed * clock_rate);
  if (elapsed > 3 * 90000)
    ts += (guint32) ((gint64) clock_set * 90000);
  GST_WRITE_UINT32_BE (be, ts);
  *buf = gst_buffer_make_writable (*buf);
  gst_buffer_fill (*buf, 4, be, 4);
  return TRUE;
}

static GstPadProbeReturn
clock_probe (GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
  if (GST_PAD_PROBE_INFO_TYPE (info) & GST_PAD_PROBE_TYPE_BUFFER_LIST) {
    GstBufferList *l =
        gst_buffer_list_make_writable (GST_PAD_PROBE_INFO_BUFFER_LIST (info));
    gst_buffer_list_foreach (l, set_rtp_time, data);
    GST_PAD_PROBE_INFO_DATA (info) = l;
  } else {
    GstBuffer *b = GST_PAD_PROBE_INFO_BUFFER (info);
    set_rtp_time (&b, 0, data);
    GST_PAD_PROBE_INFO_DATA (info) = b;
  }
  return GST_PAD_PROBE_OK;
}

static GstPadProbeReturn
drop_probe (GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
  return GST_PAD_PROBE_DROP;
}

static void
on_element_added (GstBin *bin, GstBin *sub, GstElement *e, gpointer data)
{
  GstElementFactory *f = gst_element_get_factory (e);

  if (f && g_str_equal (GST_OBJECT_NAME (f), "multiudpsink")) {
    GstPad *pad = gst_element_get_static_pad (e, "sink");
    gst_pad_add_probe (pad, GST_PAD_PROBE_TYPE_BUFFER |
        GST_PAD_PROBE_TYPE_BUFFER_LIST, drop_probe, NULL, NULL);
    gst_object_unref (pad);
  }
}

static void
on_media_configure (GstRTSPMediaFactory *factory, GstRTSPMedia *media,
    gpointer data)
{
  GstElement *bin = gst_rtsp_media_get_element (media);

  if (clock_rate != 1.0 || clock_set != 0) {
    GstElement *pay = gst_bin_get_by_name (GST_BIN (bin), "pay0");
    GstPad *pad = gst_element_get_static_pad (pay, "src");
    gst_pad_add_probe (pad, GST_PAD_PROBE_TYPE_BUFFER |
        GST_PAD_PROBE_TYPE_BUFFER_LIST, clock_probe,
        g_new0 (CameraClock, 1), g_free);
    gst_object_unref (pad);
    gst_object_unref (pay);
  }
  if (no_udp) {
    GstObject *pipeline = gst_object_get_parent (GST_OBJECT (bin));
    g_signal_connect (pipeline, "deep-element-added",
        G_CALLBACK (on_element_added), NULL);
    gst_object_unref (pipeline);
  }
  gst_object_unref (bin);
}

/* Basic and digest, user:password. */
static gboolean
require_login (GstRTSPServer *server, const gchar *login)
{
  gchar **up = g_strsplit (login, ":", 2);
  GstRTSPAuth *auth;
  GstRTSPToken *token;
  gchar *basic;

  if (g_strv_length (up) != 2) {
    g_strfreev (up);
    return FALSE;
  }
  auth = gst_rtsp_auth_new ();
  gst_rtsp_auth_set_supported_methods (auth, GST_RTSP_AUTH_BASIC |
      GST_RTSP_AUTH_DIGEST);
  token = gst_rtsp_token_new (GST_RTSP_TOKEN_MEDIA_FACTORY_ROLE,
      G_TYPE_STRING, "viewer", NULL);
  basic = gst_rtsp_auth_make_basic (up[0], up[1]);
  gst_rtsp_auth_add_basic (auth, basic, token);
  gst_rtsp_auth_add_digest (auth, up[0], up[1], token);
  gst_rtsp_server_set_auth (server, auth);
  g_free (basic);
  gst_rtsp_token_unref (token);
  g_object_unref (auth);
  g_strfreev (up);
  return TRUE;
}

/* ---- sources ------------------------------------------------------------- */

static gchar *
launch_for_file (const gchar *path)
{
  GError *err = NULL;
  GstDiscoverer *d = gst_discoverer_new (5 * GST_SECOND, &err);
  gchar *uri = gst_filename_to_uri (path, NULL);
  GstDiscovererInfo *info = d ? gst_discoverer_discover_uri (d, uri, &err)
      : NULL;
  const gchar *codec = NULL;
  gchar *launch = NULL;

  if (info) {
    GList *vs = gst_discoverer_info_get_video_streams (info);
    if (vs) {
      GstCaps *caps = gst_discoverer_stream_info_get_caps (vs->data);
      const gchar *name = gst_structure_get_name (gst_caps_get_structure (caps,
              0));
      if (g_str_equal (name, "video/x-h264"))
        codec = "h264";
      else if (g_str_equal (name, "video/x-h265"))
        codec = "h265";
      gst_caps_unref (caps);
      gst_discoverer_stream_info_list_free (vs);
    }
    gst_discoverer_info_unref (info);
  }
  if (codec)
    launch = g_strdup_printf ("( filesrc location=\"%s\" ! parsebin ! "
        "%sparse config-interval=-1 ! rtp%spay name=pay0 pt=96 )", path, codec,
        codec);
  else
    g_printerr ("%s: no H.264/HEVC video (%s)\n", path,
        err ? err->message : "unknown");

  g_clear_error (&err);
  g_free (uri);
  if (d)
    g_object_unref (d);
  return launch;
}

int
main (int argc, char **argv)
{
  gint port = 8554;
  gchar *size = NULL, *login = NULL;
  gchar **sources = NULL;
  GOptionEntry entries[] = {
    {"port", 'p', 0, G_OPTION_ARG_INT, &port, "RTSP port (default 8554)",
        "PORT"},
    {"size", 's', 0, G_OPTION_ARG_STRING, &size,
        "test pattern size (default 640x360)", "WxH"},
    {"clock", 0, 0, G_OPTION_ARG_DOUBLE, &clock_rate,
        "speed of the camera's clock (default 1.0)", "RATE"},
    {"clock-set", 0, 0, G_OPTION_ARG_INT, &clock_set,
        "after 3 s its clock is set ahead (or back)", "SECONDS"},
    {"no-udp", 0, 0, G_OPTION_ARG_NONE, &no_udp,
        "RTP over UDP gets lost, TCP works", NULL},
    {"login", 0, 0, G_OPTION_ARG_STRING, &login,
        "ask for this user and password", "USER:PASSWORD"},
    {G_OPTION_REMAINING, 0, 0, G_OPTION_ARG_STRING_ARRAY, &sources, NULL,
        "SOURCE..."},
    {NULL}
  };
  GOptionContext *ctx = g_option_context_new ("SOURCE... (test | test-audio | test-jpeg | file)");
  GError *err = NULL;
  GMainLoop *loop;
  GstRTSPServer *server;
  GstRTSPMountPoints *mounts;
  gint w = 640, h = 360;
  gchar *port_str;

  g_option_context_add_main_entries (ctx, entries, NULL);
  g_option_context_add_group (ctx, gst_init_get_option_group ());
  if (!g_option_context_parse (ctx, &argc, &argv, &err) || !sources) {
    g_printerr ("%s\n", err ? err->message : "no SOURCE given");
    g_printerr ("%s", g_option_context_get_help (ctx, TRUE, NULL));
    return 2;
  }
  if (size)
    sscanf (size, "%dx%d", &w, &h);

  loop = g_main_loop_new (NULL, FALSE);
  server = gst_rtsp_server_new ();
  port_str = g_strdup_printf ("%d", port);
  gst_rtsp_server_set_service (server, port_str);
  mounts = gst_rtsp_server_get_mount_points (server);
  if (login && !require_login (server, login)) {
    g_printerr ("--login needs USER:PASSWORD\n");
    return 2;
  }

  for (guint i = 0; sources[i]; i++) {
    GstRTSPMediaFactory *f = gst_rtsp_media_factory_new ();
    gboolean audio = g_str_equal (sources[i], "test-audio");
    gboolean live = audio || g_str_equal (sources[i], "test");
    gchar *launch, *mount;

    if (g_str_equal (sources[i], "test-jpeg"))
      launch = g_strdup ("( videotestsrc is-live=true ! video/x-raw,"
          "format=I420,width=320,height=240,framerate=10/1 ! jpegenc ! "
          "rtpjpegpay name=pay0 pt=26 )");
    else if (live)
      launch = g_strdup_printf ("( videotestsrc is-live=true pattern=ball ! "
          "video/x-raw,width=%d,height=%d,framerate=30/1 ! timeoverlay ! "
          "vtenc_h264 realtime=true allow-frame-reordering=false "
          "max-keyframe-interval=30 ! h264parse config-interval=-1 ! "
          "rtph264pay name=pay0 pt=96 %s )", w, h, audio ?
          "audiotestsrc is-live=true ! audio/x-raw,rate=8000,channels=1 ! "
          "mulawenc ! rtppcmupay name=pay1 pt=0" : "");
    else
      launch = launch_for_file (sources[i]);
    if (!launch)
      return 1;

    gst_rtsp_media_factory_set_launch (f, launch);
    /* live pattern: one shared pipeline; files: each client starts the
     * file from the beginning (like a camera that was restarted) */
    gst_rtsp_media_factory_set_shared (f, live);
    g_signal_connect (f, "media-configure", G_CALLBACK (on_media_configure),
        NULL);
    if (login)
      gst_rtsp_media_factory_add_role (f, "viewer",
          GST_RTSP_PERM_MEDIA_FACTORY_ACCESS, G_TYPE_BOOLEAN, TRUE,
          GST_RTSP_PERM_MEDIA_FACTORY_CONSTRUCT, G_TYPE_BOOLEAN, TRUE, NULL);
    mount = g_strdup_printf ("/cam%u", i);
    gst_rtsp_mount_points_add_factory (mounts, mount, f);
    g_print ("rtsp://127.0.0.1:%d%s  <- %s\n", port, mount, sources[i]);
    g_free (mount);
    g_free (launch);
  }
  g_object_unref (mounts);

  if (gst_rtsp_server_attach (server, NULL) == 0) {
    g_printerr ("cannot listen on port %d\n", port);
    return 1;
  }
  g_print ("ready\n");
  g_main_loop_run (loop);
  return 0;
}
