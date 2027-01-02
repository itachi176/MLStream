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
 * the CPU only touches the pixels it draws) + CoreText for labels.
 * One colour per class id; tracked objects (mltracker) are labelled
 * "class #id confidence".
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
#define DEFAULT_TEXT_SIZE 12.0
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

/* Distinct, bright colours; class k uses palette[k % N]. */
static const guint8 palette[][3] = {
  {255, 56, 56}, {255, 157, 151}, {255, 112, 31}, {255, 178, 29},
  {207, 210, 49}, {72, 249, 10}, {146, 204, 23}, {61, 219, 134},
  {26, 147, 52}, {0, 212, 187}, {44, 153, 168}, {0, 194, 255},
  {52, 69, 147}, {100, 115, 255}, {0, 24, 236}, {132, 56, 255},
  {82, 0, 133}, {203, 56, 255}, {255, 149, 200}, {255, 55, 199},
};

void ml_osd_class_color (gint class_id, guint8 rgb[3]);

/* Exposed for tests: the colour mlosd uses for a class. */
void
ml_osd_class_color (gint class_id, guint8 rgb[3])
{
  guint n = G_N_ELEMENTS (palette);
  guint i = class_id < 0 ? 0 : (guint) class_id % n;
  rgb[0] = palette[i][0];
  rgb[1] = palette[i][1];
  rgb[2] = palette[i][2];
}

static void
set_rgb (CGContextRef ctx, const guint8 c[3], gboolean fill)
{
  if (fill)
    CGContextSetRGBFillColor (ctx, c[0] / 255.0, c[1] / 255.0, c[2] / 255.0,
        1.0);
  else
    CGContextSetRGBStrokeColor (ctx, c[0] / 255.0, c[1] / 255.0, c[2] / 255.0,
        1.0);
}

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

/* The values that the nodes before this one left on an object: a result of a
 * model as "30A12345 0.97", the rest as "speed: 3.5". */
static void
append_values (GString *text, const MLObjectMeta *o, guint64 upstream)
{
  guint n = ml_object_meta_get_num_values (o);

  for (guint i = 0; i < n; i++) {
    MLValue v, last;

    ml_object_meta_get_nth_value (o, i, &v);
    /* one per name: the one that a node would get */
    if (v.type == ML_VALUE_IMAGE || g_quark_to_string (v.name)[0] == '.' ||
        (upstream && !(upstream &
                ML_PORT_MASK (v.node))) || !ml_object_meta_get_value (o,
            v.name, upstream, &last) || last.node != v.node)
      continue;
    if (v.type == ML_VALUE_NUMBER)
      g_string_append_printf (text, " | %s: %g", g_quark_to_string (v.name),
          v.number);
    else if (v.score >= 0 && v.score < 1.0f)
      g_string_append_printf (text, " | %s %.2f", v.text, v.score);
    else
      g_string_append_printf (text, " | %s: %s", g_quark_to_string (v.name),
          v.text);
  }
}

/* Label: filled box in the class colour above the object's top-left
 * corner (inside the box when there is no room above), black text. */
