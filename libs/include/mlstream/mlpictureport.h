/*
 * Pictures from one process to another: from mlstream-host, where a flow
 * runs, to the application that shows them. They travel as IOSurfaces over a
 * Mach port, so nothing is copied.
 *
 *   the application                          the process with the flow
 *   port = ml_picture_port_listen (...)
 *   ml_picture_port_get_name (port)  --->    ml_picture_port_connect (name)
 *   func (about, picture)            <---    ml_picture_port_send (...)
 *
 * The name is good for one user's session and hard to guess.
 */
#ifndef __ML_PICTURE_PORT_H__
#define __ML_PICTURE_PORT_H__

#include <CoreVideo/CoreVideo.h>
#include <glib.h>

G_BEGIN_DECLS

typedef struct _MLPicturePort MLPicturePort;

typedef enum {
  ML_PICTURE_SHOW,              /* what Show shows */
  ML_PICTURE_FRAME,             /* of a source, nothing drawn on it */
  ML_PICTURE_PROBE,             /* the answer to "what is in this video?" */
} MLPictureKind;

/* The same in both processes: only add to the end, and raise
 * ML_PICTURE_PORT_VERSION. */
#define ML_PICTURE_PORT_VERSION 1
typedef struct {
  guint32 version;              /* filled in by ml_picture_port_send () */
  guint32 kind;                 /* MLPictureKind */
  guint64 run;                  /* number of the command that asked for it */
  guint64 image;                /* as in the `rows` of a flow */
  gdouble video_time;           /* seconds; -1: unknown */
  guint32 source;
  guint32 width, height;        /* of the source; the picture may be smaller */
  guint32 reserved;
} MLPictureAbout;

/* From a thread of its own. Retain the picture to keep it: until it is
 * released, the other process does not draw over it. */
typedef void (*MLPictureFunc) (const MLPictureAbout *about,
    CVPixelBufferRef picture, gpointer data);

MLPicturePort *ml_picture_port_listen (MLPictureFunc func, gpointer data,
    GError **error);
const gchar *ml_picture_port_get_name (MLPicturePort *port);

MLPicturePort *ml_picture_port_connect (const gchar *name, GError **error);
/* wait: for room, when the other side is slow (at most 5 s); else the picture
 * is dropped. FALSE: dropped, or nobody listens any more. */
gboolean ml_picture_port_send (MLPicturePort *port,
    const MLPictureAbout *about, CVPixelBufferRef picture, gboolean wait);

/* Of either side. After it returns `func` is not called any more; not from
 * `func`. */
void ml_picture_port_free (MLPicturePort *port);

G_END_DECLS

#endif /* __ML_PICTURE_PORT_H__ */
