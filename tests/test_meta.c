#include <CoreFoundation/CoreFoundation.h>
#include <gst/gst.h>
#include <mlstream/mlbatchmeta.h>
#include <mlstream/mlutil.h>

/* Build a buffer carrying a batch of nframes frames with nobj objects each.
 * In every frame, object 1 is a child of object 0. */
static GstBuffer *
make_batch (guint max_frames, guint nframes, guint nobj)
{
  GstBuffer *buf = gst_buffer_new ();
  MLBatchMeta *batch = ml_buffer_add_batch_meta (buf, max_frames);

  g_assert_nonnull (batch);
  for (guint i = 0; i < nframes; i++) {
    MLFrameMeta *f = ml_batch_meta_acquire_frame (batch);
    MLObjectMeta *first = NULL;

    f->source_id = 100 + i;
    f->pad_index = i;
    f->frame_num = 42 + i;
    f->pts = i * GST_SECOND;
    f->pipeline_width = 1280;
    f->pipeline_height = 720;
    g_assert_true (ml_batch_meta_add_frame (batch, f));

    for (guint j = 0; j < nobj; j++) {
      MLObjectMeta *o = ml_batch_meta_acquire_object (batch);
      o->class_id = (gint) j;
      o->confidence = 0.5f + 0.01f * j;
      o->rect = (MLRect) { j * 10.0f, j * 5.0f, 32.0f, 64.0f };
      ml_object_meta_set_label (o, "car");
      if (j == 1)
        o->parent = first;
      ml_frame_meta_add_object (f, o);
      if (j == 0)
        first = o;
    }
  }
  return buf;
}

static void
test_add_get (void)
{
  GstBuffer *buf = make_batch (8, 3, 4);
  MLBatchMeta *batch = ml_buffer_get_batch_meta (buf);

  g_assert_nonnull (batch);
  g_assert_cmpuint (batch->max_frames, ==, 8);
  g_assert_cmpuint (ml_batch_meta_get_num_frames (batch), ==, 3);

  for (guint i = 0; i < 3; i++) {
    MLFrameMeta *f = ml_batch_meta_get_frame (batch, i);
    g_assert_true (f->batch == batch);
    g_assert_cmpuint (f->batch_id, ==, i);
    g_assert_cmpuint (f->source_id, ==, 100 + i);
    g_assert_cmpuint (ml_frame_meta_get_num_objects (f), ==, 4);

    MLObjectMeta *o0 = ml_frame_meta_get_object (f, 0);
    MLObjectMeta *o1 = ml_frame_meta_get_object (f, 1);
    g_assert_true (o0->frame == f);
    g_assert_true (o1->parent == o0);
    g_assert_cmpstr (o0->label, ==, "car");
    g_assert_cmpuint (o0->object_id, ==, ML_UNTRACKED_OBJECT_ID);
  }

  g_assert_null (ml_batch_meta_get_frame (batch, 3));
  g_assert_true (ml_batch_meta_find_frame_by_batch_id (batch, 2) ==
      ml_batch_meta_get_frame (batch, 2));
  gst_buffer_unref (buf);
}

static void
test_batch_full (void)
{
  GstBuffer *buf = make_batch (2, 2, 0);
  MLBatchMeta *batch = ml_buffer_get_batch_meta (buf);
  MLFrameMeta *extra = ml_batch_meta_acquire_frame (batch);

  g_assert_false (ml_batch_meta_add_frame (batch, extra));
  ml_batch_meta_release_frame (extra);
  g_assert_cmpuint (ml_batch_meta_get_num_frames (batch), ==, 2);
  gst_buffer_unref (buf);
}

