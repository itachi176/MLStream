#import <CoreML/CoreML.h>

#include <glib.h>
#include <sys/stat.h>
#include <unistd.h>

#include "coremlcache.h"

#define KEEP_DAYS 30

static NSFileManager *
files (void)
{
  return [NSFileManager defaultManager];
}

static NSURL *
cache_folder (void)
{
  const gchar *env = g_getenv ("MLSTREAM_CACHE_DIR");
  NSURL *base = env && *env ? [NSURL fileURLWithPath:@(env)] :
      [[files () URLsForDirectory:NSCachesDirectory
                        inDomains:NSUserDomainMask].firstObject
          URLByAppendingPathComponent:@"mlstream"];
  NSURL *folder = [base URLByAppendingPathComponent:@"models"];

  return [files () createDirectoryAtURL:folder withIntermediateDirectories:YES
                             attributes:nil error:nil] ? folder : nil;
}

static void
add_file (GChecksum *sum, NSString *path)
{
  struct stat st;
  gchar *text;

  if (stat (path.fileSystemRepresentation, &st) != 0)
    return;
  text = g_strdup_printf ("%s %lld %ld.%09ld\n", path.UTF8String,
      (long long) st.st_size, (long) st.st_mtimespec.tv_sec,
      st.st_mtimespec.tv_nsec);
  g_checksum_update (sum, (const guchar *) text, -1);
  g_free (text);
}

/* An .mlpackage is a folder. */
static NSString *
state_of (NSURL *model)
{
  GChecksum *sum = g_checksum_new (G_CHECKSUM_SHA256);
  NSString *root = model.path, *out;
  NSArray *inside = [[files () enumeratorAtPath:root].allObjects
      sortedArrayUsingSelector:@selector (compare:)];

  add_file (sum, root);
  for (NSString *name in inside)
    add_file (sum, [root stringByAppendingPathComponent:name]);
  g_checksum_update (sum, (const guchar *) [NSProcessInfo processInfo]
      .operatingSystemVersionString.UTF8String, -1);
  out = [@(g_checksum_get_string (sum)) substringToIndex:16];
  g_checksum_free (sum);
  return out;
}

/* "deim_n-1f0c...-", the same for all states of this file. */
static NSString *
prefix_of (NSURL *model)
{
  gchar *sum = g_compute_checksum_for_string (G_CHECKSUM_SHA256,
      model.path.UTF8String, -1);
  NSString *out = [NSString stringWithFormat:@"%@-%@-",
      model.lastPathComponent.stringByDeletingPathExtension,
      [@(sum) substringToIndex:12]];

  g_free (sum);
  return out;
}

/* Beside the model, whose own date must stay: Core ML looks at it. */
static NSURL *
used_mark (NSURL *entry)
{
  return [entry.URLByDeletingPathExtension
      URLByAppendingPathExtension:@"used"];
}

static void
mark_used (NSURL *entry)
{
  [[NSData data] writeToURL:used_mark (entry) atomically:NO];
}

static void
remove_entry (NSURL *entry)
{
  [files () removeItemAtURL:entry error:nil];
  [files () removeItemAtURL:used_mark (entry) error:nil];
}

static NSTimeInterval
age_of (NSURL *url)
{
  NSDate *date = [files () attributesOfItemAtPath:url.path
                                            error:nil].fileModificationDate;
  return date ? -date.timeIntervalSinceNow : G_MAXDOUBLE;
}

/* Other states of this model, and what nobody has used for long. A model that
 * another program has loaded stays usable for it. */
static void
clean_up (NSURL *folder, NSString *prefix, NSURL *keep)
{
  const NSTimeInterval day = 24 * 60 * 60;

  for (NSString *name in [files () contentsOfDirectoryAtPath:folder.path
                                                       error:nil]) {
    NSURL *url = [folder URLByAppendingPathComponent:name];

    if ([name.pathExtension isEqualToString:@"part"]) {
      if (age_of (url) > day)
        [files () removeItemAtURL:url error:nil];
    } else if ([name.pathExtension isEqualToString:@"mlmodelc"] &&
        ![name isEqualToString:keep.lastPathComponent] &&
        ([name hasPrefix:prefix] || age_of (used_mark (url)) >
            KEEP_DAYS * day)) {
      remove_entry (url);
    }
  }
}

/* Puts it in its place in one step: another program may do the same now. */
static BOOL
keep_model (NSURL *compiled, NSURL *entry)
{
  NSURL *part = [[entry URLByDeletingPathExtension]
      URLByAppendingPathExtension:[NSString stringWithFormat:@"%d.part",
          getpid ()]];
  BOOL ok;

  [files () removeItemAtURL:part error:nil];
  if (![files () moveItemAtURL:compiled toURL:part error:nil])
    return NO;
  ok = rename (part.fileSystemRepresentation,
      entry.fileSystemRepresentation) == 0;
  if (!ok) {
    /* there already, or the folder cannot be written to */
    ok = [files () fileExistsAtPath:entry.path];
    if (ok)
      [files () removeItemAtURL:part error:nil];
    else
      [files () moveItemAtURL:part toURL:compiled error:nil];
  }
  return ok;
}

NSURL *
ml_coreml_cache_get (NSURL *model, BOOL again, BOOL *temporary,
    NSError **error)
{
  static GMutex lock;           /* two flows of one program */
  NSURL *folder = cache_folder (), *entry = nil, *compiled;
  NSString *prefix = prefix_of (model);

  *temporary = NO;
  g_mutex_lock (&lock);
  if (folder)
    entry = [folder URLByAppendingPathComponent:[NSString
        stringWithFormat:@"%@%@.mlmodelc", prefix, state_of (model)]
                                    isDirectory:YES];
  if (entry && again)
    remove_entry (entry);
  if (entry && [files () fileExistsAtPath:entry.path]) {
    mark_used (entry);
    g_mutex_unlock (&lock);
    return entry;
  }

  compiled = [MLModel compileModelAtURL:model error:error];
  if (compiled && entry && keep_model (compiled, entry)) {
    mark_used (entry);
    clean_up (folder, prefix, entry);
    compiled = entry;
  } else if (compiled) {
    *temporary = YES;
  }
  g_mutex_unlock (&lock);
  return compiled;
}
