/* cs-util.c: Cocoon Settings, helpers shared by every page
 *
 * Copyright 2027 aquilescbt
 * Ported to C from Waydroid Helper (https://github.com/ayasa520/waydroid-helper),
 * Copyright 2024 rikka (ayasa520) and contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "cs-private.h"

#include <glib/gstdio.h>
#include <unistd.h>

#include <errno.h>
#include <string.h>
#include <sys/utsname.h>
#include <yaml.h>

/* ---- Text --------------------------------------------------------------- */

/* Python str.format placeholders: {0}, {1:.1f} (the value comes formatted),
 * {name}, and {} (numbered in order). values holds name/value pairs. */
char *
cs_fmtv (const char *template, const char *const *values)
{
  GString *out = g_string_new (NULL);
  int auto_index = 0;

  for (const char *p = template; *p; p++)
    {
      if (*p == '{' && p[1] == '{')
        {
          g_string_append_c (out, '{');
          p++;
          continue;
        }
      if (*p == '}' && p[1] == '}')
        {
          g_string_append_c (out, '}');
          p++;
          continue;
        }
      if (*p == '{')
        {
          const char *end = strchr (p, '}');
          if (end)
            {
              g_autofree char *name = g_strndup (p + 1, end - p - 1);
              char *colon = strchr (name, ':');
              const char *value = NULL;

              if (colon)
                *colon = '\0';
              if (!*name)
                {
                  g_free (name);
                  name = g_strdup_printf ("%d", auto_index++);
                }
              for (int i = 0; values && values[i] && values[i + 1]; i += 2)
                if (g_str_equal (values[i], name))
                  {
                    value = values[i + 1];
                    break;
                  }
              if (value)
                {
                  g_string_append (out, value);
                  p = end;
                  continue;
                }
            }
        }
      g_string_append_c (out, *p);
    }
  return g_string_free (out, FALSE);
}

char *
cs_fmt (const char *template, ...)
{
  g_autoptr(GPtrArray) values = g_ptr_array_new ();
  va_list ap;
  const char *s;

  va_start (ap, template);
  while ((s = va_arg (ap, const char *)))
    g_ptr_array_add (values, (gpointer) s);
  va_end (ap);
  g_ptr_array_add (values, NULL);
  return cs_fmtv (template, (const char *const *) values->pdata);
}

char *
cs_markup (const char *text)
{
  return g_markup_escape_text (text ? text : "", -1);
}

gboolean
cs_strv_contains (const char *const *strv, const char *s)
{
  return strv && s && g_strv_contains (strv, s);
}

/* ---- Paths, architecture, versions ---------------------------------------- */

char *
cs_data_dir (void)
{
  return g_build_filename (g_get_user_data_dir (), "waydroid-helper", NULL);
}

char *
cs_cache_dir (void)
{
  return g_build_filename (g_get_user_cache_dir (), "waydroid-helper", NULL);
}

char *
cs_android_data_dir (void)
{
  return g_build_filename (g_get_user_data_dir (), "cocoon", "data", NULL);
}

const char *
cs_host_arch (void)
{
  static const char *arch;
  struct utsname u;

  if (arch)
    return arch;
  if (uname (&u) != 0)
    return arch = "x86_64";
  if (g_str_equal (u.machine, "x86_64") || g_str_equal (u.machine, "i686"))
    {
      g_autofree char *cpuinfo = NULL;
      arch = g_str_equal (u.machine, "x86_64") ? "x86_64" : "x86";
      /* x86_64 Android needs SSE4.2; without it the x86 builds are used */
      if (g_file_get_contents ("/proc/cpuinfo", &cpuinfo, NULL, NULL) &&
          g_str_equal (arch, "x86_64") && !strstr (cpuinfo, "sse4_2"))
        arch = "x86";
    }
  else if (g_str_equal (u.machine, "aarch64"))
    arch = sizeof (void *) == 4 ? "arm" : "arm64";
  else if (g_str_equal (u.machine, "armv7l") || g_str_equal (u.machine, "armv8l"))
    arch = "arm";
  else
    arch = "x86_64";
  return arch;
}

