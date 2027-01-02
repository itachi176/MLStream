/*
 * Where the two lines of text of an object are, like those on the plate of a
 * motorbike: see mltextrows.h.
 */
#include "mltextrows.h"

/* The brightness of a part of the image; of BGRA the green, which is most of
 * it. */
typedef struct {
  const guint8 *data;
  gsize stride, step;
  guint x0, x1, y0, y1;         /* first and last */
} Luma;

#define AT(l, x, y) (l)->data[(y) * (l)->stride + (x) * (l)->step]

static gboolean
luma_of (CVPixelBufferRef src, gfloat x0, gfloat y0, gfloat x1, gfloat y1,
    Luma *l)
{
  l->x0 = (guint) x0;
  l->x1 = (guint) x1;
  l->y0 = (guint) y0;
  l->y1 = (guint) y1;
  if (CVPixelBufferIsPlanar (src)) {
    l->data = CVPixelBufferGetBaseAddressOfPlane (src, 0);
    l->stride = CVPixelBufferGetBytesPerRowOfPlane (src, 0);
    l->step = 1;
  } else {
    l->data = CVPixelBufferGetBaseAddress (src);
    l->stride = CVPixelBufferGetBytesPerRow (src);
    l->step = 4;
    l->data += l->data ? 1 : 0;
  }
  return l->data && l->x1 < CVPixelBufferGetWidth (src) &&
      l->y1 < CVPixelBufferGetHeight (src) && l->x1 >= l->x0 + 4 &&
      l->y1 >= l->y0 + 1;
}

/* Where to cut between two lines of text, from the top of roi. The box is
 * seldom exact, and on a plate that is 30 pixels high half of it is soon in
 * the lower line. Between the lines the brightness changes least along x. */
static gfloat
find_gap (CVPixelBufferRef src, const MLRect *roi)
{
  gfloat right = roi->left + roi->width, half = roi->height / 2;
  guint64 least = G_MAXUINT64, most = 0, *change, empty;
  guint n, first = 0, last;
  Luma l;

  if (!luma_of (src, roi->left + roi->width * 0.1f, roi->top + roi->height *
          0.35f, right - roi->width * 0.1f, roi->top + roi->height * 0.65f,
          &l))
    return half;
  n = l.y1 - l.y0 + 1;
  change = g_new0 (guint64, n);
  for (guint i = 0; i < n; i++) {
    for (guint x = l.x0; x < l.x1; x++)
      change[i] += (guint64) ABS (AT (&l, x + 1, l.y0 + i) - AT (&l, x,
              l.y0 + i));
    least = MIN (least, change[i]);
    most = MAX (most, change[i]);
  }
  /* the middle of the first run of rows that are about as empty */
  empty = least + (most - least) / 8;
  if (most > 2 * least) {
    while (change[first] > empty)
      first++;
    for (last = first; last + 1 < n && change[last + 1] <= empty;)
      last++;
    half = l.y0 + (first + last + 1) / 2.0f - roi->top;
  }
  g_free (change);
  return half;
}

/* Makes the box of one line as wide as its text. The model learned from such
 * pictures: of the "51F" in the middle of a wide plate it often reads
 * nothing. The edges of the plate are not text. */
static void
fit_to_text (CVPixelBufferRef src, MLRect *line)
{
  gfloat edge = line->width * 0.07f, pad = line->height * 0.2f;
  gfloat right = line->left + line->width;
  guint count[256] = { 0 }, half, seen = 0, paper = 0, most = 0, first = 0,
      last = 0;
  guint8 *off;                  /* per column: how far from the paper */
  Luma l;

  if (!luma_of (src, line->left + edge, line->top + line->height / 4,
          right - edge, line->top + line->height * 0.75f, &l))
    return;
  for (guint y = l.y0; y <= l.y1; y++)
    for (guint x = l.x0; x <= l.x1; x++)
      count[AT (&l, x, y)]++;
  half = (l.y1 - l.y0 + 1) * (l.x1 - l.x0 + 1) / 2;
  while ((seen += count[paper]) <= half)
    paper++;
  off = g_new0 (guint8, l.x1 - l.x0 + 1);
  for (guint y = l.y0; y <= l.y1; y++)
    for (guint x = l.x0; x <= l.x1; x++) {
      guint d = (guint) ABS (AT (&l, x, y) - (gint) paper);
      off[x - l.x0] = MAX (off[x - l.x0], d);
      most = MAX (most, d);
    }
  if (most >= 24) {             /* or there is nothing to see */
    gfloat x0, x1;

    for (first = 0; off[first] <= most * 0.4f;)
      first++;
    for (last = l.x1 - l.x0; off[last] <= most * 0.4f;)
      last--;
    x0 = MAX (line->left, l.x0 + first - pad);
    x1 = MIN (right, l.x0 + last + 1 + pad);
    if (x1 - x0 >= line->height / 4) {
      line->left = x0;
      line->width = x1 - x0;
    }
  }
  g_free (off);
}

void
ml_text_rows_find (CVPixelBufferRef src, const MLRect *roi, MLRect rows[2])
{
  OSType format = CVPixelBufferGetPixelFormatType (src);
  gboolean see = (format == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange ||
      format == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange ||
      format == kCVPixelFormatType_32BGRA) &&
      CVPixelBufferLockBaseAddress (src, kCVPixelBufferLock_ReadOnly) ==
      kCVReturnSuccess;
  gfloat gap = see ? find_gap (src, roi) : roi->height / 2;

  rows[0] = rows[1] = *roi;
  rows[0].height = gap;
  rows[1].top += gap;
  rows[1].height -= gap;
  if (!see)
    return;
  fit_to_text (src, &rows[0]);
  fit_to_text (src, &rows[1]);
  CVPixelBufferUnlockBaseAddress (src, kCVPixelBufferLock_ReadOnly);
}
