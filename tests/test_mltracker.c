/*
 * Integration test for mltracker in a pipeline: a moving object injected
 * before the tracker on 1 frame out of 3 (as mlinfer interval=2 would do),
 * checked after it: one stable id, filtered rect, detector_rect kept,
 * predicted objects on the frames in between. The same as a node of a flow,
 * with objects of two models, and with boxes that its Detect was not sure of.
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

/* Model 1 finds a car on every 5th image, model 2 a bag on every image. Port
 * 0: what the models found; the bag of image 7 and all of images 20 to 22 do
 * not come to the tracker, port 1. A plate rides on the car. */
static GstPadProbeReturn
inject_flow (GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
  MLBatchMeta *b = ml_buffer_get_batch_meta (GST_PAD_PROBE_INFO_BUFFER (info));
  MLFrameMeta *f = ml_batch_meta_get_frame (b, 0);
  gboolean marked = f->frame_num < 20 || f->frame_num > 22;

  (void) pad;
  (void) data;
  f->infer_done = TRUE;
  if (marked)
    ml_frame_meta_mark (f, 0);
  ml_frame_meta_set_ran (f, 2);
  if (f->frame_num % 5 == 0)
    ml_frame_meta_set_ran (f, 1);
  for (guint i = 0; i < 3; i++) {
    MLObjectMeta *o;

    if (i != 1 && f->frame_num % 5)
      continue;
    o = ml_batch_meta_acquire_object (b);
    o->unique_component_id = i == 1 ? 2 : 1;
    o->class_id = 0;
    o->confidence = 0.9f;
    o->rect = o->detector_rect = i == 1 ? (MLRect) { 200, 100, 50, 50 } :
        (MLRect) { 10.0f + 2 * f->frame_num, 50, 40, 80 };
    ml_object_meta_set_label (o, i == 0 ? "car" : i == 1 ? "bag" : "plate");
    if (i == 2)
      o->parent = ml_frame_meta_get_object (f, 0);
    if (marked && !(i == 1 && f->frame_num == 7))
      ml_object_meta_mark (o, 0);
    ml_frame_meta_add_object (f, o);
  }
  return GST_PAD_PROBE_OK;
}

static void
test_two_models_in_a_flow (void)
{
  GError *err = NULL;
  GstElement *pipe = gst_parse_launch ("videotestsrc num-buffers=45 ! "
      "video/x-raw,format=NV12,width=320,height=240,framerate=30/1 ! "
      "mlupload ! m.sink_0 mlstreammux name=m width=320 height=240 ! "
      "identity name=inj ! mltracker in-marks=1 out-port=1 ! "
      "appsink name=sink sync=false", &err);
  GstElement *inj, *sink;
  GstPad *pad;
  GstSample *s;
  guint frames = 0;

  g_assert_no_error (err);
  inj = gst_bin_get_by_name (GST_BIN (pipe), "inj");
  pad = gst_element_get_static_pad (inj, "src");
  gst_pad_add_probe (pad, GST_PAD_PROBE_TYPE_BUFFER, inject_flow, NULL, NULL);
  gst_object_unref (pad);
  gst_object_unref (inj);
  sink = gst_bin_get_by_name (GST_BIN (pipe), "sink");
  gst_element_set_state (pipe, GST_STATE_PLAYING);
  while ((s = gst_app_sink_try_pull_sample (GST_APP_SINK (sink),
              10 * GST_SECOND))) {
    MLFrameMeta *f = ml_batch_meta_get_frame (ml_buffer_get_batch_meta
        (gst_sample_get_buffer (s)), 0);
    gint64 k = f->frame_num;
    guint cars = 0, bags = 0, out = 0;

    frames++;
    for (guint i = 0; i < ml_frame_meta_get_num_objects (f); i++) {
      MLObjectMeta *o = ml_frame_meta_get_object (f, i);
      gboolean passed = ml_object_meta_has_mark (o, ML_PORT_MASK (1));

      out += passed;
      if (o->parent) {          /* goes through as it is */
        g_assert_cmpuint (o->object_id, ==, ML_UNTRACKED_OBJECT_ID);
        g_assert_true (passed == ml_object_meta_has_mark (o, 1));
        continue;
      }
      if (!passed) {            /* not this node's business */
        g_assert_cmpuint (o->object_id, ==, ML_UNTRACKED_OBJECT_ID);
        continue;
      }
      if (o->unique_component_id == 1) {
        cars++;
        if (k >= 5)
          g_assert_cmpuint (o->object_id, ==, 2);
        /* predicted: made by this node, so only its own mark */
        g_assert_true (ml_object_meta_has_mark (o, 1) == (k % 5 == 0));
      } else {
        bags++;
        if (k >= 1)
          g_assert_cmpuint (o->object_id, ==, 1);
      }
    }
    if (k >= 20 && k <= 22) {
      g_assert_cmpuint (out, ==, 0);
      g_assert_false (ml_frame_meta_has_mark (f, ML_PORT_MASK (1)));
    } else {
      g_assert_true (ml_frame_meta_has_mark (f, ML_PORT_MASK (1)));
      g_assert_cmpuint (cars, ==, k >= 5 || k == 0);
      g_assert_cmpuint (bags, ==, k != 7);
    }
    gst_sample_unref (s);
  }
  g_assert_cmpuint (frames, ==, FRAMES);
  gst_element_set_state (pipe, GST_STATE_NULL);
  gst_object_unref (sink);
  gst_object_unref (pipe);
}