/* Dotted numbers, trailing zeros dropped; a release beats a suffixed one */
static gboolean
version_key (const char *version, GArray **nums, gboolean *release, const char **suffix)
{
  const char *p = version;

  while (g_ascii_isspace (*p))
    p++;
  if (!g_ascii_isdigit (*p))
    return FALSE;
  *nums = g_array_new (FALSE, FALSE, sizeof (guint64));
  while (g_ascii_isdigit (*p))
    {
      char *end;
      guint64 n = g_ascii_strtoull (p, &end, 10);
      g_array_append_val (*nums, n);
      p = end;
      if (*p == '.' && g_ascii_isdigit (p[1]))
        p++;
      else
        break;
    }
  while ((*nums)->len > 1 && g_array_index (*nums, guint64, (*nums)->len - 1) == 0)
    g_array_set_size (*nums, (*nums)->len - 1);
  if (*p == '-' || *p == '+' || *p == '.')
    p++;
  *suffix = p;
  *release = *p == '\0';
  return TRUE;
}

gboolean
cs_version_meets (const char *found, const char *required)
{
  g_autoptr(GArray) a = NULL, b = NULL;
  gboolean ra, rb;
  const char *sa, *sb;

  if (!found || !version_key (found, &a, &ra, &sa))
    return FALSE;
  if (!required || !version_key (required, &b, &rb, &sb))
    return TRUE;
  for (guint i = 0; i < MAX (a->len, b->len); i++)
    {
      guint64 x = i < a->len ? g_array_index (a, guint64, i) : 0;
      guint64 y = i < b->len ? g_array_index (b, guint64, i) : 0;
      /* tuples compare element by element, a shorter one is smaller */
      if (i >= a->len)
        return FALSE;
      if (i >= b->len)
        return TRUE;
      if (x != y)
        return x > y;
    }
  if (ra != rb)
    return ra;
  return g_strcmp0 (sa, sb) >= 0;
}

/* ---- Files and JSON ------------------------------------------------------ */

gboolean
cs_write_file_atomic (const char *path, const char *contents, GError **error)
{
  g_autofree char *dir = g_path_get_dirname (path);

  if (g_mkdir_with_parents (dir, 0755) != 0)
    {
      int err = errno;
      g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (err),
                   "%s: %s", dir, g_strerror (err));
      return FALSE;
    }
  return g_file_set_contents_full (path, contents, -1,
                                   G_FILE_SET_CONTENTS_CONSISTENT, 0644, error);
}

char *
cs_json_to_string (JsonNode *node, gboolean pretty)
{
  g_autoptr(JsonGenerator) gen = json_generator_new ();

  json_generator_set_root (gen, node);
  json_generator_set_pretty (gen, pretty);
  json_generator_set_indent (gen, 2);
  return json_generator_to_data (gen, NULL);
}

gboolean
cs_write_json_atomic (const char *path, JsonNode *node, GError **error)
{
  g_autofree char *data = cs_json_to_string (node, TRUE);
  return cs_write_file_atomic (path, data, error);
}

JsonNode *
cs_json_parse_file (const char *path, GError **error)
{
  g_autoptr(JsonParser) parser = json_parser_new ();

  if (!json_parser_load_from_file (parser, path, error))
    return NULL;
  return json_node_copy (json_parser_get_root (parser));
}

const char *
cs_json_str (JsonObject *object, const char *member, const char *fallback)
{
  JsonNode *node;

  if (!object || !(node = json_object_get_member (object, member)) ||
      JSON_NODE_HOLDS_NULL (node))
    return fallback;
  if (JSON_NODE_HOLDS_VALUE (node) && json_node_get_value_type (node) == G_TYPE_STRING)
    {
      const char *s = json_node_get_string (node);
      return s && *s ? s : fallback;
    }
  return fallback;
}

JsonArray *
cs_json_array (JsonObject *object, const char *member)
{
  JsonNode *node;

  if (!object || !(node = json_object_get_member (object, member)) ||
      !JSON_NODE_HOLDS_ARRAY (node))
    return NULL;
  return json_node_get_array (node);
}

JsonObject *
cs_json_object (JsonObject *object, const char *member)
{
  JsonNode *node;

  if (!object || !(node = json_object_get_member (object, member)) ||
      !JSON_NODE_HOLDS_OBJECT (node))
    return NULL;
  return json_node_get_object (node);
}