static void
test_remove (void)
{
  GstBuffer *buf = make_batch (8, 3, 3);
  MLBatchMeta *batch = ml_buffer_get_batch_meta (buf);
  MLFrameMeta *f0 = ml_batch_meta_get_frame (batch, 0);
  MLObjectMeta *parent = ml_frame_meta_get_object (f0, 0);

  /* Removing a parent clears the child's pointer, order is preserved. */
  ml_frame_meta_remove_object (f0, parent);
  g_assert_cmpuint (ml_frame_meta_get_num_objects (f0), ==, 2);
  g_assert_null (ml_frame_meta_get_object (f0, 0)->parent);
  g_assert_cmpint (ml_frame_meta_get_object (f0, 0)->class_id, ==, 1);

  ml_frame_meta_clear_objects (f0);
  g_assert_cmpuint (ml_frame_meta_get_num_objects (f0), ==, 0);

  /* Removing a frame keeps the others' batch_id (it is a memory index). */
  ml_batch_meta_remove_frame (batch, ml_batch_meta_get_frame (batch, 1));
  g_assert_cmpuint (ml_batch_meta_get_num_frames (batch), ==, 2);
  g_assert_cmpuint (ml_batch_meta_get_frame (batch, 1)->batch_id, ==, 2);
  g_assert_null (ml_batch_meta_find_frame_by_batch_id (batch, 1));
  gst_buffer_unref (buf);
}

static void
test_copy_is_deep (void)
{
  GstBuffer *src = make_batch (8, 2, 3);
  GstBuffer *dst = gst_buffer_copy (src);
  MLBatchMeta *sb = ml_buffer_get_batch_meta (src);
  MLBatchMeta *db = ml_buffer_get_batch_meta (dst);

  g_assert_nonnull (db);
  g_assert_true (sb != db);
  g_assert_cmpuint (db->max_frames, ==, 8);
  g_assert_cmpuint (ml_batch_meta_get_num_frames (db), ==, 2);

  for (guint i = 0; i < 2; i++) {
    MLFrameMeta *sf = ml_batch_meta_get_frame (sb, i);
    MLFrameMeta *df = ml_batch_meta_get_frame (db, i);
    g_assert_true (sf != df);
    g_assert_true (df->batch == db);
    g_assert_cmpuint (df->source_id, ==, sf->source_id);
    g_assert_cmpuint (df->batch_id, ==, sf->batch_id);
    g_assert_cmpuint (ml_frame_meta_get_num_objects (df), ==, 3);

    MLObjectMeta *d0 = ml_frame_meta_get_object (df, 0);
    MLObjectMeta *d1 = ml_frame_meta_get_object (df, 1);
    g_assert_true (d0 != ml_frame_meta_get_object (sf, 0));
    g_assert_true (d0->frame == df);
    g_assert_true (d1->parent == d0);   /* remapped to the copy */
    g_assert_cmpfloat (d1->rect.left, ==, 10.0f);
  }

  /* Mutating the copy must not touch the source. */
  ml_frame_meta_clear_objects (ml_batch_meta_get_frame (db, 0));
  g_assert_cmpuint (ml_frame_meta_get_num_objects (ml_batch_meta_get_frame (sb,
              0)), ==, 3);

  gst_buffer_unref (src);
  gst_buffer_unref (dst);
}

/* A label too long is cut between characters, not inside one. */
static void
test_long_label (void)
{
  GstBuffer *buf = make_batch (1, 1, 1);
  MLObjectMeta *o = ml_frame_meta_get_object (ml_batch_meta_get_frame
      (ml_buffer_get_batch_meta (buf), 0), 0);
  GString *s = g_string_new (NULL);

  while (s->len < 2 * ML_MAX_LABEL_SIZE)
    g_string_append (s, "é");           /* 2 bytes, the size is even */
  ml_object_meta_set_label (o, s->str);
  g_assert_true (g_utf8_validate (o->label, -1, NULL));
  g_assert_cmpuint (strlen (o->label), ==, ML_MAX_LABEL_SIZE - 2);
  g_string_free (s, TRUE);
  gst_buffer_unref (buf);
}

/* Classifications: per object and per frame, cleared by component, deep
 * copied with the buffer, gone when the struct comes back from the pool. */
