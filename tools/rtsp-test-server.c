/*
 * rtsp-test-server: fake RTSP cameras for testing mlurisrcbin / pipelines.
 *
 *   rtsp-test-server [--port 8554] [--size 640x360] SOURCE...
 *
 * SOURCE is either
 *   test          a live test pattern (H.264 via VideoToolbox), endless
 *   test-audio    the same with an audio track (G.711), as most cameras have
 *   path/to/file  an H.264/HEVC .mp4/.mov, streamed in real time; when it
 *                 ends the client sees EOS (mlurisrcbin then reconnects and
 *                 the file starts again)
 *
 * Mounts rtsp://127.0.0.1:PORT/cam0, /cam1, ... (printed on stdout).
 */
#include <stdio.h>
#include <gst/gst.h>
#include <gst/pbutils/pbutils.h>
#include <gst/rtsp-server/rtsp-server.h>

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
  gchar *size = NULL;
  gchar **sources = NULL;
  GOptionEntry entries[] = {
    {"port", 'p', 0, G_OPTION_ARG_INT, &port, "RTSP port (default 8554)",
        "PORT"},
    {"size", 's', 0, G_OPTION_ARG_STRING, &size,
        "test pattern size (default 640x360)", "WxH"},
    {G_OPTION_REMAINING, 0, 0, G_OPTION_ARG_STRING_ARRAY, &sources, NULL,
        "SOURCE..."},
    {NULL}
  };
  GOptionContext *ctx = g_option_context_new ("SOURCE... (test | test-audio | file)");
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

  for (guint i = 0; sources[i]; i++) {
    GstRTSPMediaFactory *f = gst_rtsp_media_factory_new ();
    gboolean audio = g_str_equal (sources[i], "test-audio");
    gboolean live = audio || g_str_equal (sources[i], "test");
    gchar *launch, *mount;

    if (live)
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
