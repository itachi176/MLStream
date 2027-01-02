/*
 * mlosd: draws object boxes and labels (MLStream's nvdsosd).
 *
 *   ... ! mlinfer ! mltiler ! mlosd ! mldownload ! videoconvert ! osxvideosink
 *
 * In place on BGRA MLPixelBuffer frames: typically the tiler output (all
 * frames' objects already mapped into their tiles, batch_id 0), or BGRA
 * batches straight from mlstreammux. For every frame in MLBatchMeta, its
 * objects are drawn on the surface at frame->batch_id. A surface that is
 * also held elsewhere (another branch of a tee) is copied first.
 *
 * Drawing: CoreGraphics bitmap context over the locked IOSurface (no copy;
 * the CPU only touches the pixels it draws) + CoreText for labels; how it
 * looks is in mlosdlook.c. One colour per class name; tracked objects
 * (mltracker) are labelled "class #id confidence".
 *
 * display-fps: per-source frame rate (new frames of that source reaching
 * mlosd, measured over 1 s windows) in the top-left corner of the frame's
 * area (MLFrameMeta.surface_rect, i.e. its tile after mltiler).
 *
 * In a flow (docs/FLOW_CONTRACT.md) it draws the frames and objects that have
 * a mark of in-marks, the values that the nodes in `upstream` left on them
 * (display-values), and the lines and zones of the flow (shapes) with their
 * numbers. The places of shapes are on the source's own picture: they stay
 * right whatever mlstreammux and mltiler make of its size.
 */
#include "gstmlosd.h"

#include <math.h>
#include <string.h>

#include <mlstream/mlbatchmeta.h>
#include <mlstream/mlflownode.h>
#include <mlstream/mlpixelbuffermemory.h>

GST_DEBUG_CATEGORY_STATIC (gst_ml_osd_debug);
#define GST_CAT_DEFAULT gst_ml_osd_debug

enum {
  PROP_0,
  PROP_DISPLAY_BBOX,
  PROP_DISPLAY_TEXT,
  PROP_BORDER_WIDTH,
  PROP_TEXT_SIZE,
  PROP_DISPLAY_FPS,
  PROP_DISPLAY_VALUES,
  PROP_SHAPES,
  PROP_IN_MARKS,
  PROP_UPSTREAM,
};

#define DEFAULT_DISPLAY_BBOX TRUE
#define DEFAULT_DISPLAY_TEXT TRUE
#define DEFAULT_BORDER_WIDTH 2.0
#define DEFAULT_TEXT_SIZE 0.0
#define DEFAULT_DISPLAY_FPS FALSE
#define DEFAULT_DISPLAY_VALUES FALSE
#define FPS_WINDOW_US G_USEC_PER_SEC

#define CAPS GST_VIDEO_CAPS_MAKE_WITH_FEATURES \
    (ML_CAPS_FEATURE_MEMORY_PIXEL_BUFFER, "BGRA")

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE ("sink",
    GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS (CAPS));
static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE ("src",
    GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS (CAPS));

G_DEFINE_TYPE (GstMLOsd, gst_ml_osd, GST_TYPE_BASE_TRANSFORM);

/* ------------------------------------------------------------------------ */

/* ---- what to draw -------------------------------------------------------- */

/* A line or a zone of a flow, with the numbers that its node left on the
 * frame. */
typedef struct {
  gboolean line;                /* else a zone */
  gchar *name;
  MLFlowPlaces *at;
  GQuark in, out;               /* values: "Gate in", "Gate out"; a zone only
                                 * has "in Area 1" */
} MLOsdShape;

/* One batch: a copy of the properties. */
typedef struct {
  gboolean bbox, text, fps, values;
  gdouble border, size;
  guint64 in_marks, upstream;
  GPtrArray *shapes;
} DrawOptions;

static void
shape_free (gpointer p)
{
  MLOsdShape *s = p;

  g_free (s->name);
  ml_flow_places_unref (s->at);
  g_free (s);
}

