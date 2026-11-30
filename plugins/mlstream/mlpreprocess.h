/*
 * Metal preprocessing for mlinfer: frame (NV12/BGRA, any size) -> model
 * input image (BGRA), letterboxed or stretched exactly as described by an
 * MLNetworkInfo, padding with a constant grey. Thread-safe: callable from
 * several workers at once.
 */
#ifndef __ML_PREPROCESS_H__
#define __ML_PREPROCESS_H__

#include <CoreVideo/CoreVideo.h>
#include <glib.h>
#include <mlstream/mlinfer.h>

G_BEGIN_DECLS

typedef struct _MLPreprocessor MLPreprocessor;

MLPreprocessor *ml_preprocessor_new (GError **error);
void ml_preprocessor_free (MLPreprocessor *p);

/* pad: 0..255 grey for the letterbox bars (Ultralytics uses 114). */
gboolean ml_preprocessor_run (MLPreprocessor *p, CVPixelBufferRef src,
    CVPixelBufferRef dst, const MLNetworkInfo *net, guint8 pad,
    GError **error);

G_END_DECLS

#endif /* __ML_PREPROCESS_H__ */