/* String list; numbers and booleans are turned into text like Python's str() */
GStrv
cs_json_strv (JsonObject *object, const char *member)
{
  JsonArray *array = cs_json_array (object, member);
  g_autoptr(GStrvBuilder) builder = g_strv_builder_new ();

  for (guint i = 0; array && i < json_array_get_length (array); i++)
    {
      JsonNode *node = json_array_get_element (array, i);
      if (JSON_NODE_HOLDS_VALUE (node))
        {
          GType type = json_node_get_value_type (node);
          if (type == G_TYPE_STRING)
            g_strv_builder_add (builder, json_node_get_string (node));
          else if (type == G_TYPE_INT64)
            g_strv_builder_take (builder, g_strdup_printf ("%" G_GINT64_FORMAT, json_node_get_int (node)));
          else if (type == G_TYPE_DOUBLE)
            {
              char buf[G_ASCII_DTOSTR_BUF_SIZE];
              g_strv_builder_add (builder, g_ascii_dtostr (buf, sizeof buf, json_node_get_double (node)));
            }
          else if (type == G_TYPE_BOOLEAN)
            g_strv_builder_add (builder, json_node_get_boolean (node) ? "True" : "False");
        }
    }
  return g_strv_builder_end (builder);
}

/* ---- YAML (hooks.yaml) into JSON nodes ------------------------------------ */

static JsonNode *
yaml_scalar (yaml_node_t *node)
{
  const char *value = (const char *) node->data.scalar.value;
  gsize length = node->data.scalar.length;
  JsonNode *json = json_node_new (JSON_NODE_VALUE);
  gboolean plain = node->data.scalar.style == YAML_PLAIN_SCALAR_STYLE;
  char *end;

  if (plain)
    {
      if (length == 0 || g_str_equal (value, "~") || g_ascii_strcasecmp (value, "null") == 0)
        {
          json_node_init_null (json);
          return json;
        }
      if (g_str_equal (value, "true") || g_str_equal (value, "True") || g_str_equal (value, "TRUE"))
        {
          json_node_set_boolean (json, TRUE);
          return json;
        }
      if (g_str_equal (value, "false") || g_str_equal (value, "False") || g_str_equal (value, "FALSE"))
        {
          json_node_set_boolean (json, FALSE);
          return json;
        }
      if (g_regex_match_simple ("^[-+]?[0-9]+$", value, 0, 0))
        {
          gint64 n = g_ascii_strtoll (value, &end, 10);
          json_node_set_int (json, n);
          return json;
        }
      if (g_regex_match_simple ("^[-+]?([0-9]+\\.[0-9]*|\\.[0-9]+)([eE][-+]?[0-9]+)?$", value, 0, 0))
        {
          json_node_set_double (json, g_ascii_strtod (value, NULL));
          return json;
        }
    }
  json_node_set_string (json, value);
  return json;
}

static JsonNode *
yaml_to_json (yaml_document_t *doc, yaml_node_t *node, int depth)
{
  JsonNode *json;

  if (!node || depth > 64)
    return json_node_new (JSON_NODE_NULL);
  switch (node->type)
    {
    case YAML_SCALAR_NODE:
      return yaml_scalar (node);
    case YAML_SEQUENCE_NODE:
      {
        JsonArray *array = json_array_new ();
        for (yaml_node_item_t *item = node->data.sequence.items.start;
             item < node->data.sequence.items.top; item++)
          json_array_add_element (array, yaml_to_json (doc, yaml_document_get_node (doc, *item), depth + 1));
        json = json_node_new (JSON_NODE_ARRAY);
        json_node_take_array (json, array);
        return json;
      }
    case YAML_MAPPING_NODE:
      {
        JsonObject *object = json_object_new ();
        for (yaml_node_pair_t *pair = node->data.mapping.pairs.start;
             pair < node->data.mapping.pairs.top; pair++)
          {
            yaml_node_t *key = yaml_document_get_node (doc, pair->key);
            if (!key || key->type != YAML_SCALAR_NODE)
              continue;
            json_object_set_member (object, (const char *) key->data.scalar.value,
                                    yaml_to_json (doc, yaml_document_get_node (doc, pair->value), depth + 1));
          }
        json = json_node_new (JSON_NODE_OBJECT);
        json_node_take_object (json, object);
        return json;
      }
    case YAML_NO_NODE:
    default:
      return json_node_new (JSON_NODE_NULL);
    }
}