/* One frame into another batch: objects, parents and classifications. */
static void
test_copy_frame (void)
{
  GstBuffer *a = make_batch (8, 2, 3), *b = gst_buffer_new ();
  MLBatchMeta *dst = ml_buffer_add_batch_meta (b, 1);
  MLFrameMeta *f = ml_batch_meta_get_frame (ml_buffer_get_batch_meta (a), 1);
  MLClassification c = { 7, 3, 0.5f, "red" };
  MLFrameMeta *copy;

  ml_object_meta_add_classification (ml_frame_meta_get_object (f, 2), &c);
  ml_frame_meta_add_classification (f, &c);
  copy = ml_batch_meta_copy_frame (dst, f);
  g_assert_true (copy == ml_batch_meta_get_frame (dst, 0));
  g_assert_true (copy->batch == dst);

  gst_buffer_unref (a);         /* the copy does not depend on it */
  g_assert_cmpuint (copy->source_id, ==, 101);
  g_assert_cmpint (copy->frame_num, ==, 43);
  g_assert_cmpuint (ml_frame_meta_get_num_objects (copy), ==, 3);
  g_assert_true (ml_frame_meta_get_object (copy, 1)->parent ==
      ml_frame_meta_get_object (copy, 0));
  g_assert_true (ml_frame_meta_get_object (copy, 2)->frame == copy);
  g_assert_cmpstr (ml_object_meta_get_classification
      (ml_frame_meta_get_object (copy, 2), 0)->label, ==, "red");
  g_assert_cmpuint (ml_frame_meta_get_num_classifications (copy), ==, 1);

  g_assert_null (ml_batch_meta_copy_frame (dst, copy));         /* full */
  g_assert_cmpuint (ml_batch_meta_get_num_frames (dst), ==, 1);
  gst_buffer_unref (b);
}

static void
test_classifications (void)
{
  GstBuffer *src = make_batch (2, 1, 2), *dst;
  MLFrameMeta *f = ml_batch_meta_get_frame (ml_buffer_get_batch_meta (src), 0);
  MLObjectMeta *o = ml_frame_meta_get_object (f, 0);
  MLClassification c = { 2, 7, 0.8f, "minivan" }, d = { 3, 1, 0.6f, "red" };

  ml_object_meta_add_classification (o, &c);
  ml_object_meta_add_classification (o, &d);
  ml_frame_meta_add_classification (f, &c);
  g_assert_cmpuint (ml_object_meta_get_num_classifications (o), ==, 2);
  g_assert_cmpstr (ml_object_meta_get_classification (o, 1)->label, ==,
      "red");
  g_assert_null (ml_object_meta_get_classification (o, 2));
  g_assert_cmpuint (ml_object_meta_get_num_classifications
      (ml_frame_meta_get_object (f, 1)), ==, 0);

  dst = gst_buffer_copy (src);
  ml_object_meta_clear_classifications (o, 2);  /* only component 2 */
  g_assert_cmpuint (ml_object_meta_get_num_classifications (o), ==, 1);
  g_assert_cmpstr (ml_object_meta_get_classification (o, 0)->label, ==,
      "red");
  {
    MLFrameMeta *df =
        ml_batch_meta_get_frame (ml_buffer_get_batch_meta (dst), 0);
    MLObjectMeta *dobj = ml_frame_meta_get_object (df, 0);
    g_assert_cmpuint (ml_object_meta_get_num_classifications (dobj), ==, 2);
    g_assert_cmpfloat (ml_object_meta_get_classification (dobj, 0)->confidence,
        ==, 0.8f);
    g_assert_cmpuint (ml_frame_meta_get_num_classifications (df), ==, 1);
    ml_frame_meta_clear_classifications (df, -1);
    g_assert_cmpuint (ml_frame_meta_get_num_classifications (f), ==, 1);
  }
  gst_buffer_unref (dst);
  gst_buffer_unref (src);

  /* recycled structs start empty */
  for (guint i = 0; i < 4; i++) {
    GstBuffer *b = make_batch (2, 2, 4);
    MLBatchMeta *bm = ml_buffer_get_batch_meta (b);
    for (guint k = 0; k < ml_batch_meta_get_num_frames (bm); k++) {
      MLFrameMeta *ff = ml_batch_meta_get_frame (bm, k);
      g_assert_cmpuint (ml_frame_meta_get_num_classifications (ff), ==, 0);
      ml_frame_meta_add_classification (ff, &c);
      for (guint j = 0; j < ml_frame_meta_get_num_objects (ff); j++) {
        MLObjectMeta *oo = ml_frame_meta_get_object (ff, j);
        g_assert_cmpuint (ml_object_meta_get_num_classifications (oo), ==, 0);
        ml_object_meta_add_classification (oo, &d);
      }
    }
    gst_buffer_unref (b);
  }
}

