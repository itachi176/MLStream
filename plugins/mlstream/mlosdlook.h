/*
 * mlosdlook: how mlosd draws: boxes, labels and the lines and zones of a flow.
 * Coordinates have their origin at the top left, in pixels. MLStream Studio
 * draws its test results the same way (studio, BoxLook.swift): keep the colours
 * and ml_osd_color() the same there.
 */
#ifndef __ML_OSD_LOOK_H__
#define __ML_OSD_LOOK_H__

#include <CoreText/CoreText.h>
#include <glib.h>

G_BEGIN_DECLS

typedef struct {
  gdouble size;                 /* of the text; 0: no fonts yet */
  CTFontRef strong, plain;
  CGColorRef white, dim;
} MLOsdLook;

/* A label: one or two lines of text on a dark plate, with a stripe in the
 * colour of what it belongs to. */
typedef struct _MLOsdChip MLOsdChip;

typedef enum {
  ML_OSD_TEXT_NAME,             /* strong, white */
  ML_OSD_TEXT_ID,               /* strong, in the colour of the chip */
  ML_OSD_TEXT_VALUE,            /* white */
  ML_OSD_TEXT_DIM,
} MLOsdText;

/* One colour per name, the same in every run and for every model. */
void ml_osd_color (const gchar *name, guint8 rgb[3]);
/* Of lines and zones: no object has it. */
extern const guint8 ml_osd_shape_color[3];

/* Text that can be read on a picture of this height. */
gdouble ml_osd_text_size (gdouble surface_height, gdouble picture_height);

void ml_osd_look_set_size (MLOsdLook *look, gdouble size);
void ml_osd_look_clear (MLOsdLook *look);

/* A fine outline with strong corners, inside `rect`. It stays fine on small
 * objects, whatever `width` is. */
void ml_osd_draw_box (CGContextRef ctx, CGRect rect, const guint8 rgb[3],
    gdouble width, gdouble text_size);

/* n points; a line has an arrow at its "in" side: the right one, seen from its
 * first point. */
void ml_osd_draw_shape (CGContextRef ctx, const CGPoint *p, guint n,
    gboolean line, gdouble width, gdouble text_size);

MLOsdChip *ml_osd_chip_new (const MLOsdLook *look, const guint8 rgb[3]);
/* row 0 or 1 */
void ml_osd_chip_add (MLOsdChip *chip, guint row, MLOsdText kind,
    const gchar *text);
gboolean ml_osd_chip_is_empty (const MLOsdChip *chip);
CGSize ml_osd_chip_size (MLOsdChip *chip);
void ml_osd_chip_draw (MLOsdChip *chip, CGContextRef ctx, CGPoint at);
void ml_osd_chip_free (MLOsdChip *chip);

/* Where a label of this size goes at `box`: inside `picture`, and on none of
 * `taken` (CGRect), to which it is added. FALSE: no room. */
gboolean ml_osd_place (CGSize size, CGRect box, CGRect picture, gdouble gap,
    GArray *taken, CGPoint *at);

G_END_DECLS

#endif /* __ML_OSD_LOOK_H__ */
