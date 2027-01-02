#include "mlstream/mlbatchmeta.h"

#include <CoreFoundation/CoreFoundation.h>
#include <string.h>

GST_DEBUG_CATEGORY_STATIC (ml_meta_debug);
#define GST_CAT_DEFAULT ml_meta_debug

/* Classifications live in _reserved[0] (GArray of MLClassification,
 * created on first use, kept with the struct in the pool): the public
 * struct sizes do not change. */
#define CLS_OBJ(o) (*(GArray **) &(o)->_reserved[0])
#define CLS_FRAME(f) (*(GArray **) &(f)->_reserved[0])
/* Named values (GArray of MLValue, like the classifications), marks, and the
 * models that looked at the frame. */
#define VAL_OBJ(o) (*(GArray **) &(o)->_reserved[1])
#define VAL_FRAME(f) (*(GArray **) &(f)->_reserved[1])
#define MARKS_OBJ(o) (*(guint64 *) &(o)->_reserved[2])
#define MARKS_FRAME(f) (*(guint64 *) &(f)->_reserved[2])
#define RAN_FRAME(f) (*(guint64 *) &(f)->_reserved[3])
/* width << 32 | height; 0: pipeline_width and pipeline_height */
#define PICTURE_FRAME(f) (*(guint64 *) &(f)->_reserved[4])
/* video time + 1 (0: unknown), and wall time */
#define VIDEO_FRAME(f) (*(guint64 *) &(f)->_reserved[5])
#define WALL_FRAME(f) (*(gint64 *) &(f)->_reserved[6])
G_STATIC_ASSERT (sizeof (gpointer) == sizeof (guint64));

/* Bound on idle structs kept around; excess is freed. */
#define POOL_MAX_FREE_FRAMES 256
#define POOL_MAX_FREE_OBJECTS 8192

/* ------------------------------------------------------------------------ */
/* Global pool                                                              */
/* ------------------------------------------------------------------------ */

typedef struct {
  GMutex lock;
  GPtrArray *free_frames;
  GPtrArray *free_objects;
} MLMetaPool;

static MLMetaPool *
pool_get (void)
{
  static gsize initialized = 0;
  static MLMetaPool pool;

  if (g_once_init_enter (&initialized)) {
    g_mutex_init (&pool.lock);
    pool.free_frames = g_ptr_array_new ();
    pool.free_objects = g_ptr_array_new ();
    GST_DEBUG_CATEGORY_INIT (ml_meta_debug, "mlbatchmeta", 0,
        "MLStream batch metadata");
    g_once_init_leave (&initialized, 1);
  }
  return &pool;
}

static MLObjectMeta *
pool_take_object (void)
{
  MLMetaPool *pool = pool_get ();
  MLObjectMeta *obj = NULL;

  g_mutex_lock (&pool->lock);
  if (pool->free_objects->len > 0)
    obj = g_ptr_array_steal_index_fast (pool->free_objects,
        pool->free_objects->len - 1);
  g_mutex_unlock (&pool->lock);

  if (obj) {
    GArray *cls = CLS_OBJ (obj), *val = VAL_OBJ (obj);
    memset (obj, 0, sizeof (*obj));
    if (cls)
      g_array_set_size (cls, 0);
    CLS_OBJ (obj) = cls;
    VAL_OBJ (obj) = val;
  } else {
    obj = g_new0 (MLObjectMeta, 1);
  }

  obj->class_id = -1;
  obj->unique_component_id = -1;
  obj->object_id = ML_UNTRACKED_OBJECT_ID;
  return obj;
}

static void
pool_give_object (MLObjectMeta *obj)
{
  MLMetaPool *pool = pool_get ();
  gboolean keep;

  /* now, not on reuse: an idle struct must not hold an image */
  if (VAL_OBJ (obj))
    g_array_set_size (VAL_OBJ (obj), 0);

  g_mutex_lock (&pool->lock);
  keep = pool->free_objects->len < POOL_MAX_FREE_OBJECTS;
  if (keep)
    g_ptr_array_add (pool->free_objects, obj);
  g_mutex_unlock (&pool->lock);

  if (!keep) {
    if (CLS_OBJ (obj))
      g_array_unref (CLS_OBJ (obj));
    if (VAL_OBJ (obj))
      g_array_unref (VAL_OBJ (obj));
    g_free (obj);
  }
}

