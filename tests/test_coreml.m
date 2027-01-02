/*
 * Core ML backend with a real, tiny model that is part of this file: what it
 * says about the model, and predictions from many threads at once.
 */
#import <CoreML/CoreML.h>
#include <glib/gstdio.h>
#include <gst/gst.h>
#include <mlstream/mlinferbackend.h>
#import <objc/runtime.h>

#define SIZE 32
#define THREADS 8
#define ROUNDS 40

/* 32x32 BGR image "image" -> its mean colour "mean" [3, 1, 1]; user metadata
 * names = {0: 'blue', 1: 'green', 2: 'red'}. Made with coremltools:
 * NeuralNetworkBuilder, one add_pooling (..., is_global=True). */
static const guint8 mean_model[] = {
  0x08, 0x01, 0x12, 0x58, 0x0a, 0x11, 0x0a, 0x05, 0x69, 0x6d, 0x61, 0x67,
  0x65, 0x1a, 0x08, 0x22, 0x06, 0x08, 0x20, 0x10, 0x20, 0x18, 0x1e, 0x52,
  0x13, 0x0a, 0x04, 0x6d, 0x65, 0x61, 0x6e, 0x1a, 0x0b, 0x2a, 0x09, 0x0a,
  0x03, 0x03, 0x01, 0x01, 0x10, 0xc0, 0x80, 0x04, 0xa2, 0x06, 0x2d, 0xa2,
  0x06, 0x2a, 0x0a, 0x05, 0x6e, 0x61, 0x6d, 0x65, 0x73, 0x12, 0x21, 0x7b,
  0x30, 0x3a, 0x20, 0x27, 0x62, 0x6c, 0x75, 0x65, 0x27, 0x2c, 0x20, 0x31,
  0x3a, 0x20, 0x27, 0x67, 0x72, 0x65, 0x65, 0x6e, 0x27, 0x2c, 0x20, 0x32,
  0x3a, 0x20, 0x27, 0x72, 0x65, 0x64, 0x27, 0x7d, 0xa2, 0x1f, 0x32, 0x0a,
  0x30, 0x0a, 0x04, 0x70, 0x6f, 0x6f, 0x6c, 0x12, 0x05, 0x69, 0x6d, 0x61,
  0x67, 0x65, 0x1a, 0x04, 0x6d, 0x65, 0x61, 0x6e, 0xc2, 0x07, 0x1a, 0x08,
  0x01, 0x52, 0x02, 0x20, 0x20, 0xa2, 0x01, 0x02, 0x01, 0x01, 0xf2, 0x01,
  0x06, 0x0a, 0x04, 0x52, 0x00, 0x52, 0x00, 0x90, 0x03, 0x01, 0xe0, 0x03,
  0x01
};

static gchar *model_path;

static MLInferBackend *
load (void)
{
  GKeyFile *kf = g_key_file_new ();
  GError *err = NULL;
  MLInferBackend *b = ml_infer_backend_new ("coreml", &err);

  g_assert_no_error (err);
  g_key_file_set_string (kf, "model", "compute-units", "cpu");
  ml_infer_backend_load (b, model_path, kf, &err);
  g_assert_no_error (err);
  g_key_file_unref (kf);
  return b;
}

static CVPixelBufferRef
make_image (guint8 blue, guint8 green, guint8 red)
{
  NSDictionary *attrs = @{(id) kCVPixelBufferIOSurfacePropertiesKey: @{}};
  CVPixelBufferRef pb = NULL;

  g_assert_cmpint (CVPixelBufferCreate (NULL, SIZE, SIZE,
          kCVPixelFormatType_32BGRA, (__bridge CFDictionaryRef) attrs, &pb),
      ==, kCVReturnSuccess);
  CVPixelBufferLockBaseAddress (pb, 0);
  for (guint y = 0; y < SIZE; y++) {
    guint8 *row = (guint8 *) CVPixelBufferGetBaseAddress (pb) +
        y * CVPixelBufferGetBytesPerRow (pb);
    for (guint x = 0; x < SIZE; x++) {
      row[4 * x] = blue;
      row[4 * x + 1] = green;
      row[4 * x + 2] = red;
      row[4 * x + 3] = 255;
    }
  }
  CVPixelBufferUnlockBaseAddress (pb, 0);
  return pb;
}