JsonNode *
cs_yaml_parse (const char *data, gsize length, GError **error)
{
  yaml_parser_t parser;
  yaml_document_t doc;
  JsonNode *result;

  if (!yaml_parser_initialize (&parser))
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED, "yaml");
      return NULL;
    }
  yaml_parser_set_input_string (&parser, (const unsigned char *) data, length);
  if (!yaml_parser_load (&parser, &doc))
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "YAML: %s (line %zu)",
                   parser.problem ? parser.problem : "error", parser.problem_mark.line + 1);
      yaml_parser_delete (&parser);
      return NULL;
    }
  result = yaml_to_json (&doc, yaml_document_get_root_node (&doc), 0);
  yaml_document_delete (&doc);
  yaml_parser_delete (&parser);
  return result;
}

/* ---- Commands ------------------------------------------------------------ */

typedef struct {
  GSubprocess *proc;
  GCancellable *cancel;
  guint timeout_id;
  gboolean timed_out;
  CsRunDone done;
  gpointer data;
} RunTask;

static GSubprocessLauncher *
launcher_new (GSubprocessFlags flags, const char *const *env)
{
  GSubprocessLauncher *launcher = g_subprocess_launcher_new (flags);

  /* The Settings run inside Cocoon, whose WAYLAND_DISPLAY is the desktop's */
  for (int i = 0; env && env[i]; i++)
    {
      g_auto(GStrv) kv = g_strsplit (env[i], "=", 2);
      if (kv[0] && kv[1])
        g_subprocess_launcher_setenv (launcher, kv[0], kv[1], TRUE);
    }
  return launcher;
}

static gboolean
run_timeout (gpointer user_data)
{
  RunTask *task = user_data;

  task->timeout_id = 0;
  task->timed_out = TRUE;
  g_subprocess_force_exit (task->proc);
  return G_SOURCE_REMOVE;
}

static void
run_finished (GObject *source, GAsyncResult *res, gpointer user_data)
{
  RunTask *task = user_data;
  g_autoptr(GError) error = NULL;
  CsResult result = { 0 };

  g_subprocess_communicate_utf8_finish (G_SUBPROCESS (source), res, &result.out, &result.err, &error);
  g_clear_handle_id (&task->timeout_id, g_source_remove);
  result.timed_out = task->timed_out;
  if (error || task->timed_out)
    result.status = -1;
  else if (g_subprocess_get_if_exited (task->proc))
    result.status = g_subprocess_get_exit_status (task->proc);
  else
    result.status = -1;
  if (error && !task->timed_out)
    result.error = g_strdup (error->message);
  if (!result.out)
    result.out = g_strdup ("");
  if (!result.err)
    result.err = g_strdup ("");
  if (task->done)
    task->done (&result, task->data);
  g_free (result.out);
  g_free (result.err);
  g_free (result.error);
  g_object_unref (task->proc);
  g_object_unref (task->cancel);
  g_free (task);
}

void
cs_run (const char *const *argv, const char *const *env, guint timeout,
        CsRunDone done, gpointer data)
{
  g_autoptr(GSubprocessLauncher) launcher =
    launcher_new (G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE |
                  G_SUBPROCESS_FLAGS_STDIN_INHERIT, env);
  g_autoptr(GError) error = NULL;
  GSubprocess *proc;
  RunTask *task;

  g_autofree char *line = g_strjoinv (" ", (char **) argv);
  g_debug ("$ %s", line);
  proc = g_subprocess_launcher_spawnv (launcher, argv, &error);
  if (!proc)
    {
      CsResult result = { .status = -1, .out = (char *) "", .err = (char *) "",
                          .error = error->message };
      if (done)
        done (&result, data);
      return;
    }
  task = g_new0 (RunTask, 1);
  task->proc = proc;
  task->cancel = g_cancellable_new ();
  task->done = done;
  task->data = data;
  if (timeout)
    task->timeout_id = g_timeout_add_seconds (timeout, run_timeout, task);
  g_subprocess_communicate_utf8_async (proc, NULL, task->cancel, run_finished, task);
}

void
cs_run_detached (const char *const *argv)
{
  g_autoptr(GError) error = NULL;
  g_autoptr(GSubprocess) proc = g_subprocess_newv (argv, G_SUBPROCESS_FLAGS_NONE, &error);

  if (!proc)
    g_warning ("%s: %s", argv[0], error->message);
  else
    g_subprocess_wait_async (proc, NULL, NULL, NULL);
}

struct _CsStream {
  GSubprocess *proc;
  GDataInputStream *out;
  GOutputStream *in;
  CsLineFn line_fn;
  CsStreamDone done;
  gpointer data;
  gboolean waiting;
};