static MLFrameMeta *
pool_take_frame (void)
{
  MLMetaPool *pool = pool_get ();
  MLFrameMeta *frame = NULL;
  GPtrArray *objects;

  g_mutex_lock (&pool->lock);
  if (pool->free_frames->len > 0)
    frame = g_ptr_array_steal_index_fast (pool->free_frames,
        pool->free_frames->len - 1);
  g_mutex_unlock (&pool->lock);

  if (frame) {
    GArray *cls = CLS_FRAME (frame), *val = VAL_FRAME (frame);
    objects = frame->_objects;
    memset (frame, 0, sizeof (*frame));
    frame->_objects = objects;
    if (cls)
      g_array_set_size (cls, 0);
    CLS_FRAME (frame) = cls;
    VAL_FRAME (frame) = val;
  } else {
    frame = g_new0 (MLFrameMeta, 1);
    frame->_objects = g_ptr_array_new ();
  }

  frame->batch_id = ML_INVALID_BATCH_ID;
  frame->pts = GST_CLOCK_TIME_NONE;
  return frame;
}

static void
pool_give_frame (MLFrameMeta *frame)
{
  MLMetaPool *pool = pool_get ();
  gboolean keep;

  /* Objects go back first. */
  for (guint i = 0; i < frame->_objects->len; i++)
    pool_give_object (g_ptr_array_index (frame->_objects, i));
  g_ptr_array_set_size (frame->_objects, 0);
  if (VAL_FRAME (frame))
    g_array_set_size (VAL_FRAME (frame), 0);

  g_mutex_lock (&pool->lock);
  keep = pool->free_frames->len < POOL_MAX_FREE_FRAMES;
  if (keep)
    g_ptr_array_add (pool->free_frames, frame);
  g_mutex_unlock (&pool->lock);

  if (!keep) {
    g_ptr_array_free (frame->_objects, TRUE);
    if (CLS_FRAME (frame))
      g_array_unref (CLS_FRAME (frame));
    if (VAL_FRAME (frame))
      g_array_unref (VAL_FRAME (frame));
    g_free (frame);
  }
}

void
ml_meta_pool_get_stats (guint *free_frames, guint *free_objects)
{
  MLMetaPool *pool = pool_get ();

  g_mutex_lock (&pool->lock);
  if (free_frames)
    *free_frames = pool->free_frames->len;
  if (free_objects)
    *free_objects = pool->free_objects->len;
  g_mutex_unlock (&pool->lock);
}

void
ml_meta_abi_sizes (gsize *batch, gsize *frame, gsize *object)
{
  if (batch)
    *batch = sizeof (MLBatchMeta);
  if (frame)
    *frame = sizeof (MLFrameMeta);
  if (object)
    *object = sizeof (MLObjectMeta);
}

/* ------------------------------------------------------------------------ */
/* GstMeta implementation                                                   */
/* ------------------------------------------------------------------------ */

static void copy_batch_contents (const MLBatchMeta *src, MLBatchMeta *dst);

static gboolean
batch_meta_init (GstMeta *meta, gpointer params, GstBuffer *buffer)
{
  MLBatchMeta *batch = (MLBatchMeta *) meta;

  (void) buffer;
  batch->max_frames = params ? *(guint *) params : ML_MAX_BATCH_SIZE;
  batch->_frames = g_ptr_array_sized_new (batch->max_frames);
  return TRUE;
}

static void
batch_meta_free (GstMeta *meta, GstBuffer *buffer)
{
  MLBatchMeta *batch = (MLBatchMeta *) meta;

  (void) buffer;
  for (guint i = 0; i < batch->_frames->len; i++)
    pool_give_frame (g_ptr_array_index (batch->_frames, i));
  g_ptr_array_free (batch->_frames, TRUE);
  batch->_frames = NULL;
}