static MLOsdShape *
shape_new (JsonNode *n, GError **error)
{
  JsonObject *o = JSON_NODE_HOLDS_OBJECT (n) ? json_node_get_object (n) :
      NULL;
  const gchar *type = o ? json_object_get_string_member_with_default (o,
      "type", "") : "";
  const gchar *name = o ? json_object_get_string_member_with_default (o,
      "name", "") : "";
  gboolean line = g_str_equal (type, "line");
  MLFlowPlaces *at;
  MLOsdShape *s;
  gchar *q;

  if (!line && !g_str_equal (type, "zone")) {
    g_set_error (error, ML_FLOW_ERROR, ML_FLOW_ERROR_BAD_SETTING,
        "expected {\"type\": \"line\" or \"zone\", \"name\": ..., "
        "\"at\": ...}");
    return NULL;
  }
  at = ml_flow_places_new (json_object_get_member (o, "at"), line ? 2 : 3,
      line ? 2 : 20, error);
  if (!at)
    return NULL;
  s = g_new0 (MLOsdShape, 1);
  s->line = line;
  s->name = g_strdup (name);
  s->at = at;
  q = line ? g_strconcat (name, " in", NULL) : g_strconcat ("in ", name,
      NULL);
  s->in = g_quark_from_string (q);
  g_free (q);
  if (line) {
    q = g_strconcat (name, " out", NULL);
    s->out = g_quark_from_string (q);
    g_free (q);
  }
  return s;
}

/* json NULL or empty: *shapes NULL. */
static gboolean
read_shapes (const gchar *json, GPtrArray **shapes, GError **error)
{
  JsonNode *root;
  GError *err = NULL;
  GPtrArray *list;

  *shapes = NULL;
  if (!json || !*json)
    return TRUE;
  root = json_from_string (json, &err);
  list = g_ptr_array_new_with_free_func (shape_free);
  if (!err && (!root || !JSON_NODE_HOLDS_ARRAY (root)))
    g_set_error (&err, ML_FLOW_ERROR, ML_FLOW_ERROR_BAD_SETTING,
        "expected a list");
  for (guint i = 0; !err && i < json_array_get_length (json_node_get_array
          (root)); i++) {
    MLOsdShape *s = shape_new (json_array_get_element (json_node_get_array
            (root), i), &err);
    if (s)
      g_ptr_array_add (list, s);
  }
  if (root)
    json_node_unref (root);
  if (err) {
    g_ptr_array_unref (list);
    g_propagate_prefixed_error (error, err, "shapes: ");
    return FALSE;
  }
  *shapes = list;
  return TRUE;
}

/* A number or a text with its score: "30A12345" and " 0.97". */
static void
add_scored (MLOsdChip *chip, guint row, const gchar *text, gfloat score)
{
  gchar num[16];

  g_snprintf (num, sizeof (num), " %.2f", score);
  ml_osd_chip_add (chip, row, ML_OSD_TEXT_NAME, text);
  ml_osd_chip_add (chip, row, ML_OSD_TEXT_DIM, num);
}

static void
object_name (const MLObjectMeta *o, gchar name[ML_MAX_LABEL_SIZE],
    guint8 color[3])
{
  if (o->label[0])
    g_strlcpy (name, o->label, ML_MAX_LABEL_SIZE);
  else
    g_snprintf (name, ML_MAX_LABEL_SIZE, "%d", o->class_id);
  ml_osd_color (name, color);
}

/* Between two things in the second line. */
static void
add_space (MLOsdChip *chip, guint n)
{
  if (n)
    ml_osd_chip_add (chip, 1, ML_OSD_TEXT_DIM, "   ");
}

/* The values that the nodes before this one left on an object: a result of a
 * model as "30A12345 0.97", the rest as "speed 3.5". */
static void
add_values (MLOsdChip *chip, const MLObjectMeta *o, guint64 upstream)
{
  guint n = ml_object_meta_get_num_values (o), shown = 0;

  for (guint i = 0; i < n; i++) {
    MLValue v, last;
    gchar num[32];

    ml_object_meta_get_nth_value (o, i, &v);
    /* one per name: the one that a node would get */
    if (v.type == ML_VALUE_IMAGE || g_quark_to_string (v.name)[0] == '.' ||
        (upstream && !(upstream &
                ML_PORT_MASK (v.node))) || !ml_object_meta_get_value (o,
            v.name, upstream, &last) || last.node != v.node)
      continue;
    add_space (chip, shown++);
    if (v.type != ML_VALUE_NUMBER && v.score >= 0 && v.score < 1.0f) {
      add_scored (chip, 1, v.text, v.score);
      continue;
    }
    g_snprintf (num, sizeof (num), "%g", v.number);
    ml_osd_chip_add (chip, 1, ML_OSD_TEXT_DIM, g_quark_to_string (v.name));
    ml_osd_chip_add (chip, 1, ML_OSD_TEXT_DIM, " ");
    ml_osd_chip_add (chip, 1, ML_OSD_TEXT_VALUE,
        v.type == ML_VALUE_NUMBER ? num : v.text);
  }
}