static void
test_values (void)
{
  GQuark text = g_quark_from_string ("text"), n = g_quark_from_string ("n");
  GQuark pic = g_quark_from_string ("pic");
  GstBuffer *src = make_batch (2, 1, 2), *dst;
  MLFrameMeta *f = ml_batch_meta_get_frame (ml_buffer_get_batch_meta (src), 0);
  MLObjectMeta *o = ml_frame_meta_get_object (f, 0);
  CFDataRef image = CFDataCreate (NULL, (const UInt8 *) "x", 1);
  MLValue v;

  g_assert_cmpint (CFGetRetainCount (image), ==, 1);
  g_assert_false (ml_object_meta_get_value (o, text, 0, &v));
  g_assert_cmpuint (ml_object_meta_get_num_values (o), ==, 0);
  g_assert_false (ml_object_meta_get_nth_value (o, 0, &v));

  /* the same name from two nodes: two values; again from one: replaced */
  ml_object_meta_set_text (o, text, 3, "30A", 0.5f);
  ml_object_meta_set_text (o, text, 5, "51B", 0.9f);
  ml_object_meta_set_text (o, text, 3, "30A-1", 0.6f);
  ml_object_meta_set_image (o, pic, 3, image);
  ml_object_meta_set_image (o, pic, 3, image);
  g_assert_cmpuint (ml_object_meta_get_num_values (o), ==, 3);
  g_assert_true (ml_object_meta_get_value (o, text, 0, &v));
  g_assert_cmpstr (v.text, ==, "51B");
  g_assert_true (ml_object_meta_get_value (o, text, ML_PORT_MASK (3), &v));
  g_assert_cmpstr (v.text, ==, "30A-1");
  g_assert_cmpfloat (v.score, ==, 0.6f);
  g_assert_false (ml_object_meta_get_value (o, text, ML_PORT_MASK (4), &v));
  /* from itself */
  g_assert_true (ml_object_meta_get_value (o, text, 0, &v));
  ml_object_meta_set_text (o, text, 5, v.text, v.score);
  g_assert_true (ml_object_meta_get_value (o, text, 0, &v));
  g_assert_cmpstr (v.text, ==, "51B");
  ml_frame_meta_set_number (f, n, 63, 7);
  ml_frame_meta_set_text (f, text, 0, NULL, 1.0f);

  ml_object_meta_mark (o, 0);
  ml_object_meta_mark (o, 63);
  ml_frame_meta_mark (f, 2);
  ml_frame_meta_set_ran (f, 4);

  /* a copy is its own */
  dst = gst_buffer_copy (src);
  g_assert_cmpint (CFGetRetainCount (image), ==, 3);
  ml_object_meta_set_text (o, text, 3, "changed", 1.0f);
  ml_frame_meta_set_number (f, n, 63, 8);
  gst_buffer_unref (src);
  g_assert_cmpint (CFGetRetainCount (image), ==, 2);
  f = ml_batch_meta_get_frame (ml_buffer_get_batch_meta (dst), 0);
  o = ml_frame_meta_get_object (f, 0);
  g_assert_true (ml_object_meta_get_value (o, text, ML_PORT_MASK (3), &v));
  g_assert_cmpstr (v.text, ==, "30A-1");
  g_assert_true (ml_object_meta_get_nth_value (o, 2, &v));
  g_assert_cmpint (v.type, ==, ML_VALUE_IMAGE);
  g_assert_true (v.image == image);
  g_assert_true (ml_frame_meta_get_value (f, n, 0, &v));
  g_assert_cmpfloat (v.number, ==, 7);
  g_assert_true (ml_frame_meta_get_value (f, text, 0, &v));
  g_assert_cmpstr (v.text, ==, "");
  g_assert_cmpuint (ml_frame_meta_get_num_values (f), ==, 2);
  g_assert_true (ml_object_meta_has_mark (o, ML_PORT_MASK (63)));
  g_assert_false (ml_object_meta_has_mark (o, ML_PORT_MASK (62)));
  g_assert_cmpuint (ml_object_meta_get_marks (o), ==,
      ML_PORT_MASK (0) | ML_PORT_MASK (63));
  g_assert_true (ml_frame_meta_has_mark (f, ML_PORT_MASK (2) | 1));
  g_assert_cmpuint (ml_frame_meta_get_marks (f), ==, ML_PORT_MASK (2));
  g_assert_true (ml_frame_meta_has_ran (f, ML_PORT_MASK (4)));
  g_assert_false (ml_frame_meta_has_ran (f, ML_PORT_MASK (2)));

  /* idle structs hold no image, and start again without anything */
  gst_buffer_unref (dst);
  g_assert_cmpint (CFGetRetainCount (image), ==, 1);
  CFRelease (image);
  for (guint i = 0; i < 2; i++) {
    GstBuffer *b = make_batch (2, 2, 4);
    for (guint k = 0; k < 2; k++) {
      f = ml_batch_meta_get_frame (ml_buffer_get_batch_meta (b), k);
      g_assert_cmpuint (ml_frame_meta_get_num_values (f), ==, 0);
      g_assert_cmpuint (ml_frame_meta_get_marks (f), ==, 0);
      g_assert_false (ml_frame_meta_has_ran (f, G_MAXUINT64));
      ml_frame_meta_set_number (f, n, 0, 1);
      ml_frame_meta_mark (f, 1);
      ml_frame_meta_set_ran (f, 1);
      for (guint j = 0; j < 4; j++) {
        o = ml_frame_meta_get_object (f, j);
        g_assert_cmpuint (ml_object_meta_get_num_values (o), ==, 0);
        g_assert_cmpuint (ml_object_meta_get_marks (o), ==, 0);
        ml_object_meta_set_text (o, text, 0, "old", 1);
        ml_object_meta_mark (o, 1);
      }
    }
    gst_buffer_unref (b);
  }
}

