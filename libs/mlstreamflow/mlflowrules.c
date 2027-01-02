/*
 * Tests on values, "score >= 0.7" or "text like ##@#####": the settings `if`
 * and `all` of Filter and If.
 *
 *   >= <=      numbers
 *   = !=       numbers, or texts without regard to upper and lower case
 *   has        the text contains it
 *   like       # is a digit, @ a letter, other letters and digits are
 *              themselves; spaces, dots and dashes do not count
 *
 * A row without the value passes no test but "!=".
 */
#include "mlstream/mlflownode.h"

#include <math.h>
#include <string.h>

typedef enum { OP_GE, OP_LE, OP_EQ, OP_NE, OP_HAS, OP_LIKE } Op;

static const gchar *const op_names[] = { ">=", "<=", "=", "!=", "has",
  "like", NULL
};

typedef struct {
  GQuark name;
  Op op;
  gboolean of_parent;
  gboolean is_number;           /* v can be read as a number */
  gdouble number;
  gchar *text;                  /* folded */
  gunichar *pattern;            /* like; 0 ends it */
} Rule;

struct _MLFlowRules {
  gboolean any;
  GArray *rules;
};

/* Upper and lower case, and the two ways to write an accent, are the same. */
static gchar *
fold (const gchar *s)
{
  gchar *valid = g_utf8_make_valid (s, -1);
  gchar *nfc = g_utf8_normalize (valid, -1, G_NORMALIZE_ALL_COMPOSE);
  gchar *out = g_utf8_casefold (nfc, -1);

  g_free (nfc);
  g_free (valid);
  return out;
}

static gboolean
counts (gunichar c, gboolean pattern)
{
  return g_unichar_isalpha (c) || g_unichar_isdigit (c) || (pattern &&
      (c == '#' || c == '@'));
}

static gunichar *
make_pattern (const gchar *folded)
{
  gunichar *out = g_new0 (gunichar, g_utf8_strlen (folded, -1) + 1);
  guint n = 0;

  for (const gchar *p = folded; *p; p = g_utf8_next_char (p))
    if (counts (g_utf8_get_char (p), TRUE))
      out[n++] = g_utf8_get_char (p);
  return out;
}

static gboolean
looks_like (const gunichar *pattern, const gchar *folded)
{
  for (const gchar *p = folded; *p; p = g_utf8_next_char (p)) {
    gunichar c = g_utf8_get_char (p);

    if (!counts (c, FALSE))
      continue;
    if (*pattern == '#' ? !g_unichar_isdigit (c) :
        *pattern == '@' ? !g_unichar_isalpha (c) : *pattern != c)
      return FALSE;             /* also: the pattern is over */
    pattern++;
  }
  return *pattern == 0;
}

/* The whole text is a number. */
static gboolean
read_number (const gchar *s, gdouble *out)
{
  gchar *copy = g_strstrip (g_strdup (s)), *end;
  gboolean ok;

  *out = g_ascii_strtod (copy, &end);
  ok = *copy && !*end && isfinite (*out);
  g_free (copy);
  return ok;
}

static void
rule_clear (gpointer p)
{
  Rule *r = p;
  g_free (r->text);
  g_free (r->pattern);
}

static gboolean
bad (GError **error, guint i, const gchar *why)
{
  g_set_error (error, ML_FLOW_ERROR, ML_FLOW_ERROR_BAD_SETTING,
      "if: test %u: %s", i + 1, why);
  return FALSE;
}

static const gchar *
get_text (JsonObject *o, const gchar *key)
{
  JsonNode *n = json_object_get_member (o, key);
  return n && JSON_NODE_HOLDS_VALUE (n) &&
      json_node_get_value_type (n) == G_TYPE_STRING ?
      json_node_get_string (n) : NULL;
}

static gboolean
parse_rule (JsonNode *node, guint i, gboolean rows, Rule *r, GError **error)
{
  static const gchar *const keys[] = { "f", "op", "v", "of", NULL };
  const gchar *f, *op, *of;
  JsonObject *o;
  JsonNode *v;
  GList *members;
  gboolean known = TRUE;
  gchar *text;

  if (!JSON_NODE_HOLDS_OBJECT (node))
    return bad (error, i, "expected {\"f\": ..., \"op\": ..., \"v\": ...}");
  o = json_node_get_object (node);
  members = json_object_get_members (o);
  for (GList *m = members; m; m = m->next)
    known &= g_strv_contains (keys, m->data);
  g_list_free (members);
  if (!known)
    return bad (error, i, "only f, op, v and of are known");

  f = get_text (o, "f");
  if (!f || !*f)
    return bad (error, i, "f: expected the name of a value");
  r->name = g_quark_from_string (f);

  op = get_text (o, "op");
  for (r->op = 0; op && op_names[r->op]; r->op++)
    if (g_str_equal (op, op_names[r->op]))
      break;
  if (!op || !op_names[r->op])
    return bad (error, i, "op: expected >=, <=, =, !=, has or like");

  if (json_object_has_member (o, "of")) {
    of = get_text (o, "of");
    if (!of || !g_str_equal (of, "parent") || !rows)
      return bad (error, i, rows ? "of: expected \"parent\"" :
          "of: not for a test on the whole image");
    r->of_parent = TRUE;
  }

  v = json_object_get_member (o, "v");
  if (!v || !JSON_NODE_HOLDS_VALUE (v))
    return bad (error, i, "v: expected a text or a number");
  if (json_node_get_value_type (v) == G_TYPE_STRING) {
    text = g_strdup (json_node_get_string (v));
    r->is_number = read_number (text, &r->number);
  } else if (json_node_get_value_type (v) == G_TYPE_BOOLEAN) {
    return bad (error, i, "v: expected a text or a number");
  } else {
    gchar buf[G_ASCII_DTOSTR_BUF_SIZE];
    r->number = json_node_get_double (v);
    r->is_number = TRUE;
    text = g_strdup (g_ascii_formatd (buf, sizeof (buf), "%.10g", r->number));
  }
  r->text = fold (text);
  g_free (text);

  if ((r->op == OP_GE || r->op == OP_LE) && !r->is_number)
    return bad (error, i, "v: expected a number");
  if (r->op == OP_HAS && !*r->text)
    return bad (error, i, "v: expected a text to look for");
  if (r->op == OP_LIKE) {
    r->pattern = make_pattern (r->text);
    if (!r->pattern[0])
      return bad (error, i, "v: expected a pattern such as ##@#####");
  }
  return TRUE;
}