/* "car #3 0.91", and below it what else is known: the values of a flow, or
 * the results of secondary classifiers ("minivan 0.72"). Not `all`: "car #3". */
static MLOsdChip *
object_chip (GstMLOsd *self, const MLObjectMeta *o, const gchar *name,
    const guint8 color[3], const DrawOptions *opt, gboolean all)
{
  MLOsdChip *chip = ml_osd_chip_new (&self->look, color);
  gchar num[32];

  ml_osd_chip_add (chip, 0, ML_OSD_TEXT_NAME, name);
  if (o->object_id != ML_UNTRACKED_OBJECT_ID) { /* mltracker */
    g_snprintf (num, sizeof (num), " #%" G_GUINT64_FORMAT, o->object_id);
    ml_osd_chip_add (chip, 0, ML_OSD_TEXT_ID, num);
  }
  if (!all)
    return chip;
  g_snprintf (num, sizeof (num), " %.2f", o->confidence);
  ml_osd_chip_add (chip, 0, ML_OSD_TEXT_DIM, num);
  if (opt->values)
    add_values (chip, o, opt->upstream);
  for (guint i = 0; !opt->values &&
      i < ml_object_meta_get_num_classifications (o); i++) {
    const MLClassification *c = ml_object_meta_get_classification (o, i);

    g_snprintf (num, sizeof (num), "%d", c->class_id);
    add_space (chip, i);
    add_scored (chip, 1, c->label[0] ? c->label : num, c->confidence);
  }
  return chip;
}

/* ---- per-source FPS ---------------------------------------------------- */

typedef struct {
  gint64 window_start;          /* monotonic us */
  guint count;
  gdouble fps;                  /* last full window; < 0 = not measured yet */
  gint64 frame_num;             /* last frame counted */
  GstClockTime pts;
} MLOsdFps;

static MLOsdFps *
fps_tick (GstMLOsd *self, const MLFrameMeta *f, gint64 now)
{
  MLOsdFps *st = g_hash_table_lookup (self->fps_stats,
      GUINT_TO_POINTER (f->source_id));

  if (!st) {
    st = g_new0 (MLOsdFps, 1);
    st->window_start = now;
    st->fps = -1.0;
    st->pts = GST_CLOCK_TIME_NONE;
    g_hash_table_insert (self->fps_stats, GUINT_TO_POINTER (f->source_id),
        st);
  }
  /* mltiler repeats a source's last frame until the next one is there */
  if (GST_CLOCK_TIME_IS_VALID (f->pts) && f->pts == st->pts &&
      f->frame_num == st->frame_num)
    return st;
  st->pts = f->pts;
  st->frame_num = f->frame_num;
  st->count++;
  /* first estimate after 1/4 window, so the overlay shows a number quickly;
   * then full 1 s windows for a stable reading */
  if (now - st->window_start >= (st->fps < 0 ? FPS_WINDOW_US / 4 :
          FPS_WINDOW_US)) {
    st->fps = st->count * (gdouble) G_USEC_PER_SEC / (now - st->window_start);
    st->count = 0;
    st->window_start = now;
  }
  return st;
}

/* Where the picture of a frame is on its surface. */
static CGRect
frame_area (const MLFrameMeta *f, size_t w, size_t h)
{
  const MLRect *r = &f->surface_rect;

  return r->width <= 0 || r->height <= 0 ? CGRectMake (0, 0, w, h) :
      CGRectMake (r->left, r->top, r->width, r->height);
}