static void
test_load (void)
{
  MLInferBackend *b = load ();
  MLInferInputInfo info;
  const gchar *const *labels;

  ml_infer_backend_get_input_info (b, &info);
  g_assert_cmpuint (info.width, ==, SIZE);
  g_assert_cmpuint (info.height, ==, SIZE);
  labels = ml_infer_backend_get_labels (b);
  g_assert_cmpuint (g_strv_length ((gchar **) labels), ==, 3);
  g_assert_cmpstr (labels[0], ==, "blue");
  g_assert_cmpstr (labels[2], ==, "red");
  g_object_unref (b);
}

/* ---- kept models ---------------------------------------------------------- */

static gchar *cache_dir;

/* "mean-...-....mlmodelc" in the cache, and how many there are. */
static gchar *
kept_model (guint *n)
{
  gchar *folder = g_build_filename (cache_dir, "models", NULL), *out = NULL;
  GDir *dir = g_dir_open (folder, 0, NULL);
  const gchar *name;

  *n = 0;
  while (dir && (name = g_dir_read_name (dir)))
    if (g_str_has_suffix (name, ".mlmodelc")) {
      (*n)++;
      g_free (out);
      out = g_build_filename (folder, name, NULL);
    }
  g_clear_pointer (&dir, g_dir_close);
  g_free (folder);
  return out;
}

static guint64
made_at (const gchar *path)
{
  GStatBuf st;

  g_assert_cmpint (g_stat (path, &st), ==, 0);
  return st.st_ino;
}

static void
test_kept (void)
{
  gchar *first, *now, *weights, *left;
  guint n;
  guint64 id;

  g_object_unref (load ());
  first = kept_model (&n);
  g_assert_cmpuint (n, ==, 1);
  id = made_at (first);

  /* again: the same one */
  g_object_unref (load ());
  now = kept_model (&n);
  g_assert_cmpuint (n, ==, 1);
  g_assert_cmpuint (made_at (now), ==, id);
  g_free (now);

  /* damaged: made new */
  weights = g_build_filename (first, "coremldata.bin", NULL);
  g_assert_true (g_file_test (weights, G_FILE_TEST_EXISTS));
  g_assert_true (g_file_set_contents (weights, "x", 1, NULL));
  g_object_unref (load ());
  now = kept_model (&n);
  g_assert_cmpuint (n, ==, 1);
  g_assert_cmpstr (now, ==, first);
  g_assert_cmpuint (made_at (now), !=, id);
  g_free (now);

  /* the model changes: the old one goes, and so does what was left half done
   * long ago */
  left = g_strdup_printf ("%s/models/x.1.part", cache_dir);
  g_assert_true (g_file_set_contents (left, "", 0, NULL));
  [[NSFileManager defaultManager] setAttributes:@{NSFileModificationDate:
        [NSDate dateWithTimeIntervalSinceNow:-3 * 24 * 3600]}
                                   ofItemAtPath:@(left) error:nil];
  g_assert_true (g_file_set_contents (model_path, (const gchar *) mean_model,
          sizeof (mean_model), NULL));
  g_object_unref (load ());
  now = kept_model (&n);
  g_assert_cmpuint (n, ==, 1);
  g_assert_cmpstr (now, !=, first);
  g_assert_false (g_file_test (left, G_FILE_TEST_EXISTS));
  g_free (now);
  g_free (left);
  g_free (weights);
  g_free (first);
}

/* No place to keep it: a temporary one, which goes again. */
static void
test_not_kept (void)
{
  gchar *file = g_build_filename (cache_dir, "file", NULL);

  g_assert_true (g_file_set_contents (file, "", 0, NULL));
  g_setenv ("MLSTREAM_CACHE_DIR", file, TRUE);
  g_object_unref (load ());
  g_setenv ("MLSTREAM_CACHE_DIR", cache_dir, TRUE);
  g_free (file);
}

/* ---- threads -------------------------------------------------------------- */

/* Around every -[MLModel predictionsFromBatch:error:]: which thread is using
 * which instance. */
static GMutex users_lock;
static GHashTable *users;       /* MLModel * -> GThread * */
static GHashTable *instances;   /* all that were used */
static guint overlaps;
static IMP real_predict;

static id
watched_predict (id self, SEL cmd, id batch, NSError **e)
{
  gpointer key = (__bridge gpointer) self, me = g_thread_self (), user;
  id result;

  g_mutex_lock (&users_lock);
  g_hash_table_add (instances, key);
  user = g_hash_table_lookup (users, key);
  if (!user)
    g_hash_table_insert (users, key, me);
  else if (user != me)
    overlaps++;
  g_mutex_unlock (&users_lock);

  g_usleep (500);
  result = ((id (*) (id, SEL, id, NSError **)) real_predict) (self, cmd,
      batch, e);

  g_mutex_lock (&users_lock);
  if (!user)
    g_hash_table_remove (users, key);
  g_mutex_unlock (&users_lock);
  return result;
}