static gboolean
batch_meta_transform (GstBuffer *dest, GstMeta *meta, GstBuffer *src,
    GQuark type, gpointer data)
{
  MLBatchMeta *smeta = (MLBatchMeta *) meta;
  MLBatchMeta *dmeta;

  (void) src;
  (void) data;

  if (!GST_META_TRANSFORM_IS_COPY (type))
    return FALSE;               /* scale etc.: meta is not carried over */

  dmeta = ml_buffer_get_batch_meta (dest);
  if (dmeta) {
    /* Destination already has a batch (copy_into an existing buffer):
     * replace its contents. */
    while (dmeta->_frames->len > 0)
      ml_batch_meta_remove_frame (dmeta,
          g_ptr_array_index (dmeta->_frames, dmeta->_frames->len - 1));
  } else {
    dmeta = ml_buffer_add_batch_meta (dest, smeta->max_frames);
    if (!dmeta)
      return FALSE;
  }

  copy_batch_contents (smeta, dmeta);
  return TRUE;
}

GType
ml_batch_meta_api_get_type (void)
{
  static gsize type = 0;
  static const gchar *tags[] = { NULL };

  if (g_once_init_enter (&type)) {
    GType t = gst_meta_api_type_register ("MLBatchMetaAPI", tags);
    g_once_init_leave (&type, t);
  }
  return (GType) type;
}

const GstMetaInfo *
ml_batch_meta_get_info (void)
{
  static const GstMetaInfo *info = NULL;

  if (g_once_init_enter ((gsize *) &info)) {
    const GstMetaInfo *mi = gst_meta_register (ML_BATCH_META_API_TYPE,
        "MLBatchMeta", sizeof (MLBatchMeta),
        batch_meta_init, batch_meta_free, batch_meta_transform);
    g_once_init_leave ((gsize *) &info, (gsize) mi);
  }
  return info;
}

/* ------------------------------------------------------------------------ */
/* Public API                                                               */
/* ------------------------------------------------------------------------ */

MLBatchMeta *
ml_buffer_add_batch_meta (GstBuffer *buffer, guint max_frames)
{
  g_return_val_if_fail (GST_IS_BUFFER (buffer), NULL);
  g_return_val_if_fail (max_frames >= 1 && max_frames <= ML_MAX_BATCH_SIZE,
      NULL);
  g_return_val_if_fail (ml_buffer_get_batch_meta (buffer) == NULL, NULL);

  pool_get ();                  /* make sure debug category exists */
  return (MLBatchMeta *) gst_buffer_add_meta (buffer, ML_BATCH_META_INFO,
      &max_frames);
}

MLBatchMeta *
ml_buffer_get_batch_meta (GstBuffer *buffer)
{
  g_return_val_if_fail (GST_IS_BUFFER (buffer), NULL);
  return (MLBatchMeta *) gst_buffer_get_meta (buffer, ML_BATCH_META_API_TYPE);
}

MLFrameMeta *
ml_batch_meta_acquire_frame (MLBatchMeta *batch)
{
  MLFrameMeta *frame;

  g_return_val_if_fail (batch != NULL, NULL);
  frame = pool_take_frame ();
  frame->batch = batch;
  return frame;
}

gboolean
ml_batch_meta_add_frame (MLBatchMeta *batch, MLFrameMeta *frame)
{
  g_return_val_if_fail (batch != NULL, FALSE);
  g_return_val_if_fail (frame != NULL, FALSE);

  if (batch->_frames->len >= batch->max_frames) {
    GST_WARNING ("batch full (%u frames)", batch->max_frames);
    return FALSE;
  }

  frame->batch = batch;
  if (frame->batch_id == ML_INVALID_BATCH_ID)
    frame->batch_id = batch->_frames->len;
  g_ptr_array_add (batch->_frames, frame);
  return TRUE;
}

