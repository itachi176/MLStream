/*
 * Unit tests for mlclockdrift.c: simulated cameras whose clock is slow, fast
 * or set to another time, over networks that delay frames. Hours of video
 * take milliseconds here.
 */
#include <math.h>
#include <string.h>

#include "mlclockdrift.h"

#define T ((gint64) GST_SECOND / 30)
#define MS (gint64) GST_MSECOND

typedef struct {
  /* camera */
  gdouble rate;                 /* its seconds per second of ours */
  guint bframes;                /* between two reference frames */
  guint jump_at;                /* frame where its clock is set... */
  gint64 jump;                  /* ...by this much */
  /* network */
  gint64 jitter;                /* each frame delayed by 0..jitter */
  guint stall_at, stall_frames; /* these arrive together, after the last */
} Cam;

typedef struct {
  gint64 late_min, late_max;    /* arrival - timestamp, after `settle` */
  gint64 gap_min, gap_max;      /* between frames in display order */
  guint changed;                /* frames not as the camera stamped them */
} Result;

static void
simulate (const Cam *c, guint frames, guint settle, Result *r)
{
  MLClockDrift d;
  GRand *rnd = g_rand_new_with_seed (1);
  guint group = c->bframes + 1;
  gint64 *shown = g_new0 (gint64, group + 1);
  gint64 last = 0;

  *r = (Result) { G_MAXINT64, G_MININT64, G_MAXINT64, G_MININT64, 0 };
  ml_clock_drift_reset (&d);
  /* I0 P3 B1 B2 P6 B4 B5...: a group is a reference frame and the B-frames
   * displayed before it */
  for (guint g = 0; g * group < frames; g++) {
    guint n = g == 0 ? 1 : group;

    for (guint i = 0; i < n; i++) {
      guint disp = g == 0 ? 0 : (g - 1) * group + (i == 0 ? group : i);
      guint sent = g * group;   /* B-frames wait for the one after them */
      gint64 pts = GST_SECOND + (gint64) (disp * (gdouble) T * c->rate);
      gint64 arrival = GST_SECOND + sent * T +
          (c->jitter ? g_rand_int_range (rnd, 0, (gint) c->jitter) : 0);
      gint64 out;

      if (c->jump && disp >= c->jump_at)
        pts += c->jump;
      if (sent >= c->stall_at && sent < c->stall_at + c->stall_frames)
        arrival = GST_SECOND + (c->stall_at + c->stall_frames) * T;
      out = ml_clock_drift_correct (&d, pts, arrival);
      r->changed += out != pts;
      if (i == 0 && sent >= settle) {
        r->late_min = MIN (r->late_min, arrival - out);
        r->late_max = MAX (r->late_max, arrival - out);
      }
      shown[n == 1 || i == 0 ? n - 1 : i - 1] = out;
    }
    for (guint i = 0; i < n; i++) {
      if (last) {
        r->gap_min = MIN (r->gap_min, shown[i] - last);
        r->gap_max = MAX (r->gap_max, shown[i] - last);
      }
      last = shown[i];
    }
  }
  g_free (shown);
  g_rand_free (rnd);
}

/* Same speed, usual network: the camera's timestamps are not touched. */
static void
test_exact_clock (void)
{
  Cam c = { .rate = 1.0, .jitter = 15 * MS };
  Result r;

  for (c.bframes = 0; c.bframes < 4; c.bframes++) {
    simulate (&c, 30 * 3600, 0, &r);
    g_assert_cmpuint (r.changed, ==, 0);
  }
}

