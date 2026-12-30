/*
 * Small helpers shared by the elements, the tools and the bindings.
 */
#ifndef __ML_UTIL_H__
#define __ML_UTIL_H__

#include <glib.h>

G_BEGIN_DECLS

/* Camera addresses often carry a password. Copy of a URI, or of any text with
 * URIs in it, that can be shown and logged: each password becomes ***.
 *
 *   rtsp://admin:secret@10.0.0.5/ch1     rtsp://admin:***@10.0.0.5/ch1
 *   rtsp://10.0.0.5/ch1?password=secret  rtsp://10.0.0.5/ch1?password=***
 *
 * NULL gives NULL. Free with g_free (). */
gchar *ml_hide_passwords (const gchar *text);

G_END_DECLS

#endif /* __ML_UTIL_H__ */