void
ml_batch_meta_remove_frame (MLBatchMeta *batch, MLFrameMeta *frame)
{
  g_return_if_fail (batch != NULL);
  g_return_if_fail (frame != NULL);

  /* batch_id of remaining frames is NOT changed: it is the memory index. */
  if (!g_ptr_array_remove (batch->_frames, frame)) {
    GST_WARNING ("frame %p not in batch %p", frame, batch);
    return;
  }
  pool_give_frame (frame);
}

void
ml_batch_meta_release_frame (MLFrameMeta *frame)
{
  g_return_if_fail (frame != NULL);
  pool_give_frame (frame);
}

guint
ml_batch_meta_get_num_frames (const MLBatchMeta *batch)
{
  g_return_val_if_fail (batch != NULL, 0);
  return batch->_frames->len;
}

MLFrameMeta *
ml_batch_meta_get_frame (const MLBatchMeta *batch, guint index)
{
  g_return_val_if_fail (batch != NULL, NULL);
  if (index >= batch->_frames->len)
    return NULL;
  return g_ptr_array_index (batch->_frames, index);
}

MLFrameMeta *
ml_batch_meta_find_frame_by_batch_id (const MLBatchMeta *batch, guint batch_id)
{
  g_return_val_if_fail (batch != NULL, NULL);
  for (guint i = 0; i < batch->_frames->len; i++) {
    MLFrameMeta *f = g_ptr_array_index (batch->_frames, i);
    if (f->batch_id == batch_id)
      return f;
  }
  return NULL;
}

MLObjectMeta *
ml_batch_meta_acquire_object (MLBatchMeta *batch)
{
  g_return_val_if_fail (batch != NULL, NULL);
  return pool_take_object ();
}

void
ml_batch_meta_release_object (MLObjectMeta *object)
{
  g_return_if_fail (object != NULL);
  pool_give_object (object);
}

void
ml_frame_meta_add_object (MLFrameMeta *frame, MLObjectMeta *object)
{
  g_return_if_fail (frame != NULL);
  g_return_if_fail (object != NULL);

  object->frame = frame;
  g_ptr_array_add (frame->_objects, object);
}

void
ml_frame_meta_remove_object (MLFrameMeta *frame, MLObjectMeta *object)
{
  g_return_if_fail (frame != NULL);
  g_return_if_fail (object != NULL);

  if (!g_ptr_array_remove (frame->_objects, object)) {
    GST_WARNING ("object %p not in frame %p", object, frame);
    return;
  }
  for (guint i = 0; i < frame->_objects->len; i++) {
    MLObjectMeta *o = g_ptr_array_index (frame->_objects, i);
    if (o->parent == object)
      o->parent = NULL;
  }
  pool_give_object (object);
}

void
ml_frame_meta_clear_objects (MLFrameMeta *frame)
{
  g_return_if_fail (frame != NULL);
  for (guint i = 0; i < frame->_objects->len; i++)
    pool_give_object (g_ptr_array_index (frame->_objects, i));
  g_ptr_array_set_size (frame->_objects, 0);
}

guint
ml_frame_meta_get_num_objects (const MLFrameMeta *frame)
{
  g_return_val_if_fail (frame != NULL, 0);
  return frame->_objects->len;
}

MLObjectMeta *
ml_frame_meta_get_object (const MLFrameMeta *frame, guint index)
{
  g_return_val_if_fail (frame != NULL, NULL);
  if (index >= frame->_objects->len)
    return NULL;
  return g_ptr_array_index (frame->_objects, index);
}

void
ml_object_meta_set_label (MLObjectMeta *object, const gchar *label)
{
  g_return_if_fail (object != NULL);
  if (g_strlcpy (object->label, label ? label : "", ML_MAX_LABEL_SIZE) >=
      ML_MAX_LABEL_SIZE) {
    /* cut at the start of the character that did not fit */
    gsize n = ML_MAX_LABEL_SIZE - 1;
    while (n > 0 && ((guchar) label[n] & 0xc0) == 0x80)
      n--;
    object->label[n] = '\0';
  }
}