/* The clocks run apart, for hours: frames stay on time and in order. */
static void
test_drift (void)
{
  static const struct
  {
    gdouble rate;
    guint seconds;
  } t[] = {
    {0.9999, 36000}, {1.0001, 36000},   /* crystals: 3.6 s after 10 h */
    {0.99, 1200}, {1.01, 1200}, /* frame counters: 12 s after 20 min */
    {0.9, 300}, {1.04, 300},
  };

  for (guint i = 0; i < G_N_ELEMENTS (t); i++) {
    for (guint b = 0; b < 4; b++) {
      Cam c = { .rate = t[i].rate, .bframes = b, .jitter = 5 * MS };
      /* tolerance, jitter, and what a slow camera loses in two windows */
      gint64 bound = 30 * MS + (gint64) (fabs (1 - t[i].rate) * 1.2e9);
      Result r;

      simulate (&c, 30 * t[i].seconds, 30 * 5, &r);
      g_test_message ("rate %g, %u B-frames: late %.1f..%.1f ms, gaps "
          "%.1f..%.1f ms", t[i].rate, b, r.late_min / 1e6, r.late_max / 1e6,
          r.gap_min / 1e6, r.gap_max / 1e6);
      g_assert_cmpint (r.late_min, >, -bound);
      g_assert_cmpint (r.late_max, <, bound);
      g_assert_cmpint (r.gap_min, >, (gint64) (T * 0.8));
      g_assert_cmpint (r.gap_max, <, T + bound);
    }
  }
}

/* The camera is told the right time: later, or earlier than it thought,
 * even before the connection started (negative timestamps). */
static void
test_clock_set (void)
{
  static const gint64 seconds[] = { 7200, 2, -2, -100, -100000 };

  for (guint i = 0; i < G_N_ELEMENTS (seconds); i++) {
    for (guint b = 0; b < 4; b++) {
      Cam c = { .rate = 1.0, .bframes = b, .jitter = 5 * MS, .jump_at = 3600,
        .jump = seconds[i] * (gint64) GST_SECOND
      };
      Result r;

      simulate (&c, 7200, 0, &r);
      g_test_message ("%+d s, %u B-frames: late %.1f..%.1f ms, gaps "
          "%.1f..%.1f ms", (gint) (c.jump / (gint64) GST_SECOND), b,
          r.late_min / 1e6, r.late_max / 1e6, r.gap_min / 1e6,
          r.gap_max / 1e6);
      g_assert_cmpint (r.late_min, >, -30 * MS);
      g_assert_cmpint (r.late_max, <, 30 * MS);
      /* B-frames taken before the change can be sent after it: around it
       * they may swap places */
      g_assert_cmpint (r.gap_min, >, b ? -5 * T : 0);
      g_assert_cmpint (r.gap_max, <, 10 * T);
    }
  }
}

/* The network holds everything back for 2 s, then delivers it at once: the
 * frames are late, the timestamps are right. */
static void
test_network_stall (void)
{
  Cam c = { .rate = 1.0, .jitter = 5 * MS, .stall_at = 905,
    .stall_frames = 60
  };
  Result r;

  simulate (&c, 3600, 0, &r);
  g_assert_cmpuint (r.changed, ==, 0);
  g_assert_cmpint (r.late_max, >, 1900 * MS);
}

/* The server starts with the last second of video: all of it is there at
 * once, the rest would be shown a second late forever. */
static void
test_burst_at_start (void)
{
  MLClockDrift d;
  gint64 last = 0, late = 0;

  ml_clock_drift_reset (&d);
  for (guint k = 0; k < 40 * 30; k++) {
    gint64 pts = GST_SECOND + k * T;
    gint64 arrival = GST_SECOND + (k > 30 ? k - 30 : 0) * T;
    gint64 out = ml_clock_drift_correct (&d, pts, arrival);

    if (k > 0) {
      g_assert_cmpint (out - last, >, (gint64) (T * 0.94));
      g_assert_cmpint (out - last, <=, T + 1);
    }
    late = arrival - out;
    last = out;
  }
  g_assert_cmpint (late, >, -21 * MS);
}

/* Without the time of arrival nothing is known: leave it alone. */
static void
test_unknown_arrival (void)
{
  MLClockDrift d;

  ml_clock_drift_reset (&d);
  for (guint k = 0; k < 100; k++)
    g_assert_cmpint (ml_clock_drift_correct (&d, k * T, -1), ==, k * T);
}

int
main (int argc, char **argv)
{
  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);

  g_test_add_func ("/clock-drift/exact-clock", test_exact_clock);
  g_test_add_func ("/clock-drift/drift", test_drift);
  g_test_add_func ("/clock-drift/clock-set", test_clock_set);
  g_test_add_func ("/clock-drift/network-stall", test_network_stall);
  g_test_add_func ("/clock-drift/burst-at-start", test_burst_at_start);
  g_test_add_func ("/clock-drift/unknown-arrival", test_unknown_arrival);
  return g_test_run ();
}