MLFlowRules *
ml_flow_rules_new (JsonNode *list, gboolean any, gboolean rows,
    GError **error)
{
  MLFlowRules *self;
  JsonArray *arr;

  if (!list || !JSON_NODE_HOLDS_ARRAY (list)) {
    g_set_error (error, ML_FLOW_ERROR, ML_FLOW_ERROR_BAD_SETTING,
        "if: expected a list of tests");
    return NULL;
  }
  self = g_new0 (MLFlowRules, 1);
  self->any = any;
  self->rules = g_array_new (FALSE, FALSE, sizeof (Rule));
  g_array_set_clear_func (self->rules, rule_clear);
  arr = json_node_get_array (list);
  for (guint i = 0; i < json_array_get_length (arr); i++) {
    Rule r = { 0, };
    gboolean ok = parse_rule (json_array_get_element (arr, i), i, rows, &r,
        error);
    g_array_append_val (self->rules, r);
    if (!ok) {
      ml_flow_rules_free (self);
      return NULL;
    }
  }
  return self;
}

void
ml_flow_rules_free (MLFlowRules *self)
{
  if (!self)
    return;
  g_array_unref (self->rules);
  g_free (self);
}

void
ml_flow_rules_reads (const MLFlowRules *self, GPtrArray *names)
{
  for (guint i = 0; i < self->rules->len; i++)
    g_ptr_array_add (names, g_strdup (g_quark_to_string (g_array_index
                (self->rules, Rule, i).name)));
}

/* Measured numbers are not exact: 0.7 is stored as 0.69999999. */
static gboolean
same_number (gdouble a, gdouble b)
{
  return fabs (a - b) <= 1e-6 * MAX (1.0, MAX (fabs (a), fabs (b)));
}

static gboolean
rule_match (const Rule *r, const MLValue *v)
{
  gchar buf[G_ASCII_DTOSTR_BUF_SIZE], *text;
  gdouble number = v->number;
  gboolean is_number = v->type == ML_VALUE_NUMBER, ok = FALSE;

  if (v->type == ML_VALUE_IMAGE)
    return r->op == OP_NE;

  if (r->op == OP_GE || r->op == OP_LE) {
    if (!is_number && !read_number (v->text, &number))
      return FALSE;
    return same_number (number, r->number) || (r->op == OP_GE ?
        number > r->number : number < r->number);
  }
  if ((r->op == OP_EQ || r->op == OP_NE) && is_number)
    return (r->is_number && same_number (number, r->number)) ==
        (r->op == OP_EQ);

  text = fold (is_number ? g_ascii_formatd (buf, sizeof (buf), "%.10g",
          number) : v->text);
  switch (r->op) {
    case OP_EQ:
      ok = g_str_equal (text, r->text);
      break;
    case OP_NE:
      ok = !g_str_equal (text, r->text);
      break;
    case OP_HAS:
      ok = strstr (text, r->text) != NULL;
      break;
    case OP_LIKE:
      ok = looks_like (r->pattern, text);
      break;
    default:
      break;
  }
  g_free (text);
  return ok;
}

gboolean
ml_flow_rules_match (const MLFlowRules *self, const MLFlowFrame *frame,
    const MLObjectMeta *row)
{
  for (guint i = 0; i < self->rules->len; i++) {
    const Rule *r = &g_array_index (self->rules, Rule, i);
    MLValue v;
    gboolean found, ok;

    if (row)
      found = ml_flow_frame_get_value (frame, row, r->name, r->of_parent, &v);
    else                        /* none of them: that is the number 0 */
      found = ml_flow_frame_get_total (frame, r->name, &v) || r->is_number;
    ok = found ? rule_match (r, &v) : r->op == OP_NE;
    if (ok == self->any)
      return ok;
  }
  return !self->any || self->rules->len == 0;
}