/* Model 1 is sure of a van on images 0 to 9 and from 30 on, and not between
 * (no mark); on every fourth image it says truck. It is never sure of what is
 * at 200. */
static GstPadProbeReturn
inject_weak (GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
  MLBatchMeta *b = ml_buffer_get_batch_meta (GST_PAD_PROBE_INFO_BUFFER (info));
  MLFrameMeta *f = ml_batch_meta_get_frame (b, 0);

  (void) pad;
  (void) data;
  f->infer_done = TRUE;
  ml_frame_meta_mark (f, 1);
  ml_frame_meta_set_ran (f, 1);
  for (guint i = 0; i < 2; i++) {
    MLObjectMeta *o = ml_batch_meta_acquire_object (b);
    gboolean sure = !i && (f->frame_num < 10 || f->frame_num >= 30);

    o->unique_component_id = 1;
    o->class_id = f->frame_num % 4 == 3 ? 7 : 2;
    o->confidence = sure ? 0.9f : 0.3f;
    o->rect = o->detector_rect = i ? (MLRect) { 200, 100, 50, 50 } :
        (MLRect) { 10.0f + 2 * f->frame_num, 50, 60, 40 };
    ml_object_meta_set_label (o, o->class_id == 7 ? "truck" : "car");
    if (sure)
      ml_object_meta_mark (o, 1);
    ml_frame_meta_add_object (f, o);
  }
  return GST_PAD_PROBE_OK;
}

static void
test_weak_in_a_flow (void)
{
  GError *err = NULL;
  GstElement *pipe = gst_parse_launch ("videotestsrc num-buffers=45 ! "
      "video/x-raw,format=NV12,width=320,height=240,framerate=30/1 ! "
      "mlupload ! m.sink_0 mlstreammux name=m width=320 height=240 ! "
      "identity name=inj ! mltracker in-marks=2 out-port=2 "
      "class-agnostic=true ! appsink name=sink sync=false", &err);
  GstElement *inj, *sink;
  GstPad *pad;
  GstSample *s;
  guint frames = 0;

  g_assert_no_error (err);
  inj = gst_bin_get_by_name (GST_BIN (pipe), "inj");
  pad = gst_element_get_static_pad (inj, "src");
  gst_pad_add_probe (pad, GST_PAD_PROBE_TYPE_BUFFER, inject_weak, NULL, NULL);
  gst_object_unref (pad);
  gst_object_unref (inj);
  sink = gst_bin_get_by_name (GST_BIN (pipe), "sink");
  gst_element_set_state (pipe, GST_STATE_PLAYING);
  while ((s = gst_app_sink_try_pull_sample (GST_APP_SINK (sink),
              10 * GST_SECOND))) {
    MLFrameMeta *f = ml_batch_meta_get_frame (ml_buffer_get_batch_meta
        (gst_sample_get_buffer (s)), 0);
    MLObjectMeta *van = ml_frame_meta_get_object (f, 0);
    MLObjectMeta *other = ml_frame_meta_get_object (f, 1);

    g_assert_cmpuint (ml_frame_meta_get_num_objects (f), ==, 2);
    g_assert_true (ml_object_meta_has_mark (van, ML_PORT_MASK (2)));
    g_assert_cmpuint (van->object_id, ==, frames ? 1 :
        ML_UNTRACKED_OBJECT_ID);
    g_assert_cmpstr (van->label, ==, "car");
    g_assert_cmpint (van->class_id, ==, 2);
    /* still not a result of Detect */
    g_assert_true (ml_object_meta_has_mark (van, ML_PORT_MASK (1)) ==
        (f->frame_num < 10 || f->frame_num >= 30));
    g_assert_false (ml_object_meta_has_mark (other, ML_PORT_MASK (2)));
    g_assert_cmpuint (other->object_id, ==, ML_UNTRACKED_OBJECT_ID);
    frames++;
    gst_sample_unref (s);
  }
  g_assert_cmpuint (frames, ==, FRAMES);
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
  g_test_add_func ("/mltracker/two-models-in-a-flow",
      test_two_models_in_a_flow);
  g_test_add_func ("/mltracker/weak-in-a-flow", test_weak_in_a_flow);
  return g_test_run ();
}