static void stream_read_next (CsStream *stream);

static void
stream_finish (CsStream *stream, const char *error)
{
  int status = -1;

  if (!error && g_subprocess_get_if_exited (stream->proc))
    status = g_subprocess_get_exit_status (stream->proc);
  if (stream->in)
    g_output_stream_close (stream->in, NULL, NULL);
  if (stream->done)
    stream->done (status, error, stream->data);
  g_clear_object (&stream->out);
  g_clear_object (&stream->proc);
  g_free (stream);
}

static void
stream_waited (GObject *source, GAsyncResult *res, gpointer user_data)
{
  CsStream *stream = user_data;
  g_autoptr(GError) error = NULL;

  g_subprocess_wait_finish (G_SUBPROCESS (source), res, &error);
  stream_finish (stream, error ? error->message : NULL);
}

static void
stream_line (GObject *source, GAsyncResult *res, gpointer user_data)
{
  CsStream *stream = user_data;
  g_autoptr(GError) error = NULL;
  gsize length;
  g_autofree char *line = g_data_input_stream_read_line_finish_utf8 (G_DATA_INPUT_STREAM (source),
                                                                   res, &length, &error);

  if (!line)
    {
      if (error)
        {
          /* not UTF-8: skip the line */
          if (g_error_matches (error, G_CONVERT_ERROR, G_CONVERT_ERROR_ILLEGAL_SEQUENCE))
            {
              stream_read_next (stream);
              return;
            }
          g_debug ("read: %s", error->message);
        }
      g_subprocess_wait_async (stream->proc, NULL, stream_waited, stream);
      return;
    }
  g_strchomp (line);
  if (stream->line_fn && stream->line_fn (stream, line, stream->data))
    {
      stream->waiting = TRUE;
      return; /* cs_stream_answer() reads on */
    }
  stream_read_next (stream);
}

static void
stream_read_next (CsStream *stream)
{
  g_data_input_stream_read_line_async (stream->out, G_PRIORITY_DEFAULT, NULL, stream_line, stream);
}

CsStream *
cs_stream_start (const char *const *argv, const char *const *env, gboolean with_stdin,
                 CsLineFn line_fn, CsStreamDone done, gpointer data)
{
  GSubprocessFlags flags = G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_MERGE;
  g_autoptr(GSubprocessLauncher) launcher = NULL;
  g_autoptr(GError) error = NULL;
  CsStream *stream;

  flags |= with_stdin ? G_SUBPROCESS_FLAGS_STDIN_PIPE : 0;
  launcher = launcher_new (flags, env);
  stream = g_new0 (CsStream, 1);
  stream->line_fn = line_fn;
  stream->done = done;
  stream->data = data;
  stream->proc = g_subprocess_launcher_spawnv (launcher, argv, &error);
  if (!stream->proc)
    {
      if (done)
        done (-1, error->message, data);
      g_free (stream);
      return NULL;
    }
  stream->out = g_data_input_stream_new (g_subprocess_get_stdout_pipe (stream->proc));
  g_data_input_stream_set_newline_type (stream->out, G_DATA_STREAM_NEWLINE_TYPE_ANY);
  if (with_stdin)
    stream->in = g_subprocess_get_stdin_pipe (stream->proc);
  stream_read_next (stream);
  return stream;
}

void
cs_stream_answer (CsStream *stream, gboolean ok)
{
  const char *answer = ok ? "ok\n" : "abort\n";

  if (!stream->waiting)
    return;
  stream->waiting = FALSE;
  if (stream->in)
    {
      g_output_stream_write_all (stream->in, answer, strlen (answer), NULL, NULL, NULL);
      g_output_stream_flush (stream->in, NULL, NULL);
    }
  stream_read_next (stream);
}

/* ---- Dialogs ------------------------------------------------------------- */

AdwAlertDialog *
cs_alert_new (const char *heading, const char *body)
{
  return ADW_ALERT_DIALOG (adw_alert_dialog_new (heading, body));
}

void
cs_message (GtkWidget *parent, const char *heading, const char *body)
{
  AdwAlertDialog *dialog = cs_alert_new (heading, body);

  adw_alert_dialog_add_response (dialog, "ok", S_("OK"));
  adw_alert_dialog_set_default_response (dialog, "ok");
  adw_dialog_present (ADW_DIALOG (dialog), parent);
}