static void
draw_label (GstMLOsd *self, CGContextRef ctx, const MLObjectMeta *o,
    const guint8 color[3], guint surf_w, const DrawOptions *opt)
{
  gchar text[4 * ML_MAX_LABEL_SIZE];
  CFStringRef str;
  CFAttributedStringRef astr;
  CFMutableDictionaryRef attrs;
  CTLineRef line;
  CGFloat ascent, descent, leading, tw;
  CGFloat pad = 2.0, x, y, h;

  gchar name[ML_MAX_LABEL_SIZE];

  if (o->label[0])
    g_strlcpy (name, o->label, sizeof (name));
  else
    g_snprintf (name, sizeof (name), "%d", o->class_id);
  if (o->object_id != ML_UNTRACKED_OBJECT_ID)    /* mltracker */
    g_snprintf (text, sizeof (text), "%s #%" G_GUINT64_FORMAT " %.2f", name,
        o->object_id, o->confidence);
  else
    g_snprintf (text, sizeof (text), "%s %.2f", name, o->confidence);
  if (opt->values) {
    GString *s = g_string_new (text);
    append_values (s, o, opt->upstream);
    g_strlcpy (text, s->str, sizeof (text));
    g_string_free (s, TRUE);
  }
  /* secondary classifiers: "car #3 0.91 | minivan 0.72" (in a flow their
   * results are values) */
  for (guint i = 0; !opt->values &&
      i < ml_object_meta_get_num_classifications (o); i++) {
    const MLClassification *c = ml_object_meta_get_classification (o, i);
    gsize len = strlen (text);
    if (c->label[0])
      g_snprintf (text + len, sizeof (text) - len, " | %s %.2f", c->label,
          c->confidence);
    else
      g_snprintf (text + len, sizeof (text) - len, " | %d %.2f", c->class_id,
          c->confidence);
  }

  str = CFStringCreateWithCString (kCFAllocatorDefault, text,
      kCFStringEncodingUTF8);
  if (!str) {                   /* not UTF-8, or cut inside a character */
    gchar *valid = g_utf8_make_valid (text, -1);
    str = CFStringCreateWithCString (kCFAllocatorDefault, valid,
        kCFStringEncodingUTF8);
    g_free (valid);
  }
  attrs = CFDictionaryCreateMutable (kCFAllocatorDefault, 2,
      &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  CFDictionarySetValue (attrs, kCTFontAttributeName, self->font);
  CFDictionarySetValue (attrs, kCTForegroundColorFromContextAttributeName,
      kCFBooleanTrue);
  astr = CFAttributedStringCreate (kCFAllocatorDefault, str, attrs);
  line = CTLineCreateWithAttributedString (astr);

  tw = CTLineGetTypographicBounds (line, &ascent, &descent, &leading);
  h = ascent + descent + 2 * pad;
  x = MIN (o->rect.left, MAX (0.0, surf_w - tw - 2 * pad));
  y = o->rect.top - h;
  if (y < 0)
    y = o->rect.top;            /* no room above: inside the box */

  set_rgb (ctx, color, TRUE);
  CGContextFillRect (ctx, CGRectMake (x, y, tw + 2 * pad, h));

  /* Context is flipped (top-left origin); text must be flipped back. */
  CGContextSetRGBFillColor (ctx, 0, 0, 0, 1);
  CGContextSetTextMatrix (ctx, CGAffineTransformMakeScale (1.0, -1.0));
  CGContextSetTextPosition (ctx, x + pad, y + pad + ascent);
  CTLineDraw (line, ctx);

  CFRelease (line);
  CFRelease (astr);
  CFRelease (attrs);
  CFRelease (str);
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

/* White text on a translucent dark box with its top-left at (x, y). */
static void
draw_text_box (GstMLOsd *self, CGContextRef ctx, const gchar *text,
    CGFloat x, CGFloat y)
{
  CFStringRef str = CFStringCreateWithCString (kCFAllocatorDefault, text,
      kCFStringEncodingUTF8);
  CFMutableDictionaryRef attrs = CFDictionaryCreateMutable (kCFAllocatorDefault,
      2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  CFAttributedStringRef astr;
  CTLineRef line;
  CGFloat ascent, descent, leading, tw, pad = 3.0;

  CFDictionarySetValue (attrs, kCTFontAttributeName, self->font);
  CFDictionarySetValue (attrs, kCTForegroundColorFromContextAttributeName,
      kCFBooleanTrue);
  astr = CFAttributedStringCreate (kCFAllocatorDefault, str, attrs);
  line = CTLineCreateWithAttributedString (astr);
  tw = CTLineGetTypographicBounds (line, &ascent, &descent, &leading);

  CGContextSetRGBFillColor (ctx, 0, 0, 0, 0.6);
  CGContextFillRect (ctx, CGRectMake (x, y, tw + 2 * pad,
          ascent + descent + 2 * pad));
  CGContextSetRGBFillColor (ctx, 1, 1, 1, 1);
  CGContextSetTextMatrix (ctx, CGAffineTransformMakeScale (1.0, -1.0));
  CGContextSetTextPosition (ctx, x + pad, y + pad + ascent);
  CTLineDraw (line, ctx);

  CFRelease (line);
  CFRelease (astr);
  CFRelease (attrs);
  CFRelease (str);
}

static void
draw_frame_fps (GstMLOsd *self, CGContextRef ctx, const MLFrameMeta *f,
    const MLOsdFps *st)
{
  gchar text[64];
  gboolean whole = f->surface_rect.width <= 0 || f->surface_rect.height <= 0;
  CGFloat x = whole ? 0 : f->surface_rect.left;
  CGFloat y = whole ? 0 : f->surface_rect.top;

  if (st->fps < 0)
    g_snprintf (text, sizeof (text), "src %u  -- fps", f->source_id);
  else
    g_snprintf (text, sizeof (text), "src %u  %.1f fps", f->source_id,
        st->fps);
  draw_text_box (self, ctx, text, x + 4, y + 4);
}

/* " in 3", if the frame has this number. */
static void
append_total (GString *text, const MLFrameMeta *f, GQuark name,
    guint64 upstream, const gchar *what)
{
  MLValue v;

  if (name && ml_frame_meta_get_value (f, name, upstream, &v) &&
      v.type == ML_VALUE_NUMBER)
    g_string_append_printf (text, "%s%g", what, v.number);
}

static void
draw_shape (GstMLOsd *self, CGContextRef ctx, const MLFrameMeta *f,
    const MLOsdShape *s, const DrawOptions *opt)
{
  guint n;
  const MLFlowPoint *p = ml_flow_places_get (s->at, f->source_id, &n);
  MLFlowPoint a, b;
  CGFloat width = MAX (opt->border, 1.0) * 1.5, top;
  GString *text;

  if (!p)
    return;
  a = b = ml_flow_point_to_frame (f, p[0]);
  top = a.y;
  CGContextBeginPath (ctx);
  CGContextMoveToPoint (ctx, a.x, a.y);
  for (guint i = 1; i < n; i++) {
    b = ml_flow_point_to_frame (f, p[i]);
    CGContextAddLineToPoint (ctx, b.x, b.y);
  }
  CGContextSetLineWidth (ctx, width);
  if (s->line) {
    /* an arrow in the middle, from left to right as seen from the first
     * point: "in" */
    CGFloat dx = b.x - a.x, dy = b.y - a.y, len = hypot (dx, dy);
    CGFloat mx = (a.x + b.x) / 2, my = (a.y + b.y) / 2, l = 8 * width;

    CGContextSetRGBStrokeColor (ctx, 1.0, 0.8, 0.0, 1.0);
    if (len >= 1.0) {
      dx /= len;
      dy /= len;
      CGContextMoveToPoint (ctx, mx, my);
      CGContextAddLineToPoint (ctx, mx - dy * l, my + dx * l);
      CGContextMoveToPoint (ctx, mx - dy * l * 0.6 - dx * l * 0.3,
          my + dx * l * 0.6 - dy * l * 0.3);
      CGContextAddLineToPoint (ctx, mx - dy * l, my + dx * l);
      CGContextAddLineToPoint (ctx, mx - dy * l * 0.6 + dx * l * 0.3,
          my + dx * l * 0.6 + dy * l * 0.3);
    }
    CGContextStrokePath (ctx);
  } else {
    CGContextClosePath (ctx);
    CGContextSetRGBStrokeColor (ctx, 0.0, 0.8, 1.0, 1.0);
    CGContextSetRGBFillColor (ctx, 0.0, 0.8, 1.0, 0.15);
    CGContextDrawPath (ctx, kCGPathFillStroke);
  }
  if (!opt->text)
    return;
  text = g_string_new (s->name);
  append_total (text, f, s->in, opt->upstream, s->line ? "  in " : ": ");
  append_total (text, f, s->out, opt->upstream, "  out ");
  if (text->len)
    draw_text_box (self, ctx, text->str, a.x + width, top + width);
  g_string_free (text, TRUE);
}

static gboolean
frame_came_in (const MLFrameMeta *f, const DrawOptions *opt)
{
  return !opt->in_marks || ml_frame_meta_has_mark (f, opt->in_marks);
}

static void
draw_frame_objects (GstMLOsd *self, CGContextRef ctx, const MLFrameMeta *f,
    const DrawOptions *opt, guint surf_w)
{
  gdouble border = opt->border;

  for (guint k = 0; k < ml_frame_meta_get_num_objects (f); k++) {
    const MLObjectMeta *o = ml_frame_meta_get_object (f, k);
    guint8 color[3];

    if (opt->in_marks && !ml_object_meta_has_mark (o, opt->in_marks))
      continue;
    ml_osd_class_color (o->class_id, color);
    if (opt->bbox && border > 0) {
      set_rgb (ctx, color, FALSE);
      CGContextSetLineWidth (ctx, border);
      /* stroke inside the box so it stays within the object */
      CGContextStrokeRect (ctx, CGRectInset (CGRectMake (o->rect.left,
                  o->rect.top, o->rect.width, o->rect.height), border / 2,
              border / 2));
    }
    if (opt->text)
      draw_label (self, ctx, o, color, surf_w, opt);
  }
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

  if ((opt->text || opt->fps) && (!self->font ||
          self->font_size != opt->size)) {
    if (self->font)
      CFRelease (self->font);
    self->font = CTFontCreateWithName (CFSTR ("Helvetica-Bold"), opt->size,
        NULL);
    self->font_size = opt->size;
  }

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
      if (f->batch_id != surface)
        continue;
      if (frame_came_in (f, opt)) {
        for (guint k = 0; opt->shapes && k < opt->shapes->len; k++)
          draw_shape (self, ctx, f, g_ptr_array_index (opt->shapes, k), opt);
        draw_frame_objects (self, ctx, f, opt, (guint) w);
      }
      if (opt->fps && i < ML_MAX_BATCH_SIZE)
        draw_frame_fps (self, ctx, f, frame_fps[i]);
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

  if (self->font)
    CFRelease (self->font);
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
          "Box line width in pixels", 0.0, 32.0, DEFAULT_BORDER_WIDTH, flags));
  g_object_class_install_property (gobject_class, PROP_TEXT_SIZE,
      g_param_spec_double ("text-size", "Text size", "Label font size",
          4.0, 128.0, DEFAULT_TEXT_SIZE, flags));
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
