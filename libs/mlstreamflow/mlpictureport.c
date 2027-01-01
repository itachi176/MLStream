/*
 * The two ends of a picture port, see mlpictureport.h.
 *
 * A message is one Mach message with the port of an IOSurface. The kernel
 * keeps the surface alive on its way, but the sender's buffer pool would use
 * it again at once: the sender holds on to the last pictures for as long as
 * they can be in the queue. The receiver wraps it in a CVPixelBuffer, which
 * marks it as in use for every process.
 */
#include <mlstream/mlpictureport.h>

#include <unistd.h>
#include <IOSurface/IOSurface.h>
#include <gio/gio.h>
#include <mach/mach.h>
#include <servers/bootstrap.h>

#include "mlflow-private.h"

#define QUEUE 3                 /* pictures on the way; more would be old */
#define KEEP (QUEUE + 2)
#define WAIT_MS 5000

typedef struct {
  mach_msg_header_t head;
  mach_msg_body_t body;
  mach_msg_port_descriptor_t surface;
  MLPictureAbout about;
} Message;

typedef struct {
  Message m;
  mach_msg_max_trailer_t trailer;
} Received;

struct _MLPicturePort {
  mach_port_t port;             /* to receive from, or to send to */
  /* listen */
  gchar *name;
  GThread *thread;
  MLPictureFunc func;
  gpointer data;
  /* connect */
  GMutex lock;
  CVPixelBufferRef keep[KEEP];
  guint next;
  gboolean gone;
};

static void
set_error (GError **error, const gchar *what, const gchar *why)
{
  g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED, "%s: %s", what, why);
}

/* ---- receive ------------------------------------------------------------- */

/* Anybody in this session who knows the name can send something. */
static gboolean
is_picture (const Message *m)
{
  return (m->head.msgh_bits & MACH_MSGH_BITS_COMPLEX) &&
      m->head.msgh_size == sizeof (Message) &&
      m->body.msgh_descriptor_count == 1 &&
      m->surface.type == MACH_MSG_PORT_DESCRIPTOR &&
      m->about.version == ML_PICTURE_PORT_VERSION;
}

