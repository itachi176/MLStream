/*
 * Camera clock -> pipeline clock, see mlclockdrift.h.
 */
#include "mlclockdrift.h"

/* How far the timestamps may be off before they are touched. Sinks accept a
 * frame that is 20 ms late, on top of the pipeline's latency. */
#define TOLERANCE (20 * (gint64) GST_MSECOND)
/* Long enough to contain a frame the network did not delay. */
#define WINDOW ((gint64) GST_SECOND / 2)
#define WINDOW_MIN_FRAMES 8
/* Early frames: play at most 1/20 (5 %) faster. */
#define MAX_SPEEDUP 20
/* Timestamps that move this much more than time did, or back: the camera set
 * its clock. */
#define JUMP ((gint64) GST_SECOND)

void
ml_clock_drift_reset (MLClockDrift *d)
{
  *d = (MLClockDrift) { 0 };
}

static void
restart (MLClockDrift *d, gint64 pts, gint64 arrival)
{
  d->started = TRUE;
  d->error = 0;
  d->n = 0;
  d->top = pts;
  d->top_arrival = arrival;
  d->prev_top = pts;
}

static gboolean
clock_was_set (const MLClockDrift *d, gint64 pts, gint64 arrival)
{
  if (pts > d->top)
    return pts - d->top > arrival - d->top_arrival + JUMP;
  /* B-frames go back too, but not past the reference frame before theirs */
  return pts <= d->prev_top && d->top - pts > JUMP;
}

gint64
ml_clock_drift_correct (MLClockDrift *d, gint64 pts, gint64 arrival)
{
  gint64 late, step;

  if (arrival < 0)
    return MAX (pts + d->correction, 0);

  late = arrival - pts;
  if (!d->started) {
    restart (d, pts, arrival);
  } else if (clock_was_set (d, pts, arrival)) {
    /* on time, but never before a frame that is already out */
    d->correction = MAX (late, d->top_out + 1 - pts);
    restart (d, pts, arrival);
  } else if (pts > d->top) {
    /* Changing the correction only here keeps the order: the B-frames that
     * follow, displayed before this frame, get the same one. */
    if (d->error > 0) {
      step = d->error;
    } else {
      step = (pts - d->top) / MAX_SPEEDUP;
      step = -MIN (step, -d->error);
    }
    d->correction += step;
    d->error -= step;
    d->prev_top = d->top;
    d->top = pts;
    d->top_arrival = arrival;
  }
  if (pts == d->top)
    d->top_out = pts + d->correction;

  if (d->n++ == 0) {
    d->start = arrival;
    d->min_late = late;
  }
  d->min_late = MIN (d->min_late, late);
  if (d->n >= WINDOW_MIN_FRAMES && arrival - d->start >= WINDOW) {
    d->error = d->min_late - d->correction;
    if (ABS (d->error) < TOLERANCE)
      d->error = 0;
    d->n = 0;
  }
  return MAX (pts + d->correction, 0);
}