static void
watch_predictions (void)
{
  NSURL *url = [MLModel compileModelAtURL:
      [NSURL fileURLWithPath:@(model_path)] error:nil];
  MLModel *model = [MLModel modelWithContentsOfURL:url error:nil];
  Method m;

  g_assert_true (model != nil);
  m = class_getInstanceMethod (object_getClass (model),
      @selector (predictionsFromBatch:error:));
  g_assert_true (m != NULL);
  users = g_hash_table_new (NULL, NULL);
  instances = g_hash_table_new (NULL, NULL);
  real_predict = method_setImplementation (m, (IMP) watched_predict);
  [[NSFileManager defaultManager] removeItemAtURL:url error:nil];
}

typedef struct {
  gdouble bgr[3];
  guint n_tensors;
} Mean;

static void
on_output (guint index, const MLTensor *t, guint n, gpointer user_data)
{
  Mean *mean = user_data;

  g_assert_cmpuint (index, ==, 0);
  mean->n_tensors = n;
  g_assert_cmpuint (t[0].ndims, >=, 1);
  g_assert_cmpint (t[0].shape[0], ==, 3);
  for (guint k = 0; k < 3; k++) {
    gsize at = k * t[0].strides[0];
    mean->bgr[k] = t[0].dtype == ML_TENSOR_FLOAT64 ?
        ((const gdouble *) t[0].data)[at] : ((const gfloat *) t[0].data)[at];
  }
}

/* As mlinfer does it with a batch of 8 frames. Apple: "Use an MLModel
 * instance on one thread or one dispatch queue at a time." */
static void
test_threads (void)
{
  MLInferBackend *b = load ();

  watch_predictions ();
  dispatch_apply (THREADS, dispatch_get_global_queue (QOS_CLASS_USER_INITIATED,
          0), ^(size_t i) {
    guint8 v = (guint8) (20 * i + 10);
    CVPixelBufferRef image = make_image (v, v + 40, v + 80);

    for (guint k = 0; k < ROUNDS; k++) {
      GError *err = NULL;
      Mean mean = { { 0 } };

      ml_infer_backend_predict (b, &image, 1, on_output, &mean, &err);
      g_assert_no_error (err);
      g_assert_cmpuint (mean.n_tensors, ==, 1);
      /* its own image, not another thread's */
      g_assert_cmpfloat_with_epsilon (mean.bgr[0], v, 0.5);
      g_assert_cmpfloat_with_epsilon (mean.bgr[1], v + 40, 0.5);
      g_assert_cmpfloat_with_epsilon (mean.bgr[2], v + 80, 0.5);
    }
    CVPixelBufferRelease (image);
  });
  g_test_message ("%u instances, %u predictions on one that another thread "
      "was using", g_hash_table_size (instances), overlaps);
  g_assert_cmpuint (g_hash_table_size (instances), >, 1);
  g_assert_cmpuint (g_hash_table_size (instances), <=, 4);
  g_assert_cmpuint (overlaps, ==, 0);
  g_object_unref (b);
}

int
main (int argc, char **argv)
{
  GstElement *e;
  gchar *dir;
  int ret;

  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);

  e = gst_element_factory_make ("mlinfer", NULL);       /* registers it */
  g_assert_nonnull (e);
  gst_object_unref (e);

  dir = g_dir_make_tmp ("coreml-test-XXXXXX", NULL);
  model_path = g_build_filename (dir, "mean.mlmodel", NULL);
  g_assert_true (g_file_set_contents (model_path, (const gchar *) mean_model,
          sizeof (mean_model), NULL));

  cache_dir = g_build_filename (dir, "cache", NULL);
  g_setenv ("MLSTREAM_CACHE_DIR", cache_dir, TRUE);

  g_test_add_func ("/coreml/load", test_load);
  g_test_add_func ("/coreml/kept", test_kept);
  g_test_add_func ("/coreml/not-kept", test_not_kept);
  g_test_add_func ("/coreml/threads", test_threads);
  ret = g_test_run ();

  [[NSFileManager defaultManager] removeItemAtPath:@(dir) error:nil];
  g_free (model_path);
  g_free (cache_dir);
  g_free (dir);
  return ret;
}