/* ---- classifications ---------------------------------------------------- */

static void
cls_add (GArray **arr, const MLClassification *c)
{
  MLClassification v = *c;
  v.label[ML_MAX_LABEL_SIZE - 1] = '\0';
  if (!*arr)
    *arr = g_array_new (FALSE, FALSE, sizeof (MLClassification));
  g_array_append_val (*arr, v);
}

static void
cls_clear (GArray *arr, gint component)
{
  if (!arr)
    return;
  for (guint i = arr->len; i-- > 0;)
    if (component < 0 ||
        g_array_index (arr, MLClassification, i).unique_component_id ==
        component)
      g_array_remove_index (arr, i);
}

void
ml_object_meta_add_classification (MLObjectMeta *object,
    const MLClassification *c)
{
  g_return_if_fail (object != NULL && c != NULL);
  cls_add (&CLS_OBJ (object), c);
}

guint
ml_object_meta_get_num_classifications (const MLObjectMeta *object)
{
  g_return_val_if_fail (object != NULL, 0);
  return CLS_OBJ (object) ? CLS_OBJ (object)->len : 0;
}

const MLClassification *
ml_object_meta_get_classification (const MLObjectMeta *object, guint index)
{
  g_return_val_if_fail (object != NULL, NULL);
  if (index >= ml_object_meta_get_num_classifications (object))
    return NULL;
  return &g_array_index (CLS_OBJ (object), MLClassification, index);
}

void
ml_object_meta_clear_classifications (MLObjectMeta *object,
    gint unique_component_id)
{
  g_return_if_fail (object != NULL);
  cls_clear (CLS_OBJ (object), unique_component_id);
}

void
ml_frame_meta_add_classification (MLFrameMeta *frame,
    const MLClassification *c)
{
  g_return_if_fail (frame != NULL && c != NULL);
  cls_add (&CLS_FRAME (frame), c);
}

guint
ml_frame_meta_get_num_classifications (const MLFrameMeta *frame)
{
  g_return_val_if_fail (frame != NULL, 0);
  return CLS_FRAME (frame) ? CLS_FRAME (frame)->len : 0;
}

const MLClassification *
ml_frame_meta_get_classification (const MLFrameMeta *frame, guint index)
{
  g_return_val_if_fail (frame != NULL, NULL);
  if (index >= ml_frame_meta_get_num_classifications (frame))
    return NULL;
  return &g_array_index (CLS_FRAME (frame), MLClassification, index);
}

void
ml_frame_meta_clear_classifications (MLFrameMeta *frame,
    gint unique_component_id)
{
  g_return_if_fail (frame != NULL);
  cls_clear (CLS_FRAME (frame), unique_component_id);
}

/* ---- named values -------------------------------------------------------- */

static void
value_clear (gpointer p)
{
  MLValue *v = p;

  if (v->text)
    g_ref_string_release ((char *) v->text);
  if (v->image)
    CFRelease (v->image);
  v->text = NULL;
  v->image = NULL;
}

static GArray *
values_new (void)
{
  GArray *arr = g_array_new (FALSE, FALSE, sizeof (MLValue));
  g_array_set_clear_func (arr, value_clear);
  return arr;
}

/* Takes over v->text and v->image. */
static void
values_set (GArray **arr, const MLValue *v)
{
  if (!*arr)
    *arr = values_new ();
  for (guint i = 0; i < (*arr)->len; i++) {
    MLValue *old = &g_array_index (*arr, MLValue, i);
    if (old->name == v->name && old->node == v->node) {
      value_clear (old);
      *old = *v;
      return;
    }
  }
  g_array_append_val (*arr, *v);
}

static void
values_set_number (GArray **arr, GQuark name, guint node, gdouble number)
{
  MLValue v = { name, ML_VALUE_NUMBER, node, 1.0f, number, NULL, NULL };
  values_set (arr, &v);
}

