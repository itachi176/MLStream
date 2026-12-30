#include <mlstream/mlutil.h>

/* user:password@ in front of the host. The password ends at the last '@'
 * before the path, as GStreamer reads it. A password with a '/' or '?' that
 * should have been written %2F or %3F makes the URI invalid, but it is still
 * a password: then it ends at the last '@' of the word, unless what follows
 * the ':' is a port number (rtsp://host:554/a@b). */
#define USERINFO "(://[^/?#@:\\[\\r\\n]*):" \
    "(?:[^/?#\\r\\n]*@|(?!\\d+[/?#])[^\\s\"]*@)"

/* password=... in the path or the query, as several camera brands have it:
 *   /user=admin&password=secret&channel=1   /user=admin_password=secret_channel=1
 *   ?channel=1&authbasic=YWRtaW46c2VjcmV0 */
#define PARAMETER "([?&;_](?:pass(?:w(?:or)?d)?|pwd|psw|auth(?:basic)?|" \
    "(?:[a-z]+_?)?token|secret|(?:api_?)?key)=)" \
    "[^&;#\\s\"]+?(?=[&;?#\\s\"]|_[a-z]+=|$)"

static GRegex *
compile (const gchar *pattern)
{
  GError *err = NULL;
  /* RAW: bytes, the text need not be valid UTF-8 */
  GRegex *re = g_regex_new (pattern, G_REGEX_RAW | G_REGEX_CASELESS |
      G_REGEX_OPTIMIZE, 0, &err);

  if (!re)
    g_error ("%s: %s", pattern, err->message);
  return re;
}

gchar *
ml_hide_passwords (const gchar *text)
{
  static GRegex *userinfo, *parameter;
  static gsize once = 0;
  gchar *s, *out = NULL;

  if (!text)
    return NULL;
  if (g_once_init_enter (&once)) {
    userinfo = compile (USERINFO);
    parameter = compile (PARAMETER);
    g_once_init_leave (&once, 1);
  }

  s = g_regex_replace (userinfo, text, -1, 0, "\\1:***@", 0, NULL);
  if (s)
    out = g_regex_replace (parameter, s, -1, 0, "\\1***", 0, NULL);
  g_free (s);
  /* a match that gives up (absurdly long text): better nothing than the
   * password */
  return out ? out : g_strdup ("***");
}