/* In the corner of the picture. */
static void
draw_frame_fps (GstMLOsd *self, CGContextRef ctx, const MLFrameMeta *f,
    const MLOsdFps *st, CGRect area, GArray *taken)
{
  static const guint8 grey[3] = { 168, 178, 191 };
  MLOsdChip *chip = ml_osd_chip_new (&self->look, grey);
  CGFloat margin = round (self->look.size * 0.5);
  CGRect r;
  gchar text[32];

  g_snprintf (text, sizeof (text), "src %u  ", f->source_id);
  ml_osd_chip_add (chip, 0, ML_OSD_TEXT_DIM, text);
  if (st->fps < 0)
    g_strlcpy (text, "--", sizeof (text));
  else
    g_snprintf (text, sizeof (text), "%.1f", st->fps);
  ml_osd_chip_add (chip, 0, ML_OSD_TEXT_NAME, text);
  ml_osd_chip_add (chip, 0, ML_OSD_TEXT_DIM, " fps");
  r.origin = CGPointMake (round (area.origin.x) + margin,
      round (area.origin.y) + margin);
  r.size = ml_osd_chip_size (chip);
  ml_osd_chip_draw (chip, ctx, r.origin);
  g_array_append_val (taken, r);
  ml_osd_chip_free (chip);
}

/* " in 3", if the frame has this number. */
static void
add_total (MLOsdChip *chip, const MLFrameMeta *f, GQuark name,
    guint64 upstream, const gchar *what)
{
  MLValue v;
  gchar num[32];

  if (!name || !ml_frame_meta_get_value (f, name, upstream, &v) ||
      v.type != ML_VALUE_NUMBER)
    return;
  g_snprintf (num, sizeof (num), "%.10g", v.number);
  ml_osd_chip_add (chip, 0, ML_OSD_TEXT_DIM, what);
  ml_osd_chip_add (chip, 0, ML_OSD_TEXT_NAME, num);
}

static void
draw_shape (GstMLOsd *self, CGContextRef ctx, const MLFrameMeta *f,
    const MLOsdShape *s, const DrawOptions *opt)
{
  guint n;
  const MLFlowPoint *p = ml_flow_places_get (s->at, f->source_id, &n);
  CGPoint *points;

  if (!p)
    return;
  points = g_new (CGPoint, n);
  for (guint i = 0; i < n; i++) {
    MLFlowPoint a = ml_flow_point_to_frame (f, p[i]);
    points[i] = CGPointMake (a.x, a.y);
  }
  ml_osd_draw_shape (ctx, points, n, s->line, opt->border, self->look.size);
  g_free (points);
}

/* At its first point: "Gate  in 3  out 2". */
static void
draw_shape_label (GstMLOsd *self, CGContextRef ctx, const MLFrameMeta *f,
    const MLOsdShape *s, const DrawOptions *opt, CGRect area, GArray *taken)
{
  guint n;
  const MLFlowPoint *p = ml_flow_places_get (s->at, f->source_id, &n);
  MLOsdChip *chip;
  MLFlowPoint a;
  CGPoint at;

  if (!p)
    return;
  a = ml_flow_point_to_frame (f, p[0]);
  chip = ml_osd_chip_new (&self->look, ml_osd_shape_color);
  if (s->name[0])
    ml_osd_chip_add (chip, 0, ML_OSD_TEXT_NAME, s->name);
  add_total (chip, f, s->in, opt->upstream, s->line ? "  in " : "  ");
  add_total (chip, f, s->out, opt->upstream, "  out ");
  if (!ml_osd_chip_is_empty (chip) && ml_osd_place (ml_osd_chip_size (chip),
          CGRectMake (a.x, a.y, 0, 0), area, round (self->look.size * 0.4),
          taken, &at))
    ml_osd_chip_draw (chip, ctx, at);
  ml_osd_chip_free (chip);
}

static gboolean
frame_came_in (const MLFrameMeta *f, const DrawOptions *opt)
{
  return !opt->in_marks || ml_frame_meta_has_mark (f, opt->in_marks);
}

/* Who gets a place for its label first: the oldest one, then the largest. It
 * is the same one in the next frame, so labels stay where they are. */
static gint
compare_objects (gconstpointer a, gconstpointer b)
{
  const MLObjectMeta *x = *(const MLObjectMeta *const *) a;
  const MLObjectMeta *y = *(const MLObjectMeta *const *) b;
  gfloat size_x = x->rect.width * x->rect.height;
  gfloat size_y = y->rect.width * y->rect.height;

  if (x->object_id != y->object_id)     /* untracked: the highest id */
    return x->object_id < y->object_id ? -1 : 1;
  return size_x > size_y ? -1 : size_x < size_y;
}