/* ---- Lifetime guard ------------------------------------------------------ */

static void
alive_owner_gone (gpointer data, G_GNUC_UNUSED GObject *where)
{
  CsAlive *alive = data;
  alive->dead = TRUE;
  cs_alive_unref (alive);
}

CsAlive *
cs_alive_new (GtkWidget *owner)
{
  CsAlive *alive = g_new0 (CsAlive, 1);

  alive->refs = 1; /* the owner's */
  g_object_weak_ref (G_OBJECT (owner), alive_owner_gone, alive);
  return alive;
}

CsAlive *
cs_alive_ref (CsAlive *alive)
{
  alive->refs++;
  return alive;
}

void
cs_alive_unref (CsAlive *alive)
{
  if (--alive->refs == 0)
    g_free (alive);
}

/* ---- Shared widgets ------------------------------------------------------ */

/* List rows that wrap long choices; the popup ones show a check mark on the
 * selected item. Items are GtkStringObject, or objects with a "label". */
static char *
item_text (GObject *item)
{
  if (GTK_IS_STRING_OBJECT (item))
    return g_strdup (gtk_string_object_get_string (GTK_STRING_OBJECT (item)));
  if (item && g_object_class_find_property (G_OBJECT_GET_CLASS (item), "label"))
    {
      char *s = NULL;
      g_object_get (item, "label", &s, NULL);
      return s;
    }
  return g_strdup ("");
}

static void
choice_setup (G_GNUC_UNUSED GtkSignalListItemFactory *f, GtkListItem *item, gpointer popup)
{
  GtkWidget *label = gtk_label_new (NULL);

  gtk_label_set_xalign (GTK_LABEL (label), 0);
  gtk_widget_set_hexpand (label, TRUE);
  gtk_label_set_wrap (GTK_LABEL (label), TRUE);
  gtk_label_set_wrap_mode (GTK_LABEL (label), PANGO_WRAP_WORD_CHAR);
  gtk_label_set_max_width_chars (GTK_LABEL (label), 40);
  if (!popup)
    {
      gtk_list_item_set_child (item, label);
      return;
    }
  gtk_label_set_width_chars (GTK_LABEL (label), 20);
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_set_margin_end (box, 8);
  gtk_box_append (GTK_BOX (box), label);
  gtk_box_append (GTK_BOX (box), gtk_image_new_from_icon_name ("object-select-symbolic"));
  gtk_list_item_set_child (item, box);
}

static void
choice_bind (G_GNUC_UNUSED GtkSignalListItemFactory *f, GtkListItem *item, gpointer popup)
{
  GtkWidget *child = gtk_list_item_get_child (item);
  GtkWidget *label = popup ? gtk_widget_get_first_child (child) : child;
  g_autofree char *text = item_text (gtk_list_item_get_item (item));

  gtk_label_set_label (GTK_LABEL (label), text);
  if (popup)
    gtk_widget_set_opacity (gtk_widget_get_last_child (child),
                            gtk_list_item_get_selected (item) ? 1.0 : 0.0);
}

static void
choice_selected (GtkListItem *item, G_GNUC_UNUSED GParamSpec *pspec, gpointer data)
{
  GtkWidget *child = gtk_list_item_get_child (item);
  (void) data;
  if (child && GTK_IS_BOX (child))
    gtk_widget_set_opacity (gtk_widget_get_last_child (child),
                            gtk_list_item_get_selected (item) ? 1.0 : 0.0);
}

static void
choice_setup_popup (GtkSignalListItemFactory *f, GtkListItem *item, gpointer popup)
{
  choice_setup (f, item, popup);
  if (popup)
    g_signal_connect (item, "notify::selected", G_CALLBACK (choice_selected), NULL);
}

GtkListItemFactory *
cs_choice_factory (gboolean popup, G_GNUC_UNUSED gboolean with_label_prop)
{
  GtkListItemFactory *factory = gtk_signal_list_item_factory_new ();

  g_signal_connect (factory, "setup", G_CALLBACK (choice_setup_popup), GINT_TO_POINTER (popup));
  g_signal_connect (factory, "bind", G_CALLBACK (choice_bind), GINT_TO_POINTER (popup));
  return factory;
}

GtkWidget *
cs_badge (const char *text, const char *style)
{
  GtkWidget *label = gtk_label_new (text);

  gtk_widget_set_valign (label, GTK_ALIGN_CENTER);
  gtk_widget_add_css_class (label, "ext-pill");
  if (style && *style)
    gtk_widget_add_css_class (label, style);
  return label;
}

