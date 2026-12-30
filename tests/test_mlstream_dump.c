/*
 * mlstream-dump writes valid JSON whatever is in the labels: with OCR they
 * are any text the camera sees. The tool is built in, and runs a pipeline
 * with an element that adds such labels.
 */
#define main dump_main
#include "../tools/mlstream-dump.c"
#undef main

#include <gst/base/gstbasetransform.h>

static const gchar label[] = "say \"hi\" C:\\new\tline\n2 caf\303\251";
static const gchar json[] =
    "\"say \\\"hi\\\" C:\\\\new\\u0009line\\u000a2 caf\303\251\"";

/* ---- testlabel: one object and one classification per frame -------------- */

typedef GstBaseTransform TestLabel;
typedef GstBaseTransformClass TestLabelClass;
G_DEFINE_TYPE (TestLabel, test_label, GST_TYPE_BASE_TRANSFORM)

static GstFlowReturn
test_label_transform_ip (GstBaseTransform *t, GstBuffer *buf)
{
  MLBatchMeta *b = ml_buffer_get_batch_meta (buf);
  MLClassification cls = { .unique_component_id = 2, .class_id = 5,
    .confidence = 0.5f
  };

  g_strlcpy (cls.label, label, sizeof (cls.label));
  for (guint i = 0; i < ml_batch_meta_get_num_frames (b); i++) {
    MLFrameMeta *f = ml_batch_meta_get_frame (b, i);
    MLObjectMeta *o = ml_batch_meta_acquire_object (b);

    ml_object_meta_set_label (o, label);
    o->class_id = 7;
    o->confidence = 0.25f;
    o->rect = (MLRect) { 1, 2, 3, 4 };
    ml_object_meta_add_classification (o, &cls);
    ml_frame_meta_add_object (f, o);
  }
  return GST_FLOW_OK;
}

static void
test_label_class_init (TestLabelClass *klass)
{
  static GstStaticPadTemplate sink = GST_STATIC_PAD_TEMPLATE ("sink",
      GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);
  static GstStaticPadTemplate src = GST_STATIC_PAD_TEMPLATE ("src",
      GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

  gst_element_class_add_static_pad_template (GST_ELEMENT_CLASS (klass), &sink);
  gst_element_class_add_static_pad_template (GST_ELEMENT_CLASS (klass), &src);
  gst_element_class_set_static_metadata (GST_ELEMENT_CLASS (klass),
      "Label", "Filter", "Adds an object with an awkward label", "MLStream");
  klass->transform_ip = test_label_transform_ip;
}

static void
test_label_init (TestLabel *self)
{
}

/* ---- the tool's output ---------------------------------------------------- */

static GString *output;

static void
capture (const gchar *text)
{
  g_string_append (output, text);
}

static void
test_awkward_labels (void)
{
  gchar *argv[] = { "mlstream-dump", "videotestsrc num-buffers=2 ! "
      "video/x-raw,format=NV12,width=320,height=240,framerate=30/1 ! mlupload "
      "! mlstreammux width=320 height=240 ! testlabel ! appsink name=sink",
    NULL
  };
  GPrintFunc before;
  gchar **lines, *object;

  output = g_string_new (NULL);
  before = g_set_print_handler (capture);
  g_assert_cmpint (dump_main (2, argv), ==, 0);
  g_set_print_handler (before);

  object = g_strdup_printf ("\"objects\":[{\"class\":7,\"label\":%s,"
      "\"conf\":0.250,\"box\":[1.0,2.0,3.0,4.0],\"cls\":[{\"gie\":2,"
      "\"class\":5,\"label\":%s,\"conf\":0.500}]}]}", json, json);
  lines = g_strsplit (output->str, "\n", -1);
  g_assert_cmpuint (g_strv_length (lines), ==, 3);      /* the last: empty */
  for (guint i = 0; i < 2; i++) {
    g_test_message ("%s", lines[i]);
    g_assert_true (g_str_has_suffix (lines[i], object));
  }
  g_strfreev (lines);
  g_free (object);
  g_string_free (output, TRUE);
}

int
main (int argc, char **argv)
{
  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);
  gst_element_register (NULL, "testlabel", GST_RANK_NONE, test_label_get_type ());

  g_test_add_func ("/dump/awkward-labels", test_awkward_labels);
  return g_test_run ();
}