/* All of it, or the name only, or nothing where it is too crowded: labels on
 * top of each other cannot be read. */
static void
draw_label (GstMLOsd *self, CGContextRef ctx, const MLObjectMeta *o,
    const DrawOptions *opt, CGRect area, GArray *taken)
{
  gchar name[ML_MAX_LABEL_SIZE];
  guint8 color[3];
  CGRect box = CGRectMake (o->rect.left, o->rect.top, o->rect.width,
      o->rect.height);
  gboolean done = FALSE;

  object_name (o, name, color);
  for (guint k = 0; k < 2 && !done; k++) {
    MLOsdChip *chip = object_chip (self, o, name, color, opt, k == 0);
    CGPoint at;

    done = ml_osd_place (ml_osd_chip_size (chip), box, area,
        MAX (2, round (self->look.size * 0.15)), taken, &at);
    if (done)
      ml_osd_chip_draw (chip, ctx, at);
    ml_osd_chip_free (chip);
  }
}

/* Every label above every line. */
static void
draw_frame (GstMLOsd *self, CGContextRef ctx, const MLFrameMeta *f,
    const DrawOptions *opt, const MLOsdFps *fps, CGRect area)
{
  guint n_shapes = opt->shapes ? opt->shapes->len : 0;
  GArray *taken;                /* by labels */
  GPtrArray *shown = g_ptr_array_new ();

  if (!frame_came_in (f, opt)) {
    n_shapes = 0;
  } else {
    for (guint k = 0; k < ml_frame_meta_get_num_objects (f); k++) {
      MLObjectMeta *o = ml_frame_meta_get_object (f, k);

      if (!opt->in_marks || ml_object_meta_has_mark (o, opt->in_marks))
        g_ptr_array_add (shown, o);
    }
    g_ptr_array_sort (shown, compare_objects);
  }

  for (guint k = 0; k < n_shapes; k++)
    draw_shape (self, ctx, f, g_ptr_array_index (opt->shapes, k), opt);
  for (guint k = 0; opt->bbox && opt->border > 0 && k < shown->len; k++) {
    const MLObjectMeta *o = g_ptr_array_index (shown, k);
    gchar name[ML_MAX_LABEL_SIZE];
    guint8 color[3];

    object_name (o, name, color);
    ml_osd_draw_box (ctx, CGRectMake (o->rect.left, o->rect.top,
            o->rect.width, o->rect.height), color, opt->border,
        self->look.size);
  }

  taken = g_array_new (FALSE, FALSE, sizeof (CGRect));
  if (fps)
    draw_frame_fps (self, ctx, f, fps, area, taken);
  for (guint k = 0; opt->text && k < n_shapes; k++)
    draw_shape_label (self, ctx, f, g_ptr_array_index (opt->shapes, k), opt,
        area, taken);
  for (guint k = 0; opt->text && k < shown->len; k++)
    draw_label (self, ctx, g_ptr_array_index (shown, k), opt, area, taken);
  g_array_unref (taken);
  g_ptr_array_unref (shown);
}