GtkWidget *
cs_badge_strip (const char *const *texts, const char *const *styles)
{
  GtkWidget *strip = adw_wrap_box_new ();

  adw_wrap_box_set_child_spacing (ADW_WRAP_BOX (strip), 6);
  adw_wrap_box_set_line_spacing (ADW_WRAP_BOX (strip), 4);
  adw_wrap_box_set_align (ADW_WRAP_BOX (strip), 0.0);
  gtk_widget_add_css_class (strip, "ext-tags");
  for (int i = 0; texts[i]; i++)
    adw_wrap_box_append (ADW_WRAP_BOX (strip), cs_badge (texts[i], styles[i]));
  return strip;
}

GtkWidget *
cs_wrapped_label (const char *text)
{
  GtkWidget *label = gtk_label_new (text);

  gtk_label_set_xalign (GTK_LABEL (label), 0);
  gtk_label_set_wrap (GTK_LABEL (label), TRUE);
  gtk_label_set_wrap_mode (GTK_LABEL (label), PANGO_WRAP_WORD_CHAR);
  return label;
}

GtkWidget *
cs_banner (const char *icon_name, const char *title, const char *body, const char *tone)
{
  GtkWidget *outer = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 12);
  GtkWidget *icon = gtk_image_new_from_icon_name (icon_name);
  GtkWidget *text = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
  GtkWidget *title_label = gtk_label_new (title);

  gtk_widget_add_css_class (outer, "ext-banner");
  gtk_widget_add_css_class (outer, tone);
  gtk_widget_set_valign (icon, GTK_ALIGN_START);
  gtk_widget_set_margin_top (icon, 2);
  gtk_box_append (GTK_BOX (outer), icon);
  gtk_widget_set_hexpand (text, TRUE);
  gtk_label_set_xalign (GTK_LABEL (title_label), 0);
  gtk_label_set_wrap (GTK_LABEL (title_label), TRUE);
  gtk_widget_add_css_class (title_label, "heading");
  gtk_box_append (GTK_BOX (text), title_label);
  if (body && *body)
    {
      GtkWidget *body_label = gtk_label_new (body);
      gtk_label_set_xalign (GTK_LABEL (body_label), 0);
      gtk_label_set_wrap (GTK_LABEL (body_label), TRUE);
      gtk_widget_add_css_class (body_label, "dim-label");
      gtk_box_append (GTK_BOX (text), body_label);
    }
  gtk_box_append (GTK_BOX (outer), text);
  return outer;
}

GtkWidget *
cs_spinner (int size)
{
  GtkWidget *spinner = adw_spinner_new ();

  if (size > 0)
    gtk_widget_set_size_request (spinner, size, size);
  return spinner;
}

static const char CS_CSS[] =
  ".ext-pill { border-radius: 999px; padding: 2px 9px; font-size: 0.82em; font-weight: 600;"
  "  background-color: alpha(@window_fg_color, 0.08); color: @window_fg_color; }\n"
  ".ext-pill-installed { background-color: alpha(@success_color, 0.16); color: @success_color; }\n"
  ".ext-pill-update { background-color: alpha(@accent_bg_color, 0.18); color: @accent_color; }\n"
  ".ext-pill-conflict { background-color: alpha(@error_color, 0.16); color: @error_color; }\n"
  ".ext-pill-warning { background-color: alpha(@warning_color, 0.18); color: @warning_color; }\n"
  ".ext-pill-muted { background-color: alpha(@window_fg_color, 0.06); color: alpha(@window_fg_color, 0.72); }\n"
  ".ext-banner { border-radius: 12px; padding: 12px 14px; border: 1px solid alpha(@window_fg_color, 0.10);"
  "  background-color: alpha(@window_fg_color, 0.04); }\n"
  ".ext-banner-info { border-color: alpha(@accent_bg_color, 0.35); background-color: alpha(@accent_bg_color, 0.10); }\n"
  ".ext-banner-warning { border-color: alpha(@warning_color, 0.40); background-color: alpha(@warning_color, 0.12); }\n"
  ".ext-banner-error { border-color: alpha(@error_color, 0.42); background-color: alpha(@error_color, 0.12); }\n"
  ".ext-hero-card { padding: 16px; }\n"
  ".ext-hero-card.has-installed-row { padding-bottom: 6px; }\n"
  "button.link.ext-hero-link { padding: 0; min-height: 0; min-width: 0; }\n"
  ".ext-log-view { font-family: monospace; font-size: 0.85em; padding: 8px; }\n"
  ".cs-info { background-color: mix(@accent_bg_color, @window_bg_color, 0.3); }\n";