static void
test_pool_reuse (void)
{
  guint ff0, fo0, ff1, fo1, ff2, fo2;
  GstBuffer *buf;

  /* Warm up so the pool has something in it. */
  gst_buffer_unref (make_batch (8, 4, 10));
  ml_meta_pool_get_stats (&ff0, &fo0);
  g_assert_cmpuint (ff0, >=, 4);
  g_assert_cmpuint (fo0, >=, 40);

  /* Acquiring takes from the pool... */
  buf = make_batch (8, 4, 10);
  ml_meta_pool_get_stats (&ff1, &fo1);
  g_assert_cmpuint (ff1, ==, ff0 - 4);
  g_assert_cmpuint (fo1, ==, fo0 - 40);

  /* ...and freeing the buffer returns everything. */
  gst_buffer_unref (buf);
  ml_meta_pool_get_stats (&ff2, &fo2);
  g_assert_cmpuint (ff2, ==, ff0);
  g_assert_cmpuint (fo2, ==, fo0);
}

#define N_THREADS 8
#define N_ITERS 2000

static gpointer
stress_thread (gpointer data)
{
  (void) data;
  for (guint i = 0; i < N_ITERS; i++) {
    GstBuffer *buf = make_batch (8, 1 + i % 8, i % 20);
    if (i % 3 == 0) {
      GstBuffer *copy = gst_buffer_copy (buf);
      gst_buffer_unref (copy);
    }
    gst_buffer_unref (buf);
  }
  return NULL;
}

static void
test_threads (void)
{
  GThread *threads[N_THREADS];
  guint ff, fo;

  for (guint i = 0; i < N_THREADS; i++)
    threads[i] = g_thread_new ("stress", stress_thread, NULL);
  for (guint i = 0; i < N_THREADS; i++)
    g_thread_join (threads[i]);

  ml_meta_pool_get_stats (&ff, &fo);
  g_assert_cmpuint (ff, <=, 256);
  g_assert_cmpuint (fo, <=, 8192);
}

