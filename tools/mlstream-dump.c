/*
 * mlstream-dump: run a pipeline and print its MLBatchMeta as JSON lines.
 *
 *   mlstream-dump "<pipeline ending in ... ! appsink name=sink>"
 *
 * One line per frame:
 *   {"batch":0,"source":0,"frame":0,"pts":0.000,"infer":true,"w":1280,"h":720,
 *    "objects":[{"class":2,"label":"car","conf":0.91,"box":[x,y,w,h],
 *                "id":7,"cls":[{"gie":2,"label":"minivan","conf":0.72}]},
 *               ...],
 *    "cls":[...]}
 * (id: with mltracker, once tracked; cls: classifier results, on objects
 * for secondary classifiers, on the frame for primary ones)
 * Summary (objects per label, timing) goes to stderr.
 */
#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <mlstream/mlbatchmeta.h>

/* Labels are free text (OCR results above all): quote them for JSON. */
static void
append_json_string (GString *line, const gchar *s)
{
  gchar *utf8 = g_utf8_make_valid (s, -1);

  g_string_append_c (line, '"');
  for (const gchar *p = utf8; *p; p++) {
    if (*p == '"' || *p == '\\')
      g_string_append_printf (line, "\\%c", *p);
    else if ((guchar) *p < 0x20)
      g_string_append_printf (line, "\\u%04x", *p);
    else
      g_string_append_c (line, *p);
  }
  g_string_append_c (line, '"');
  g_free (utf8);
}

static void
append_cls (GString *line, const MLClassification *c, gboolean first)
{
  g_string_append_printf (line, "%s{\"gie\":%d,\"class\":%d,\"label\":",
      first ? "" : ",", c->unique_component_id, c->class_id);
  append_json_string (line, c->label);
  g_string_append_printf (line, ",\"conf\":%.3f}", c->confidence);
}

int
main (int argc, char **argv)
{
  GError *err = NULL;
  GstElement *pipe, *sink;
  GHashTable *per_label;
  guint64 batches = 0, frames = 0, objects = 0, inferred = 0;
  gint64 t0;

  gst_init (&argc, &argv);
  if (argc != 2) {
    g_printerr ("usage: %s \"<pipeline> ! appsink name=sink\"\n", argv[0]);
    return 2;
  }

  pipe = gst_parse_launch (argv[1], &err);
  if (!pipe) {
    g_printerr ("parse error: %s\n", err->message);
    return 1;
  }
  sink = gst_bin_get_by_name (GST_BIN (pipe), "sink");
  if (!sink || !GST_IS_APP_SINK (sink)) {
    g_printerr ("pipeline needs an 'appsink name=sink'\n");
    return 1;
  }
  g_object_set (sink, "sync", FALSE, NULL);

  per_label = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  t0 = g_get_monotonic_time ();
  gst_element_set_state (pipe, GST_STATE_PLAYING);

  for (;;) {
    GstSample *s = gst_app_sink_try_pull_sample (GST_APP_SINK (sink),
        30 * GST_SECOND);
    if (!s)
      break;
    MLBatchMeta *b = ml_buffer_get_batch_meta (gst_sample_get_buffer (s));
    for (guint i = 0; b && i < ml_batch_meta_get_num_frames (b); i++) {
      MLFrameMeta *f = ml_batch_meta_get_frame (b, i);
      GString *line = g_string_new (NULL);

      g_string_append_printf (line, "{\"batch\":%" G_GUINT64_FORMAT
          ",\"source\":%u,\"frame\":%" G_GINT64_FORMAT ",\"pts\":%.3f,"
          "\"infer\":%s,\"w\":%u,\"h\":%u,\"objects\":[", batches,
          f->source_id, f->frame_num,
          GST_CLOCK_TIME_IS_VALID (f->pts) ? f->pts / 1e9 : -1.0,
          f->infer_done ? "true" : "false", f->pipeline_width,
          f->pipeline_height);
      for (guint k = 0; k < ml_frame_meta_get_num_objects (f); k++) {
        MLObjectMeta *o = ml_frame_meta_get_object (f, k);
        guint64 cnt;
        g_string_append_printf (line, "%s{\"class\":%d,\"label\":",
            k ? "," : "", o->class_id);
        append_json_string (line, o->label);
        g_string_append_printf (line, ",\"conf\":%.3f,"
            "\"box\":[%.1f,%.1f,%.1f,%.1f]", o->confidence, o->rect.left,
            o->rect.top, o->rect.width, o->rect.height);
        if (o->object_id != ML_UNTRACKED_OBJECT_ID)     /* mltracker */
          g_string_append_printf (line, ",\"id\":%" G_GUINT64_FORMAT,
              o->object_id);
        if (ml_object_meta_get_num_classifications (o)) {
          g_string_append (line, ",\"cls\":[");
          for (guint c = 0; c < ml_object_meta_get_num_classifications (o); c++)
            append_cls (line, ml_object_meta_get_classification (o, c), !c);
          g_string_append_c (line, ']');
        }
        g_string_append_c (line, '}');
        cnt = GPOINTER_TO_SIZE (g_hash_table_lookup (per_label, o->label));
        g_hash_table_replace (per_label, g_strdup (o->label),
            GSIZE_TO_POINTER (cnt + 1));
        objects++;
      }
      g_string_append_c (line, ']');
      if (ml_frame_meta_get_num_classifications (f)) {
        g_string_append (line, ",\"cls\":[");
        for (guint c = 0; c < ml_frame_meta_get_num_classifications (f); c++)
          append_cls (line, ml_frame_meta_get_classification (f, c), !c);
        g_string_append_c (line, ']');
      }
      g_string_append_c (line, '}');
      g_print ("%s\n", line->str);
      g_string_free (line, TRUE);
      frames++;
      if (f->infer_done)
        inferred++;
    }
    batches++;
    gst_sample_unref (s);
  }

  gdouble secs = (g_get_monotonic_time () - t0) / 1e6;
  GstMessage *msg = gst_bus_pop_filtered (GST_ELEMENT_BUS (pipe),
      GST_MESSAGE_ERROR);
  if (msg) {
    gst_message_parse_error (msg, &err, NULL);
    g_printerr ("ERROR: %s\n", err->message);
    gst_message_unref (msg);
  }

  g_printerr ("batches=%" G_GUINT64_FORMAT " frames=%" G_GUINT64_FORMAT
      " inferred=%" G_GUINT64_FORMAT " objects=%" G_GUINT64_FORMAT
      " time=%.2fs (%.0f frames/s)\n", batches, frames, inferred, objects,
      secs, secs > 0 ? frames / secs : 0.0);
  GHashTableIter it;
  gpointer k, v;
  g_hash_table_iter_init (&it, per_label);
  while (g_hash_table_iter_next (&it, &k, &v))
    g_printerr ("  %-14s %" G_GSIZE_FORMAT "\n", (gchar *) k,
        GPOINTER_TO_SIZE (v));

  gst_element_set_state (pipe, GST_STATE_NULL);
  gst_object_unref (sink);
  gst_object_unref (pipe);
  g_hash_table_destroy (per_label);
  return msg ? 1 : 0;
}
