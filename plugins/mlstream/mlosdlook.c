#include "mlosdlook.h"

#include <math.h>

#define ROWS 2

struct _MLOsdChip {
  const MLOsdLook *look;
  CGColorRef color;
  CFMutableAttributedStringRef rows[ROWS];
  /* of ml_osd_chip_size() */
  CTLineRef lines[ROWS];
  CGFloat ascent, height;       /* of a line */
  CGSize size;
};

/* Light enough for the dark plate of a label, and for a dark picture. */
static const guint8 palette[][3] = {
  {244, 114, 182}, {34, 227, 255}, {52, 224, 161}, {125, 211, 252},
  {255, 208, 138}, {255, 143, 171}, {198, 242, 78}, {45, 212, 191},
  {232, 121, 249}, {147, 197, 253}, {253, 224, 71}, {134, 239, 172},
  {253, 164, 175}, {165, 243, 252}, {255, 122, 138}, {77, 181, 255},
};

const guint8 ml_osd_shape_color[3] = { 143, 117, 255 };

/* FNV-1a. The start value keeps common names (person, bicycle, car, bus,
 * truck, plate, ...) apart. */
void
ml_osd_color (const gchar *name, guint8 rgb[3])
{
  guint32 h = 108;
  const guint8 *c;

  for (const guint8 *p = (const guint8 *) name; *p; p++)
    h = (h ^ *p) * 16777619u;
  c = palette[(h ^ (h >> 15)) % G_N_ELEMENTS (palette)];
  rgb[0] = c[0];
  rgb[1] = c[1];
  rgb[2] = c[2];
}

static CGColorRef
new_color (const guint8 c[3], CGFloat alpha)
{
  return CGColorCreateSRGB (c[0] / 255.0, c[1] / 255.0, c[2] / 255.0, alpha);
}

/* ---- text ---------------------------------------------------------------- */

gdouble
ml_osd_text_size (gdouble surface_height, gdouble picture_height)
{
  /* smaller in a grid, but not as much as its pictures */
  return CLAMP (round (sqrt (surface_height * picture_height) / 60), 11, 48);
}

/* The font of the system, with digits of one width: numbers that change do
 * not make a label shake. */
static CTFontRef
new_font (CTFontUIFontType type, gdouble size)
{
  CTFontRef font = CTFontCreateUIFontForLanguage (type, size, NULL), digits;
  CTFontDescriptorRef old, new;
  gint feature = 6 /* kNumberSpacingType */, selector = 0 /* monospaced */;
  CFNumberRef f, s;

  if (!font)
    return CTFontCreateWithName (CFSTR ("Helvetica-Bold"), size, NULL);
  f = CFNumberCreate (NULL, kCFNumberIntType, &feature);
  s = CFNumberCreate (NULL, kCFNumberIntType, &selector);
  old = CTFontCopyFontDescriptor (font);
  new = CTFontDescriptorCreateCopyWithFeature (old, f, s);
  digits = CTFontCreateWithFontDescriptor (new, size, NULL);
  CFRelease (new);
  CFRelease (old);
  CFRelease (s);
  CFRelease (f);
  CFRelease (font);
  return digits;
}

void
ml_osd_look_clear (MLOsdLook *look)
{
  if (look->strong)
    CFRelease (look->strong);
  if (look->plain)
    CFRelease (look->plain);
  CGColorRelease (look->white);
  CGColorRelease (look->dim);
  *look = (MLOsdLook) { 0 };
}

void
ml_osd_look_set_size (MLOsdLook *look, gdouble size)
{
  if (look->size == size)
    return;
  ml_osd_look_clear (look);
  look->size = size;
  look->strong = new_font (kCTFontUIFontEmphasizedSystem, size);
  look->plain = new_font (kCTFontUIFontSystem, size);
  look->white = new_color ((guint8[3]) { 248, 250, 252 }, 1);
  look->dim = new_color ((guint8[3]) { 168, 178, 191 }, 1);
}

MLOsdChip *
ml_osd_chip_new (const MLOsdLook *look, const guint8 rgb[3])
{
  MLOsdChip *chip = g_new0 (MLOsdChip, 1);

  chip->look = look;
  chip->color = new_color (rgb, 1);
  return chip;
}

void
ml_osd_chip_add (MLOsdChip *chip, guint row, MLOsdText kind,
    const gchar *text)
{
  const MLOsdLook *look = chip->look;
  CFStringRef str = CFStringCreateWithCString (NULL, text,
      kCFStringEncodingUTF8);
  CFMutableAttributedStringRef to = chip->rows[row];
  CFRange range;

  if (!str) {                   /* not UTF-8, or cut inside a character */
    gchar *valid = g_utf8_make_valid (text, -1);
    str = CFStringCreateWithCString (NULL, valid, kCFStringEncodingUTF8);
    g_free (valid);
  }
  if (!to)
    to = chip->rows[row] = CFAttributedStringCreateMutable (NULL, 0);
  range = CFRangeMake (CFAttributedStringGetLength (to), 0);
  CFAttributedStringReplaceString (to, range, str);
  range.length = CFStringGetLength (str);
  CFAttributedStringSetAttribute (to, range, kCTFontAttributeName,
      kind == ML_OSD_TEXT_DIM || kind == ML_OSD_TEXT_VALUE ? look->plain :
      look->strong);
  CFAttributedStringSetAttribute (to, range, kCTForegroundColorAttributeName,
      kind == ML_OSD_TEXT_DIM ? look->dim :
      kind == ML_OSD_TEXT_ID ? chip->color : look->white);
  CFRelease (str);
}