/* Addresses as cameras have them: the password must go, the rest stay. */
static void
test_hide_passwords (void)
{
  static const struct
  {
    const gchar *text, *shown;
  } t[] = {
    {"rtsp://admin:secret@10.0.0.5:554/ch1", "rtsp://admin:***@10.0.0.5:554/ch1"},
    {"rtsp://admin:12345@10.0.0.5/ch1", "rtsp://admin:***@10.0.0.5/ch1"},
    {"rtsp://admin:s%40cret@10.0.0.5/ch@1", "rtsp://admin:***@10.0.0.5/ch@1"},
    {"rtsp://:secret@10.0.0.5/ch1", "rtsp://:***@10.0.0.5/ch1"},
    {"rtsp://admin:my \"secret@10.0.0.5", "rtsp://admin:***@10.0.0.5"},
    {"rtsp://admin:\xff\xfe@10.0.0.5/ch1", "rtsp://admin:***@10.0.0.5/ch1"},
    /* written without the escapes: not valid, but not to be shown either */
    {"rtsp://admin:s@cret@10.0.0.5/ch1", "rtsp://admin:***@10.0.0.5/ch1"},
    {"rtsp://admin:sec/ret@10.0.0.5/ch1", "rtsp://admin:***@10.0.0.5/ch1"},
    {"rtsp://admin:sec?ret@10.0.0.5/ch1", "rtsp://admin:***@10.0.0.5/ch1"},
    /* in the path or the query */
    {"rtsp://10.0.0.5:554/user=admin&password=secret&channel=1&stream=0.sdp",
        "rtsp://10.0.0.5:554/user=admin&password=***&channel=1&stream=0.sdp"},
    {"rtsp://10.0.0.5/user=admin_password=secret_channel=1_stream=0.sdp?real",
        "rtsp://10.0.0.5/user=admin_password=***_channel=1_stream=0.sdp?real"},
    {"rtsp://10.0.0.5/live?channel=1&authbasic=YWRtaW46/2VjcmV0==",
        "rtsp://10.0.0.5/live?channel=1&authbasic=***"},
    {"http://10.0.0.5/live.m3u8?Token=secret&x=1",
        "http://10.0.0.5/live.m3u8?Token=***&x=1"},
    /* text around it, several of them */
    {"Connecting to rtsp://admin:secret@10.0.0.5/ch1",
        "Connecting to rtsp://admin:***@10.0.0.5/ch1"},
    {"a uri=\"rtsp://a:secret@h/1\" ! b uri=\"rtsp://b:secret@h:554/2\" ! c",
        "a uri=\"rtsp://a:***@h/1\" ! b uri=\"rtsp://b:***@h:554/2\" ! c"},
    /* nothing to hide */
    {"rtsp://10.0.0.5:554/ch1", NULL}, {"rtsp://10.0.0.5:554/ch@1", NULL},
    {"rtsp://admin@10.0.0.5/ch1", NULL}, {"rtsp://[fe80::1]:554/ch@1", NULL},
    {"rtsp://10.0.0.5/user=admin&password=&channel=1", NULL},
    {"file:///videos/a@b:c.mp4", NULL}, {"/videos/pass=1/a.mp4 b:c@d", NULL},
    {"", NULL},
  };

  for (guint i = 0; i < G_N_ELEMENTS (t); i++) {
    gchar *s = ml_hide_passwords (t[i].text);
    g_assert_cmpstr (s, ==, t[i].shown ? t[i].shown : t[i].text);
    g_free (s);
  }
  g_assert_null (ml_hide_passwords (NULL));
}

int
main (int argc, char **argv)
{
  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);

  g_test_add_func ("/util/hide-passwords", test_hide_passwords);
  g_test_add_func ("/meta/add-get", test_add_get);
  g_test_add_func ("/meta/batch-full", test_batch_full);
  g_test_add_func ("/meta/remove", test_remove);
  g_test_add_func ("/meta/copy-is-deep", test_copy_is_deep);
  g_test_add_func ("/meta/copy-frame", test_copy_frame);
  g_test_add_func ("/meta/pool-reuse", test_pool_reuse);
  g_test_add_func ("/meta/long-label", test_long_label);
  g_test_add_func ("/meta/classifications", test_classifications);
  g_test_add_func ("/meta/values", test_values);
  g_test_add_func ("/meta/threads", test_threads);

  return g_test_run ();
}
