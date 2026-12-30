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
 */
#include "gstmlosd.h"

#include <string.h>

#include <mlstream/mlbatchmeta.h>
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
};

#define DEFAULT_DISPLAY_BBOX TRUE
#define DEFAULT_DISPLAY_TEXT TRUE
#define DEFAULT_BORDER_WIDTH 2.0
#define DEFAULT_TEXT_SIZE 12.0
#define DEFAULT_DISPLAY_FPS FALSE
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

/* Label: filled box in the class colour above the object's top-left
 * corner (inside the box when there is no room above), black text. */
static void
draw_label (GstMLOsd *self, CGContextRef ctx, const MLObjectMeta *o,
    const guint8 color[3], guint surf_w)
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
  /* secondary classifiers: "car #3 0.91 | minivan 0.72" */
  for (guint i = 0; i < ml_object_meta_get_num_classifications (o); i++) {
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

static void
draw_frame_objects (GstMLOsd *self, CGContextRef ctx, const MLFrameMeta *f,
    gboolean bbox, gboolean text, gdouble border, guint surf_w)
{
  for (guint k = 0; k < ml_frame_meta_get_num_objects (f); k++) {
    const MLObjectMeta *o = ml_frame_meta_get_object (f, k);
    guint8 color[3];

    ml_osd_class_color (o->class_id, color);
    if (bbox && border > 0) {
      set_rgb (ctx, color, FALSE);
      CGContextSetLineWidth (ctx, border);
      /* stroke inside the box so it stays within the object */
      CGContextStrokeRect (ctx, CGRectInset (CGRectMake (o->rect.left,
                  o->rect.top, o->rect.width, o->rect.height), border / 2,
              border / 2));
    }
    if (text)
      draw_label (self, ctx, o, color, surf_w);
  }
}

static GstFlowReturn
gst_ml_osd_transform_ip (GstBaseTransform *trans, GstBuffer *buf)
{
  GstMLOsd *self = GST_ML_OSD (trans);
  MLBatchMeta *batch = ml_buffer_get_batch_meta (buf);
  gboolean bbox, text, fps;
  gdouble border, size;
  guint n_mem;
  const MLOsdFps *frame_fps[ML_MAX_BATCH_SIZE] = { NULL };
  gint64 now = g_get_monotonic_time ();

  if (!batch)
    return GST_FLOW_OK;

  GST_OBJECT_LOCK (self);
  bbox = self->display_bbox;
  text = self->display_text;
  border = self->border_width;
  size = self->text_size;
  fps = self->display_fps;
  GST_OBJECT_UNLOCK (self);

  /* Count every frame, drawn or not, so the rate is right when toggled. */
  for (guint i = 0; i < ml_batch_meta_get_num_frames (batch) &&
      i < ML_MAX_BATCH_SIZE; i++)
    frame_fps[i] = fps_tick (self, ml_batch_meta_get_frame (batch, i), now);

  if ((text || fps) && (!self->font || self->font_size != size)) {
    if (self->font)
      CFRelease (self->font);
    self->font = CTFontCreateWithName (CFSTR ("Helvetica-Bold"), size, NULL);
    self->font_size = size;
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
          (fps || ml_frame_meta_get_num_objects (f) > 0);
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
      draw_frame_objects (self, ctx, f, bbox, text, border, (guint) w);
      if (fps && i < ML_MAX_BATCH_SIZE)
        draw_frame_fps (self, ctx, f, frame_fps[i]);
    }

    CGContextFlush (ctx);
    CGContextRelease (ctx);
    CVPixelBufferUnlockBaseAddress (pb, 0);
  }

  return GST_FLOW_OK;
}

/* ------------------------------------------------------------------------ */

static void
gst_ml_osd_set_property (GObject *object, guint prop_id, const GValue *value,
    GParamSpec *pspec)
{
  GstMLOsd *self = GST_ML_OSD (object);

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

  gst_element_class_add_static_pad_template (element_class, &sink_template);
  gst_element_class_add_static_pad_template (element_class, &src_template);
  gst_element_class_set_static_metadata (element_class,
      "MLStream OSD", "Filter/Effect/Video",
      "Draws object boxes and labels from MLBatchMeta (like nvdsosd)",
      "MLStream");

  trans_class->passthrough_on_same_caps = FALSE;
  trans_class->transform_ip = GST_DEBUG_FUNCPTR (gst_ml_osd_transform_ip);
}

static void
gst_ml_osd_init (GstMLOsd *self)
{
  self->display_bbox = DEFAULT_DISPLAY_BBOX;
  self->display_text = DEFAULT_DISPLAY_TEXT;
  self->border_width = DEFAULT_BORDER_WIDTH;
  self->text_size = DEFAULT_TEXT_SIZE;
  self->display_fps = DEFAULT_DISPLAY_FPS;
  self->fps_stats = g_hash_table_new_full (g_direct_hash, g_direct_equal,
      NULL, g_free);
  self->colorspace = CGColorSpaceCreateWithName (kCGColorSpaceSRGB);
  gst_base_transform_set_in_place (GST_BASE_TRANSFORM (self), TRUE);
}