gboolean
ml_osd_chip_is_empty (const MLOsdChip *chip)
{
  for (guint i = 0; i < ROWS; i++)
    if (chip->rows[i] && CFAttributedStringGetLength (chip->rows[i]) > 0)
      return FALSE;
  return TRUE;
}

static CGFloat
chip_stripe (const MLOsdChip *chip)
{
  return MAX (2, round (chip->look->size * 0.15));
}

static CGFloat
chip_pad (const MLOsdChip *chip)
{
  return round (chip->look->size * 0.35);
}

CGSize
ml_osd_chip_size (MLOsdChip *chip)
{
  CGFloat width = 0, pad = chip_pad (chip);
  guint n = 0;

  if (chip->size.width > 0)
    return chip->size;
  chip->ascent = CTFontGetAscent (chip->look->strong);
  chip->height = ceil (chip->ascent + CTFontGetDescent (chip->look->strong));
  for (guint i = 0; i < ROWS; i++) {
    if (!chip->rows[i])
      continue;
    chip->lines[i] = CTLineCreateWithAttributedString (chip->rows[i]);
    width = MAX (width, CTLineGetTypographicBounds (chip->lines[i], NULL, NULL,
            NULL));
    n++;
  }
  chip->size = CGSizeMake (ceil (chip_stripe (chip) + 2 * pad + width),
      n * chip->height + 2 * round (pad * 0.4));
  return chip->size;
}

static void
add_rounded (CGContextRef ctx, CGRect rect, CGFloat corner)
{
  CGPathRef path = CGPathCreateWithRoundedRect (rect, corner, corner, NULL);

  CGContextAddPath (ctx, path);
  CGPathRelease (path);
}

void
ml_osd_chip_draw (MLOsdChip *chip, CGContextRef ctx, CGPoint at)
{
  CGSize size = ml_osd_chip_size (chip);
  CGRect rect = { at, size };
  CGFloat stripe = chip_stripe (chip), pad = chip_pad (chip);
  CGFloat y = at.y + round (pad * 0.4) + chip->ascent;

  CGContextSaveGState (ctx);
  add_rounded (ctx, rect, round (chip->look->size * 0.2));
  CGContextClip (ctx);
  CGContextSetRGBFillColor (ctx, 0.05, 0.06, 0.08, 0.8);
  CGContextFillRect (ctx, rect);
  CGContextSetFillColorWithColor (ctx, chip->color);
  CGContextFillRect (ctx, CGRectMake (at.x, at.y, stripe, size.height));
  /* the context is flipped: text is flipped back */
  CGContextSetTextMatrix (ctx, CGAffineTransformMakeScale (1.0, -1.0));
  for (guint i = 0; i < ROWS; i++) {
    if (!chip->lines[i])
      continue;
    CGContextSetTextPosition (ctx, at.x + stripe + pad, y);
    CTLineDraw (chip->lines[i], ctx);
    y += chip->height;
  }
  CGContextRestoreGState (ctx);
}

void
ml_osd_chip_free (MLOsdChip *chip)
{
  for (guint i = 0; i < ROWS; i++) {
    if (chip->rows[i])
      CFRelease (chip->rows[i]);
    if (chip->lines[i])
      CFRelease (chip->lines[i]);
  }
  CGColorRelease (chip->color);
  g_free (chip);
}

gboolean
ml_osd_place (CGSize size, CGRect box, CGRect picture, gdouble gap,
    GArray *taken, CGPoint *at)
{
  const CGFloat left = CGRectGetMinX (box), right = CGRectGetMaxX (box) -
      size.width, above = CGRectGetMinY (box) - gap - size.height;
  const CGPoint places[] = {
    {left, above}, {right, above},
    {left, CGRectGetMaxY (box) + gap}, {right, CGRectGetMaxY (box) + gap},
    {left + gap, CGRectGetMinY (box) + gap},
  };

  for (guint i = 0; i < G_N_ELEMENTS (places); i++) {
    CGRect r = { places[i], size };
    gboolean is_free = TRUE;

    r.origin.x = round (CLAMP (r.origin.x, CGRectGetMinX (picture),
            MAX (CGRectGetMinX (picture), CGRectGetMaxX (picture) -
                size.width)));
    r.origin.y = round (r.origin.y);
    if (r.origin.y < CGRectGetMinY (picture) ||
        CGRectGetMaxY (r) > CGRectGetMaxY (picture))
      continue;
    for (guint k = 0; k < taken->len && is_free; k++)
      is_free = !CGRectIntersectsRect (r, g_array_index (taken, CGRect, k));
    if (is_free) {
      g_array_append_val (taken, r);
      *at = r.origin;
      return TRUE;
    }
  }
  return FALSE;
}