static void
values_set_text (GArray **arr, GQuark name, guint node, const gchar *text,
    gfloat score)
{
  MLValue v = { name, ML_VALUE_TEXT, node, score, 0.0,
    g_ref_string_new (text ? text : ""), NULL
  };
  values_set (arr, &v);
}

static void
values_set_image (GArray **arr, GQuark name, guint node, gconstpointer image)
{
  MLValue v = { name, ML_VALUE_IMAGE, node, 1.0f, 0.0, NULL,
    CFRetain (image)
  };
  values_set (arr, &v);
}

static gboolean
values_get (const GArray *arr, GQuark name, guint64 nodes, MLValue *value)
{
  for (guint i = arr ? arr->len : 0; i-- > 0;) {
    const MLValue *v = &g_array_index (arr, MLValue, i);
    if (v->name == name && (!nodes || (nodes & ML_PORT_MASK (v->node)))) {
      *value = *v;
      return TRUE;
    }
  }
  return FALSE;
}

static gboolean
values_nth (const GArray *arr, guint index, MLValue *value)
{
  if (!arr || index >= arr->len)
    return FALSE;
  *value = g_array_index (arr, MLValue, index);
  return TRUE;
}

static void
copy_values (GArray **dst, const GArray *src)
{
  for (guint i = 0; src && i < src->len; i++) {
    MLValue v = g_array_index (src, MLValue, i);
    if (v.text)
      g_ref_string_acquire ((char *) v.text);
    if (v.image)
      CFRetain (v.image);
    if (!*dst)
      *dst = values_new ();
    g_array_append_val (*dst, v);
  }
}

void
ml_object_meta_set_number (MLObjectMeta *object, GQuark name, guint node,
    gdouble number)
{
  g_return_if_fail (object != NULL && name != 0 && node < 64);
  values_set_number (&VAL_OBJ (object), name, node, number);
}

void
ml_object_meta_set_text (MLObjectMeta *object, GQuark name, guint node,
    const gchar *text, gfloat score)
{
  g_return_if_fail (object != NULL && name != 0 && node < 64);
  values_set_text (&VAL_OBJ (object), name, node, text, score);
}

void
ml_object_meta_set_image (MLObjectMeta *object, GQuark name, guint node,
    gconstpointer image)
{
  g_return_if_fail (object != NULL && name != 0 && node < 64);
  g_return_if_fail (image != NULL);
  values_set_image (&VAL_OBJ (object), name, node, image);
}

gboolean
ml_object_meta_get_value (const MLObjectMeta *object, GQuark name,
    guint64 nodes, MLValue *value)
{
  g_return_val_if_fail (object != NULL && value != NULL, FALSE);
  return values_get (VAL_OBJ (object), name, nodes, value);
}

guint
ml_object_meta_get_num_values (const MLObjectMeta *object)
{
  g_return_val_if_fail (object != NULL, 0);
  return VAL_OBJ (object) ? VAL_OBJ (object)->len : 0;
}

gboolean
ml_object_meta_get_nth_value (const MLObjectMeta *object, guint index,
    MLValue *value)
{
  g_return_val_if_fail (object != NULL && value != NULL, FALSE);
  return values_nth (VAL_OBJ (object), index, value);
}

void
ml_frame_meta_set_number (MLFrameMeta *frame, GQuark name, guint node,
    gdouble number)
{
  g_return_if_fail (frame != NULL && name != 0 && node < 64);
  values_set_number (&VAL_FRAME (frame), name, node, number);
}

void
ml_frame_meta_set_text (MLFrameMeta *frame, GQuark name, guint node,
    const gchar *text, gfloat score)
{
  g_return_if_fail (frame != NULL && name != 0 && node < 64);
  values_set_text (&VAL_FRAME (frame), name, node, text, score);
}

void
ml_frame_meta_set_image (MLFrameMeta *frame, GQuark name, guint node,
    gconstpointer image)
{
  g_return_if_fail (frame != NULL && name != 0 && node < 64);
  g_return_if_fail (image != NULL);
  values_set_image (&VAL_FRAME (frame), name, node, image);
}