static GstFlowReturn
draw_batch (GstMLOsd *self, GstBuffer *buf, MLBatchMeta *batch,
    const DrawOptions *opt)
{
  guint n_mem;
  const MLOsdFps *frame_fps[ML_MAX_BATCH_SIZE] = { NULL };
  gint64 now = g_get_monotonic_time ();

  /* Count every frame, drawn or not, so the rate is right when toggled. */
  for (guint i = 0; i < ml_batch_meta_get_num_frames (batch) &&
      i < ML_MAX_BATCH_SIZE; i++)
    frame_fps[i] = fps_tick (self, ml_batch_meta_get_frame (batch, i), now);

  /* One context per surface; draw every frame that lives on it. */
  n_mem = gst_buffer_n_memory (buf);
  for (guint surface = 0; surface < n_mem; surface++) {
    CVPixelBufferRef pb = ml_buffer_peek_pixel_buffer (buf, surface);
    gboolean any = FALSE;
    CGContextRef ctx;

    for (guint i = 0; i < ml_batch_meta_get_num_frames (batch) && !any; i++) {
      const MLFrameMeta *f = ml_batch_meta_get_frame (batch, i);
      any = f->batch_id == surface &&
          (opt->fps || (frame_came_in (f, opt) && (opt->shapes ||
                      ml_frame_meta_get_num_objects (f) > 0)));
    }
    if (!any || !pb)
      continue;

    if (!gst_memory_is_writable (gst_buffer_peek_memory (buf, surface))) {
      GstMemory *copy = gst_memory_copy (gst_buffer_peek_memory (buf,
              surface), 0, -1);
      if (!copy) {
        GST_ELEMENT_ERROR (self, RESOURCE, FAILED, (NULL),
            ("cannot copy a shared frame"));
        return GST_FLOW_ERROR;
      }
      gst_buffer_replace_memory (buf, surface, copy);
      pb = ml_buffer_peek_pixel_buffer (buf, surface);
    }

    if (CVPixelBufferLockBaseAddress (pb, 0) != kCVReturnSuccess)
      return GST_FLOW_ERROR;

    size_t w = CVPixelBufferGetWidth (pb), h = CVPixelBufferGetHeight (pb);
    ctx = CGBitmapContextCreate (CVPixelBufferGetBaseAddress (pb), w, h, 8,
        CVPixelBufferGetBytesPerRow (pb), self->colorspace,
        kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
    if (!ctx) {
      CVPixelBufferUnlockBaseAddress (pb, 0);
      GST_ELEMENT_ERROR (self, STREAM, FAILED, (NULL),
          ("cannot create a drawing context"));
      return GST_FLOW_ERROR;
    }

    /* Top-left origin, like the metadata. */
    CGContextTranslateCTM (ctx, 0, h);
    CGContextScaleCTM (ctx, 1.0, -1.0);

    for (guint i = 0; i < ml_batch_meta_get_num_frames (batch); i++) {
      const MLFrameMeta *f = ml_batch_meta_get_frame (batch, i);
      CGRect area;

      if (f->batch_id != surface)
        continue;
      area = frame_area (f, w, h);
      ml_osd_look_set_size (&self->look, opt->size > 0 ? opt->size :
          ml_osd_text_size (h, area.size.height));
      draw_frame (self, ctx, f, opt, opt->fps && i < ML_MAX_BATCH_SIZE ?
          frame_fps[i] : NULL, area);
    }

    CGContextFlush (ctx);
    CGContextRelease (ctx);
    CVPixelBufferUnlockBaseAddress (pb, 0);
  }

  return GST_FLOW_OK;
}

static GstFlowReturn
gst_ml_osd_transform_ip (GstBaseTransform *trans, GstBuffer *buf)
{
  GstMLOsd *self = GST_ML_OSD (trans);
  MLBatchMeta *batch = ml_buffer_get_batch_meta (buf);
  DrawOptions opt;
  GstFlowReturn ret;

  if (!batch)
    return GST_FLOW_OK;

  GST_OBJECT_LOCK (self);
  opt = (DrawOptions) {
    .bbox = self->display_bbox, .text = self->display_text,
    .fps = self->display_fps, .values = self->display_values,
    .border = self->border_width, .size = self->text_size,
    .in_marks = self->in_marks, .upstream = self->upstream,
    .shapes = self->shapes ? g_ptr_array_ref (self->shapes) : NULL,
  };
  GST_OBJECT_UNLOCK (self);
  ret = draw_batch (self, buf, batch, &opt);
  g_clear_pointer (&opt.shapes, g_ptr_array_unref);
  return ret;
}

/* ------------------------------------------------------------------------ */

/* Wrong ones: an error at start, a warning while running (the old ones
 * stay). */
static void
set_shapes (GstMLOsd *self, const gchar *json)
{
  GPtrArray *shapes = NULL, *old = NULL;
  GError *err = NULL;
  gboolean ok = read_shapes (json, &shapes, &err);

  GST_OBJECT_LOCK (self);
  if (ok || !self->running) {
    old = self->shapes;
    self->shapes = shapes;
    g_free (self->shapes_json);
    self->shapes_json = g_strdup (json);
  }
  GST_OBJECT_UNLOCK (self);
  g_clear_pointer (&old, g_ptr_array_unref);
  if (err && self->running)
    GST_ELEMENT_WARNING (self, RESOURCE, SETTINGS, ("%s", err->message),
        ("shapes not changed"));
  g_clear_error (&err);
}

static gboolean
gst_ml_osd_start (GstBaseTransform *trans)
{
  GstMLOsd *self = GST_ML_OSD (trans);
  GPtrArray *shapes = NULL;
  GError *err = NULL;
  gchar *json;

  GST_OBJECT_LOCK (self);
  json = g_strdup (self->shapes_json);
  self->running = TRUE;
  GST_OBJECT_UNLOCK (self);
  if (!read_shapes (json, &shapes, &err)) {
    GST_ELEMENT_ERROR (self, RESOURCE, SETTINGS, ("%s", err->message),
        (NULL));
    g_error_free (err);
    self->running = FALSE;
  }
  g_clear_pointer (&shapes, g_ptr_array_unref);
  g_free (json);
  return self->running;
}

static gboolean
gst_ml_osd_stop (GstBaseTransform *trans)
{
  GST_ML_OSD (trans)->running = FALSE;
  return TRUE;
}

static void
gst_ml_osd_set_property (GObject *object, guint prop_id, const GValue *value,
    GParamSpec *pspec)
{
  GstMLOsd *self = GST_ML_OSD (object);

  if (prop_id == PROP_SHAPES) {
    set_shapes (self, g_value_get_string (value));
    return;
  }
  GST_OBJECT_LOCK (self);
  switch (prop_id) {
    case PROP_DISPLAY_BBOX:
      self->display_bbox = g_value_get_boolean (value);
      break;
    case PROP_DISPLAY_TEXT:
      self->display_text = g_value_get_boolean (value);
      break;
    case PROP_BORDER_WIDTH:
      self->border_width = g_value_get_double (value);
      break;
    case PROP_TEXT_SIZE:
      self->text_size = g_value_get_double (value);
      if (self->text_size > 0)
        self->text_size = MAX (self->text_size, 4.0);
      break;
    case PROP_DISPLAY_FPS:
      self->display_fps = g_value_get_boolean (value);
      break;
    case PROP_DISPLAY_VALUES:
      self->display_values = g_value_get_boolean (value);
      break;
    case PROP_IN_MARKS:
      self->in_marks = g_value_get_uint64 (value);
      break;
    case PROP_UPSTREAM:
      self->upstream = g_value_get_uint64 (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
  }
  GST_OBJECT_UNLOCK (self);
}

static void
gst_ml_osd_get_property (GObject *object, guint prop_id, GValue *value,
    GParamSpec *pspec)
{
  GstMLOsd *self = GST_ML_OSD (object);

  GST_OBJECT_LOCK (self);
  switch (prop_id) {
    case PROP_DISPLAY_BBOX:
      g_value_set_boolean (value, self->display_bbox);
      break;
    case PROP_DISPLAY_TEXT:
      g_value_set_boolean (value, self->display_text);
      break;
    case PROP_BORDER_WIDTH:
      g_value_set_double (value, self->border_width);
      break;
    case PROP_TEXT_SIZE:
      g_value_set_double (value, self->text_size);
      break;
    case PROP_DISPLAY_FPS:
      g_value_set_boolean (value, self->display_fps);
      break;
    case PROP_DISPLAY_VALUES:
      g_value_set_boolean (value, self->display_values);
      break;
    case PROP_SHAPES:
      g_value_set_string (value, self->shapes_json);
      break;
    case PROP_IN_MARKS:
      g_value_set_uint64 (value, self->in_marks);
      break;
    case PROP_UPSTREAM:
      g_value_set_uint64 (value, self->upstream);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
  }
  GST_OBJECT_UNLOCK (self);
}

static void
gst_ml_osd_finalize (GObject *object)
{
  GstMLOsd *self = GST_ML_OSD (object);

  ml_osd_look_clear (&self->look);
  g_hash_table_destroy (self->fps_stats);
  g_free (self->shapes_json);
  g_clear_pointer (&self->shapes, g_ptr_array_unref);
  if (self->colorspace)
    CGColorSpaceRelease (self->colorspace);
  G_OBJECT_CLASS (gst_ml_osd_parent_class)->finalize (object);
}

static void
gst_ml_osd_class_init (GstMLOsdClass *klass)
{
  GObjectClass *gobject_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);
  GstBaseTransformClass *trans_class = GST_BASE_TRANSFORM_CLASS (klass);
  const GParamFlags flags = G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
      GST_PARAM_MUTABLE_PLAYING;

  GST_DEBUG_CATEGORY_INIT (gst_ml_osd_debug, "mlosd", 0,
      "MLStream on-screen display");

  gobject_class->set_property = gst_ml_osd_set_property;
  gobject_class->get_property = gst_ml_osd_get_property;
  gobject_class->finalize = gst_ml_osd_finalize;

  g_object_class_install_property (gobject_class, PROP_DISPLAY_BBOX,
      g_param_spec_boolean ("display-bbox", "Display bbox",
          "Draw object boxes", DEFAULT_DISPLAY_BBOX, flags));
  g_object_class_install_property (gobject_class, PROP_DISPLAY_TEXT,
      g_param_spec_boolean ("display-text", "Display text",
          "Draw labels (class + confidence)", DEFAULT_DISPLAY_TEXT, flags));
  g_object_class_install_property (gobject_class, PROP_BORDER_WIDTH,
      g_param_spec_double ("border-width", "Border width",
          "Line width in pixels; finer on small objects (0: no boxes)", 0.0, 32.0, DEFAULT_BORDER_WIDTH, flags));
  g_object_class_install_property (gobject_class, PROP_TEXT_SIZE,
      g_param_spec_double ("text-size", "Text size",
          "Label font size in pixels (0: to fit the picture, else at least 4)",
          0.0, 128.0, DEFAULT_TEXT_SIZE, flags));
  g_object_class_install_property (gobject_class, PROP_DISPLAY_FPS,
      g_param_spec_boolean ("display-fps", "Display FPS",
          "Per-source frame rate in the top-left corner of each frame/tile",
          DEFAULT_DISPLAY_FPS, flags));
  g_object_class_install_property (gobject_class, PROP_DISPLAY_VALUES,
      g_param_spec_boolean ("display-values", "Display values",
          "Labels show the named values of a flow (text, zone, ...) instead "
          "of the classifications", DEFAULT_DISPLAY_VALUES, flags));
  g_object_class_install_property (gobject_class, PROP_SHAPES,
      g_param_spec_string ("shapes", "Shapes",
          "Lines and zones to draw, places in 0..1 of the source's picture: "
          "[{\"type\":\"line\",\"name\":\"Gate\","
          "\"at\":{\"*\":[[0.1,0.5],[0.9,0.5]]}}]; the arrow of a line shows "
          "\"in\"", NULL, flags));
  g_object_class_install_property (gobject_class, PROP_IN_MARKS,
      g_param_spec_uint64 ("in-marks", "In marks",
          "Draw frames and objects with one of these marks (bit N: output "
          "port N of an earlier node of a flow; 0: everything)", 0,
          G_MAXUINT64, 0, flags));
  g_object_class_install_property (gobject_class, PROP_UPSTREAM,
      g_param_spec_uint64 ("upstream", "Upstream",
          "Output ports of all nodes before this one: only their values are "
          "drawn (0: every value)", 0, G_MAXUINT64, 0, flags));

  gst_element_class_add_static_pad_template (element_class, &sink_template);
  gst_element_class_add_static_pad_template (element_class, &src_template);
  gst_element_class_set_static_metadata (element_class,
      "MLStream OSD", "Filter/Effect/Video",
      "Draws object boxes and labels from MLBatchMeta (like nvdsosd)",
      "MLStream");

  trans_class->passthrough_on_same_caps = FALSE;
  trans_class->transform_ip = GST_DEBUG_FUNCPTR (gst_ml_osd_transform_ip);
  trans_class->start = GST_DEBUG_FUNCPTR (gst_ml_osd_start);
  trans_class->stop = GST_DEBUG_FUNCPTR (gst_ml_osd_stop);
}

static void
gst_ml_osd_init (GstMLOsd *self)
{
  self->display_bbox = DEFAULT_DISPLAY_BBOX;
  self->display_text = DEFAULT_DISPLAY_TEXT;
  self->border_width = DEFAULT_BORDER_WIDTH;
  self->text_size = DEFAULT_TEXT_SIZE;
  self->display_fps = DEFAULT_DISPLAY_FPS;
  self->display_values = DEFAULT_DISPLAY_VALUES;
  self->fps_stats = g_hash_table_new_full (g_direct_hash, g_direct_equal,
      NULL, g_free);
  self->colorspace = CGColorSpaceCreateWithName (kCGColorSpaceSRGB);
  gst_base_transform_set_in_place (GST_BASE_TRANSFORM (self), TRUE);
}