/* ---- boxes and shapes ---------------------------------------------------- */

static void
set_stroke (CGContextRef ctx, const guint8 c[3], CGFloat width)
{
  CGContextSetRGBStrokeColor (ctx, c[0] / 255.0, c[1] / 255.0, c[2] / 255.0,
      1.0);
  CGContextSetLineWidth (ctx, width);
}

/* Under a line: it can be seen on a light picture too. */
static void
set_shade (CGContextRef ctx, CGFloat width)
{
  CGContextSetRGBStrokeColor (ctx, 0, 0, 0, 0.35);
  CGContextSetLineWidth (ctx, width);
}

static void
add_corners (CGContextRef ctx, CGRect r, CGFloat length)
{
  const CGFloat x[2] = { CGRectGetMinX (r), CGRectGetMaxX (r) };
  const CGFloat y[2] = { CGRectGetMinY (r), CGRectGetMaxY (r) };

  for (guint i = 0; i < 2; i++)
    for (guint k = 0; k < 2; k++) {
      CGContextMoveToPoint (ctx, x[i], y[k] + (k ? -length : length));
      CGContextAddLineToPoint (ctx, x[i], y[k]);
      CGContextAddLineToPoint (ctx, x[i] + (i ? -length : length), y[k]);
    }
}

void
ml_osd_draw_box (CGContextRef ctx, CGRect rect, const guint8 rgb[3],
    gdouble width, gdouble text_size)
{
  /* whole pixels: a fine line is sharp */
  CGFloat x = round (CGRectGetMinX (rect)), y = round (CGRectGetMinY (rect));
  CGFloat w = MAX (round (CGRectGetMaxX (rect)) - x, 1);
  CGFloat h = MAX (round (CGRectGetMaxY (rect)) - y, 1);
  CGFloat side = MIN (w, h);
  CGFloat strong = MAX (1, round (MIN (width * 1.5, side / 14)));
  CGFloat fine = MAX (1, round (MIN (width, strong) / 2));
  CGFloat length = MIN (side * 0.25, MAX (text_size * 1.5, strong * 3));

  rect = CGRectMake (x, y, w, h);
  if (side <= 2 * strong) {     /* nothing would be left inside */
    CGContextSetRGBFillColor (ctx, rgb[0] / 255.0, rgb[1] / 255.0,
        rgb[2] / 255.0, 1.0);
    CGContextFillRect (ctx, rect);
    return;
  }
  set_shade (ctx, 1);
  CGContextStrokeRect (ctx, CGRectInset (rect, -0.5, -0.5));
  set_stroke (ctx, rgb, fine);
  CGContextStrokeRect (ctx, CGRectInset (rect, fine / 2, fine / 2));
  if (strong > fine) {
    set_stroke (ctx, rgb, strong);
    add_corners (ctx, CGRectInset (rect, strong / 2, strong / 2), length);
    CGContextStrokePath (ctx);
  }
}

static void
add_points (CGContextRef ctx, const CGPoint *p, guint n, gboolean line)
{
  CGContextAddLines (ctx, p, n);
  if (!line)
    CGContextClosePath (ctx);
}

void
ml_osd_draw_shape (CGContextRef ctx, const CGPoint *p, guint n,
    gboolean line, gdouble width, gdouble text_size)
{
  const guint8 *c = ml_osd_shape_color;

  width = MAX (width, 1);
  CGContextSaveGState (ctx);
  CGContextSetLineJoin (ctx, kCGLineJoinRound);
  CGContextSetRGBFillColor (ctx, c[0] / 255.0, c[1] / 255.0, c[2] / 255.0,
      0.14);
  if (!line) {
    add_points (ctx, p, n, line);
    CGContextFillPath (ctx);
  }
  set_shade (ctx, width + 2);
  add_points (ctx, p, n, line);
  CGContextStrokePath (ctx);
  set_stroke (ctx, c, width);
  add_points (ctx, p, n, line);
  CGContextStrokePath (ctx);

  CGContextSetRGBFillColor (ctx, c[0] / 255.0, c[1] / 255.0, c[2] / 255.0, 1);
  if (line) {
    CGFloat dx = p[1].x - p[0].x, dy = p[1].y - p[0].y, len = hypot (dx, dy);
    CGFloat mx = (p[0].x + p[1].x) / 2, my = (p[0].y + p[1].y) / 2;
    CGFloat l = text_size * 0.9 + width, half = l * 0.55;

    if (len >= 1.0) {
      dx /= len;
      dy /= len;
      CGContextMoveToPoint (ctx, mx - dy * l, my + dx * l);
      CGContextAddLineToPoint (ctx, mx + dx * half, my + dy * half);
      CGContextAddLineToPoint (ctx, mx - dx * half, my - dy * half);
      CGContextFillPath (ctx);
    }
  }
  for (guint i = 0; i < n; i++) {       /* its points, as in the editor */
    CGFloat r = width + text_size * 0.1;
    CGContextFillEllipseInRect (ctx, CGRectMake (p[i].x - r, p[i].y - r, 2 * r,
            2 * r));
  }
  CGContextRestoreGState (ctx);
}