static gpointer
receive (gpointer data)
{
  MLPicturePort *self = data;
  Received r;

  for (;;) {
    kern_return_t k;
    IOSurfaceRef surface;
    CVPixelBufferRef picture = NULL;

    memset (&r, 0, sizeof (r));
    k = mach_msg (&r.m.head, MACH_RCV_MSG, 0, sizeof (r), self->port,
        MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
    if (k == MACH_RCV_TOO_LARGE || k == MACH_RCV_INTERRUPTED)
      continue;
    if (k != MACH_MSG_SUCCESS)
      return NULL;              /* ml_picture_port_free () */
    if (!is_picture (&r.m)) {
      mach_msg_destroy (&r.m.head);
      continue;
    }
    surface = IOSurfaceLookupFromMachPort (r.m.surface.name);
    if (surface) {
      CVPixelBufferCreateWithIOSurface (kCFAllocatorDefault, surface, NULL,
          &picture);
      CFRelease (surface);
    }
    mach_msg_destroy (&r.m.head);
    if (picture)
      self->func (&r.m.about, picture, self->data);
    CVPixelBufferRelease (picture);
  }
}

MLPicturePort *
ml_picture_port_listen (MLPictureFunc func, gpointer data, GError **error)
{
  MLPicturePort *self;
  mach_port_limits_t limits = { QUEUE };
  kern_return_t k;
  gchar *id = g_uuid_string_random ();
  gchar *name = g_strdup_printf ("mlstream.pictures.%d.%s", getpid (), id);
  mach_port_t port = MACH_PORT_NULL;

  g_free (id);
  k = bootstrap_check_in (bootstrap_port, name, &port);
  if (k != KERN_SUCCESS) {
    set_error (error, "cannot open a port for pictures",
        bootstrap_strerror (k));
    g_free (name);
    return NULL;
  }
  mach_port_set_attributes (mach_task_self (), port, MACH_PORT_LIMITS_INFO,
      (mach_port_info_t) &limits, MACH_PORT_LIMITS_INFO_COUNT);
  self = g_new0 (MLPicturePort, 1);
  g_mutex_init (&self->lock);
  self->port = port;
  self->name = name;
  self->func = func;
  self->data = data;
  self->thread = g_thread_new ("pictures", receive, self);
  return self;
}

const gchar *
ml_picture_port_get_name (MLPicturePort *self)
{
  return self->name;
}

/* ---- send ---------------------------------------------------------------- */

MLPicturePort *
ml_picture_port_connect (const gchar *name, GError **error)
{
  MLPicturePort *self;
  mach_port_t port = MACH_PORT_NULL;
  kern_return_t k = bootstrap_look_up (bootstrap_port, name, &port);

  if (k != KERN_SUCCESS) {
    set_error (error, name, bootstrap_strerror (k));
    return NULL;
  }
  self = g_new0 (MLPicturePort, 1);
  g_mutex_init (&self->lock);
  self->port = port;
  return self;
}

static gboolean
send_surface (MLPicturePort *self, const MLPictureAbout *about,
    IOSurfaceRef surface, gboolean wait)
{
  Message m = { 0 };
  kern_return_t k;

  m.head.msgh_bits = MACH_MSGH_BITS_SET (MACH_MSG_TYPE_COPY_SEND, 0, 0,
      MACH_MSGH_BITS_COMPLEX);
  m.head.msgh_size = sizeof (m);
  m.head.msgh_remote_port = self->port;
  m.body.msgh_descriptor_count = 1;
  m.surface.name = IOSurfaceCreateMachPort (surface);
  m.surface.disposition = MACH_MSG_TYPE_MOVE_SEND;
  m.surface.type = MACH_MSG_PORT_DESCRIPTOR;
  m.about = *about;
  m.about.version = ML_PICTURE_PORT_VERSION;
  k = mach_msg (&m.head, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof (m), 0,
      MACH_PORT_NULL, wait ? WAIT_MS : 0, MACH_PORT_NULL);
  if (k == MACH_MSG_SUCCESS)
    return TRUE;
  /* Not sent: the right to the surface is still ours. */
  if (k == MACH_SEND_TIMED_OUT || k == MACH_SEND_INTERRUPTED)
    mach_msg_destroy (&m.head);
  else
    mach_port_deallocate (mach_task_self (), m.surface.name);
  self->gone |= k == MACH_SEND_INVALID_DEST;
  return FALSE;
}

gboolean
ml_picture_port_send (MLPicturePort *self, const MLPictureAbout *about,
    CVPixelBufferRef picture, gboolean wait)
{
  CVPixelBufferRef copy = NULL;
  gboolean sent;

  g_return_val_if_fail (self != NULL && self->name == NULL, FALSE);
  if (!CVPixelBufferGetIOSurface (picture)) {
    MLRect all = { 0, 0, CVPixelBufferGetWidth (picture),
      CVPixelBufferGetHeight (picture)
    };
    copy = ml_flow_picture_copy_shared (picture, &all);
    if (!copy)
      return FALSE;
    picture = copy;
  }
  g_mutex_lock (&self->lock);
  sent = !self->gone && send_surface (self, about,
      CVPixelBufferGetIOSurface (picture), wait);
  if (sent) {
    CVPixelBufferRelease (self->keep[self->next]);
    self->keep[self->next] = CVPixelBufferRetain (picture);
    self->next = (self->next + 1) % KEEP;
  }
  g_mutex_unlock (&self->lock);
  CVPixelBufferRelease (copy);
  return sent;
}

void
ml_picture_port_free (MLPicturePort *self)
{
  if (!self)
    return;
  if (self->name) {
    /* wakes up the thread */
    mach_port_mod_refs (mach_task_self (), self->port,
        MACH_PORT_RIGHT_RECEIVE, -1);
    g_thread_join (self->thread);
  } else {
    mach_port_deallocate (mach_task_self (), self->port);
  }
  for (guint i = 0; i < KEEP; i++)
    CVPixelBufferRelease (self->keep[i]);
  g_mutex_clear (&self->lock);
  g_free (self->name);
  g_free (self);
}
