/*
 * Two lines of text on one object (text-rows=2|auto of mlinfer): cuts the box
 * between the lines, and each line close to its text. Looks at the brightness
 * of the image only; an image that is not NV12 or BGRA is cut into two
 * halves.
 */
#ifndef ML_TEXT_ROWS_H
#define ML_TEXT_ROWS_H

#include <CoreVideo/CoreVideo.h>
#include <glib.h>
#include <mlstream/mlbatchmeta.h>

G_BEGIN_DECLS

/* rows: the upper and the lower line, inside roi (in pixels of src). */
void ml_text_rows_find (CVPixelBufferRef src, const MLRect *roi,
    MLRect rows[2]);

G_END_DECLS

#endif
