/*
 * Integration test for mltracker in a pipeline: a moving object injected
 * before the tracker on 1 frame out of 3 (as mlinfer interval=2 would do),
 * checked after it: one stable id, filtered rect, detector_rect kept,
 * predicted objects on the frames in between.
 */
#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <mlstream/mlbatchmeta.h>

#define FRAMES 45

static GstPadProbeReturn
inject (GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
  MLBatchMeta *b = ml_buffer_get_batch_meta (GST_PAD_PROBE_INFO_BUFFER (info));
  MLFrameMeta *f = ml_batch_meta_get_frame (b, 0);

  (void) pad;
  (void) data;
  if (f->frame_num % 3 == 0) {
    MLObjectMeta *o = ml_batch_meta_acquire_object (b);
    o->class_id = 0;
    o->confidence = 0.9f;
    o->rect = (MLRect) { 10.0f + 4 * f->frame_num, 50, 40, 80 };
    o->detector_rect = o->rect;
    ml_object_meta_set_label (o, "person");
    ml_frame_meta_add_object (f, o);
    f->infer_done = TRUE;
  }
  return GST_PAD_PROBE_OK;
}

static void
test_ids_and_prediction (void)
{
  GError *err = NULL;
  GstElement *pipe = gst_parse_launch ("videotestsrc num-buffers=45 ! "
      "video/x-raw,format=NV12,width=320,height=240,framerate=30/1 ! "
      "mlupload ! m.sink_0 mlstreammux name=m width=320 height=240 ! "
      "identity name=inj ! mltracker ! appsink name=sink sync=false", &err);
  GstElement *inj, *sink;
  GstPad *pad;
  GstSample *s;
  guint64 id = ML_UNTRACKED_OBJECT_ID;
  guint frames = 0, predicted = 0, tracked = 0;

  g_assert_no_error (err);
  inj = gst_bin_get_by_name (GST_BIN (pipe), "inj");
  pad = gst_element_get_static_pad (inj, "src");
  gst_pad_add_probe (pad, GST_PAD_PROBE_TYPE_BUFFER, inject, NULL, NULL);
  gst_object_unref (pad);
  gst_object_unref (inj);
  sink = gst_bin_get_by_name (GST_BIN (pipe), "sink");
  gst_element_set_state (pipe, GST_STATE_PLAYING);

  while ((s = gst_app_sink_try_pull_sample (GST_APP_SINK (sink),
              10 * GST_SECOND))) {
    MLBatchMeta *b = ml_buffer_get_batch_meta (gst_sample_get_buffer (s));
    MLFrameMeta *f = ml_batch_meta_get_frame (b, 0);
    guint n = ml_frame_meta_get_num_objects (f);

    frames++;
    if (f->frame_num == 0) {
      g_assert_cmpuint (n, ==, 1);      /* first sighting: kept, no id */
      g_assert_cmpuint (ml_frame_meta_get_object (f, 0)->object_id, ==,
          ML_UNTRACKED_OBJECT_ID);
    } else if (f->frame_num >= 3) {
      MLObjectMeta *o;
      g_assert_cmpuint (n, ==, 1);
      o = ml_frame_meta_get_object (f, 0);
      g_assert_cmpstr (o->label, ==, "person");
      if (id == ML_UNTRACKED_OBJECT_ID)
        id = o->object_id;
      g_assert_cmpuint (o->object_id, ==, id);
      if (f->frame_num % 3 == 0) {
        tracked++;
        g_assert_cmpfloat (o->detector_rect.left, ==, 10.0f + 4 *
            f->frame_num);
      } else {
        predicted++;
        g_assert_cmpfloat (o->detector_rect.width, ==, 0.0f);
        if (f->frame_num > 20)
          g_assert_cmpfloat (ABS (o->rect.left - (10.0f + 4 *
                      f->frame_num)), <, 6.0f);
      }
    }
    gst_sample_unref (s);
  }
  g_assert_cmpuint (frames, ==, FRAMES);
  g_assert_cmpuint (id, ==, 1);
  g_assert_cmpuint (tracked, ==, 14);
  g_assert_cmpuint (predicted, >=, 26);

  gst_element_set_state (pipe, GST_STATE_NULL);
  gst_object_unref (sink);
  gst_object_unref (pipe);
}

int
main (int argc, char **argv)
{
  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/mltracker/ids-and-prediction", test_ids_and_prediction);
  return g_test_run ();
}