void
cs_load_css (void)
{
  static gboolean loaded;
  g_autoptr(GtkCssProvider) provider = NULL;
  GdkDisplay *display = gdk_display_get_default ();

  if (loaded || !display)
    return;
  loaded = TRUE;
  /* the Settings' own icons (status, tabs) */
  gtk_icon_theme_add_search_path (gtk_icon_theme_get_for_display (display), CS_DATA_DIR "/icons");
  provider = gtk_css_provider_new ();
  gtk_css_provider_load_from_string (provider, CS_CSS);
  gtk_style_context_add_provider_for_display (display, GTK_STYLE_PROVIDER (provider),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
}

/* ---- InfoBar -------------------------------------------------------------- */

static void
infobar_hide (GtkButton *button, gpointer bar)
{
  (void) button;
  gtk_revealer_set_reveal_child (GTK_REVEALER (bar), FALSE);
}

GtkWidget *
cs_infobar_new (const char *text, GCallback cancel_cb, GCallback ok_cb, gpointer data)
{
  GtkWidget *revealer = gtk_revealer_new ();
  GtkWidget *outer = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  GtkWidget *clamp = adw_clamp_new ();
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  GtkWidget *label = gtk_label_new (text);
  GtkWidget *buttons = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  GtkWidget *cancel = gtk_button_new_with_label (S_("Cancel"));
  GtkWidget *ok = gtk_button_new_with_label (S_("OK"));

  gtk_revealer_set_transition_type (GTK_REVEALER (revealer), GTK_REVEALER_TRANSITION_TYPE_SLIDE_UP);
  gtk_widget_set_hexpand (revealer, TRUE);
  gtk_widget_set_valign (revealer, GTK_ALIGN_END);
  gtk_widget_add_css_class (outer, "cs-info");
  gtk_widget_set_hexpand (box, TRUE);
  gtk_widget_set_vexpand (box, TRUE);
  gtk_widget_set_margin_start (label, 10);
  gtk_label_set_wrap (GTK_LABEL (label), TRUE);
  gtk_label_set_wrap_mode (GTK_LABEL (label), PANGO_WRAP_WORD_CHAR);
  gtk_label_set_xalign (GTK_LABEL (label), 0);
  gtk_widget_set_hexpand (label, TRUE);
  gtk_widget_set_valign (cancel, GTK_ALIGN_CENTER);
  gtk_widget_set_margin_top (cancel, 6);
  gtk_widget_set_margin_end (cancel, 6);
  gtk_widget_set_margin_bottom (cancel, 6);
  gtk_widget_set_valign (ok, GTK_ALIGN_CENTER);
  gtk_widget_set_margin_end (ok, 10);
  gtk_widget_add_css_class (ok, "suggested-action");
  gtk_box_append (GTK_BOX (buttons), cancel);
  gtk_box_append (GTK_BOX (buttons), ok);
  gtk_box_append (GTK_BOX (box), label);
  gtk_box_append (GTK_BOX (box), buttons);
  adw_clamp_set_child (ADW_CLAMP (clamp), box);
  gtk_widget_set_hexpand (clamp, TRUE);
  gtk_box_append (GTK_BOX (outer), clamp);
  gtk_revealer_set_child (GTK_REVEALER (revealer), outer);
  if (cancel_cb)
    g_signal_connect (cancel, "clicked", cancel_cb, data);
  if (ok_cb)
    g_signal_connect (ok, "clicked", ok_cb, data);
  g_signal_connect_after (cancel, "clicked", G_CALLBACK (infobar_hide), revealer);
  g_signal_connect_after (ok, "clicked", G_CALLBACK (infobar_hide), revealer);
  return revealer;
}

void
cs_infobar_reveal (GtkWidget *bar, gboolean reveal)
{
  gtk_revealer_set_reveal_child (GTK_REVEALER (bar), reveal);
}

gboolean
cs_infobar_revealed (GtkWidget *bar)
{
  return gtk_revealer_get_reveal_child (GTK_REVEALER (bar));
}