gboolean
ml_frame_meta_get_value (const MLFrameMeta *frame, GQuark name,
    guint64 nodes, MLValue *value)
{
  g_return_val_if_fail (frame != NULL && value != NULL, FALSE);
  return values_get (VAL_FRAME (frame), name, nodes, value);
}

guint
ml_frame_meta_get_num_values (const MLFrameMeta *frame)
{
  g_return_val_if_fail (frame != NULL, 0);
  return VAL_FRAME (frame) ? VAL_FRAME (frame)->len : 0;
}

gboolean
ml_frame_meta_get_nth_value (const MLFrameMeta *frame, guint index,
    MLValue *value)
{
  g_return_val_if_fail (frame != NULL && value != NULL, FALSE);
  return values_nth (VAL_FRAME (frame), index, value);
}

/* ---- marks --------------------------------------------------------------- */

void
ml_object_meta_mark (MLObjectMeta *object, guint port)
{
  g_return_if_fail (object != NULL && port < 64);
  MARKS_OBJ (object) |= ML_PORT_MASK (port);
}

gboolean
ml_object_meta_has_mark (const MLObjectMeta *object, guint64 ports)
{
  g_return_val_if_fail (object != NULL, FALSE);
  return (MARKS_OBJ (object) & ports) != 0;
}

guint64
ml_object_meta_get_marks (const MLObjectMeta *object)
{
  g_return_val_if_fail (object != NULL, 0);
  return MARKS_OBJ (object);
}

void
ml_frame_meta_mark (MLFrameMeta *frame, guint port)
{
  g_return_if_fail (frame != NULL && port < 64);
  MARKS_FRAME (frame) |= ML_PORT_MASK (port);
}

gboolean
ml_frame_meta_has_mark (const MLFrameMeta *frame, guint64 ports)
{
  g_return_val_if_fail (frame != NULL, FALSE);
  return (MARKS_FRAME (frame) & ports) != 0;
}

guint64
ml_frame_meta_get_marks (const MLFrameMeta *frame)
{
  g_return_val_if_fail (frame != NULL, 0);
  return MARKS_FRAME (frame);
}

void
ml_frame_meta_set_ran (MLFrameMeta *frame, guint id)
{
  g_return_if_fail (frame != NULL && id < 64);
  RAN_FRAME (frame) |= ML_PORT_MASK (id);
}

gboolean
ml_frame_meta_has_ran (const MLFrameMeta *frame, guint64 ids)
{
  g_return_val_if_fail (frame != NULL, FALSE);
  return (RAN_FRAME (frame) & ids) != 0;
}

guint64
ml_frame_meta_get_ran (const MLFrameMeta *frame)
{
  g_return_val_if_fail (frame != NULL, 0);
  return RAN_FRAME (frame);
}

void
ml_frame_meta_set_times (MLFrameMeta *frame, GstClockTime video_time,
    gint64 wall_time)
{
  g_return_if_fail (frame != NULL);
  VIDEO_FRAME (frame) = GST_CLOCK_TIME_IS_VALID (video_time) ?
      video_time + 1 : 0;
  WALL_FRAME (frame) = wall_time;
}

GstClockTime
ml_frame_meta_get_video_time (const MLFrameMeta *frame)
{
  g_return_val_if_fail (frame != NULL, GST_CLOCK_TIME_NONE);
  return VIDEO_FRAME (frame) ? VIDEO_FRAME (frame) - 1 : GST_CLOCK_TIME_NONE;
}

gint64
ml_frame_meta_get_wall_time (const MLFrameMeta *frame)
{
  g_return_val_if_fail (frame != NULL, 0);
  return WALL_FRAME (frame);
}

void
ml_frame_meta_get_picture_size (const MLFrameMeta *frame, guint *width,
    guint *height)
{
  g_return_if_fail (frame != NULL && width != NULL && height != NULL);
  *width = frame->pipeline_width;
  *height = frame->pipeline_height;
  if (PICTURE_FRAME (frame)) {
    *width = (guint) (PICTURE_FRAME (frame) >> 32);
    *height = (guint) PICTURE_FRAME (frame);
  }
}

