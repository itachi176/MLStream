/*
 * Keeps a live camera's timestamps in step with the pipeline clock.
 *
 * The camera counts time with its own clock, which never runs at exactly our
 * speed. Used as they are, its timestamps drift away: with a slow camera
 * every frame ends up late, and a display has all of them dropped (QoS: the
 * camera is gone for good); with a fast one they wait longer and longer in
 * the queues. Good clocks take hours to get there; cameras that just count
 * frames ("25 fps" that are really 24.8) take a minute.
 *
 * What is compared is the time each frame arrives from the network with its
 * timestamp. Single frames are delayed by the network, so the most punctual
 * one of a window counts; while it is less than the tolerance off, the
 * timestamps are left exactly as the camera made them. Then:
 *   - late frames: the timestamps move forward at once;
 *   - early frames: they move back slowly (playing a little faster), as only
 *     latency is at stake. The same takes back the delay of a stream that
 *     starts with a burst (servers that send the last keyframe first);
 *   - a camera that sets its clock (its timestamps jump by seconds): the
 *     first frame after the jump is taken as on time.
 * The order of the frames never changes, B-frames included.
 *
 * No GStreamer objects in here, so it can be tested on its own.
 */
#ifndef __ML_CLOCK_DRIFT_H__
#define __ML_CLOCK_DRIFT_H__

#include <gst/gst.h>

G_BEGIN_DECLS

typedef struct {
  gboolean started;
  gint64 correction;            /* added to the camera's timestamps */
  gint64 error;                 /* > 0: late, to correct with the next frame;
                                 * < 0: early, being taken back */
  gint64 top;                   /* highest camera timestamp so far... */
  gint64 top_out;               /* ...as corrected */
  gint64 top_arrival;           /* ...and when it arrived */
  gint64 prev_top;              /* highest one before that frame */
  /* window */
  gint64 start;
  guint n;
  gint64 min_late;              /* lateness of its most punctual frame */
} MLClockDrift;

/* New connection. */
void ml_clock_drift_reset (MLClockDrift *d);

/* One frame, in decoding order: `pts` is the camera's timestamp, `arrival`
 * when the frame came in (-1: unknown), both as running time in ns. The
 * camera's can be negative: a clock set back to before the connection.
 * Returns the timestamp to use, never negative. */
gint64 ml_clock_drift_correct (MLClockDrift *d, gint64 pts, gint64 arrival);

G_END_DECLS

#endif /* __ML_CLOCK_DRIFT_H__ */