void
ml_frame_meta_set_picture_size (MLFrameMeta *frame, guint width,
    guint height)
{
  g_return_if_fail (frame != NULL);
  PICTURE_FRAME (frame) = (guint64) width << 32 | height;
}

/* ------------------------------------------------------------------------ */
/* Deep copy                                                                */
/* ------------------------------------------------------------------------ */

static void
copy_classifications (GArray **dst, const GArray *src)
{
  if (!src || src->len == 0)
    return;
  if (!*dst)
    *dst = g_array_new (FALSE, FALSE, sizeof (MLClassification));
  g_array_append_vals (*dst, src->data, src->len);
}

/* Append a copy of sf to dst (NULL if it is full). Parent pointers still
 * point at the old objects: `remap` gets old object -> new object. */
static MLFrameMeta *
copy_frame (MLBatchMeta *dst, const MLFrameMeta *sf, GHashTable *remap)
{
  MLFrameMeta *df = ml_batch_meta_acquire_frame (dst);
  GPtrArray *keep_objects = df->_objects;
  GArray *keep_cls = CLS_FRAME (df), *keep_val = VAL_FRAME (df);

  memcpy (df, sf, sizeof (*df));
  df->_objects = keep_objects;
  CLS_FRAME (df) = keep_cls;
  VAL_FRAME (df) = keep_val;
  copy_classifications (&CLS_FRAME (df), CLS_FRAME (sf));
  copy_values (&VAL_FRAME (df), VAL_FRAME (sf));
  if (!ml_batch_meta_add_frame (dst, df)) {
    ml_batch_meta_release_frame (df);
    return NULL;
  }

  for (guint j = 0; j < sf->_objects->len; j++) {
    const MLObjectMeta *so = g_ptr_array_index (sf->_objects, j);
    MLObjectMeta *dobj = pool_take_object ();
    GArray *keep_ocls = CLS_OBJ (dobj), *keep_oval = VAL_OBJ (dobj);

    memcpy (dobj, so, sizeof (*dobj));
    CLS_OBJ (dobj) = keep_ocls;
    VAL_OBJ (dobj) = keep_oval;
    copy_classifications (&CLS_OBJ (dobj), CLS_OBJ (so));
    copy_values (&VAL_OBJ (dobj), VAL_OBJ (so));
    ml_frame_meta_add_object (df, dobj);
    g_hash_table_insert (remap, (gpointer) so, dobj);
  }
  return df;
}

static void
remap_parents (MLFrameMeta *frame, GHashTable *remap)
{
  for (guint i = 0; i < frame->_objects->len; i++) {
    MLObjectMeta *o = g_ptr_array_index (frame->_objects, i);
    if (o->parent)
      o->parent = g_hash_table_lookup (remap, o->parent);
  }
}

static void
copy_batch_contents (const MLBatchMeta *src, MLBatchMeta *dst)
{
  GHashTable *remap = g_hash_table_new (g_direct_hash, g_direct_equal);

  for (guint i = 0; i < src->_frames->len; i++)
    copy_frame (dst, g_ptr_array_index (src->_frames, i), remap);
  for (guint i = 0; i < dst->_frames->len; i++)
    remap_parents (g_ptr_array_index (dst->_frames, i), remap);
  g_hash_table_destroy (remap);
}

MLFrameMeta *
ml_batch_meta_copy_frame (MLBatchMeta *batch, const MLFrameMeta *frame)
{
  GHashTable *remap;
  MLFrameMeta *copy;

  g_return_val_if_fail (batch != NULL, NULL);
  g_return_val_if_fail (frame != NULL, NULL);

  remap = g_hash_table_new (g_direct_hash, g_direct_equal);
  copy = copy_frame (batch, frame, remap);
  if (copy)
    remap_parents (copy, remap);
  g_hash_table_destroy (remap);
  return copy;
}
