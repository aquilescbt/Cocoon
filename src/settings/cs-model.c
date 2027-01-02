/* cs-model.c: Cocoon Settings, state of Android and of its properties
 *
 * Copyright 2027 aquilescbt
 * Ported to C from Waydroid Helper (https://github.com/ayasa520/waydroid-helper),
 * Copyright 2024 rikka (ayasa520) and contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * What the Python Settings split into a model, a controller and an SDK:
 * - the session state comes from "cocoonctl status", refreshed when the
 *   session's D-Bus name changes hands, every 2 s while Android starts or
 *   boots, and every 10 s to recover from errors;
 * - persist.waydroid.* properties live in Android ("cocoonctl prop");
 * - privileged properties ([properties]) and the engine configuration
 *   ([waydroid]) live in /var/lib/cocoon/cocoon.cfg and are written by the
 *   privileged helper (pkexec waydroid-cli run_tx).
 */

#include "cs-private.h"

#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <string.h>
#include <unistd.h>

typedef enum { B_NONE, B_TITLE, B_LOWER, B_DIGIT } BoolStyle;

typedef struct {
  const char *nick;
  CsCategory category;
  const char *fallback;
  BoolStyle style;
  gboolean shown; /* loaded; the hidden ones are only reset */
} PropDef;

static const PropDef props[] = {
  { "persist.waydroid.multi_windows",        CS_CAT_PERSIST, "false", B_LOWER, FALSE },
  { "persist.waydroid.cursor_on_subsurface", CS_CAT_PERSIST, "false", B_LOWER, FALSE },
  { "persist.waydroid.invert_colors",        CS_CAT_PERSIST, "false", B_LOWER, FALSE },
  { "persist.waydroid.suspend",              CS_CAT_PERSIST, "false", B_LOWER, FALSE },
  { "persist.waydroid.uevent",               CS_CAT_PERSIST, "false", B_LOWER, TRUE },
  { "persist.waydroid.fake_touch",           CS_CAT_PERSIST, "",      B_NONE,  TRUE },
  { "persist.waydroid.fake_wifi",            CS_CAT_PERSIST, "",      B_NONE,  TRUE },
  { "persist.waydroid.height_padding",       CS_CAT_PERSIST, "",      B_NONE,  FALSE },
  { "persist.waydroid.width_padding",        CS_CAT_PERSIST, "",      B_NONE,  FALSE },
  { "persist.waydroid.height",               CS_CAT_PERSIST, "",      B_NONE,  TRUE },
  { "persist.waydroid.width",                CS_CAT_PERSIST, "",      B_NONE,  TRUE },
  { "qemu.hw.mainkeys",                      CS_CAT_PRIVILEGED, "0",  B_DIGIT, TRUE },
  { "ro.product.brand",                      CS_CAT_PRIVILEGED, "",   B_NONE,  TRUE },
  { "ro.product.manufacturer",               CS_CAT_PRIVILEGED, "",   B_NONE,  TRUE },
  { "ro.product.model",                      CS_CAT_PRIVILEGED, "",   B_NONE,  TRUE },
  { "ro.product.device",                     CS_CAT_PRIVILEGED, "",   B_NONE,  TRUE },
  { "mount_overlays",                        CS_CAT_CONFIG, "True",   B_TITLE, TRUE },
  { "auto_adb",                              CS_CAT_CONFIG, "False",  B_TITLE, TRUE },
  { "images_path",                           CS_CAT_CONFIG, CS_DEFAULT_IMAGES, B_NONE, TRUE },
  { "drm_device",                            CS_CAT_CONFIG, "",       B_NONE,  TRUE },
};

struct _CsModel {
  GObject parent_instance;

  CsSessionState session;
  gboolean boot_completed;
  char *android_version;
  CsPropsState states[3];
  GHashTable *values; /* nick -> raw value */
  JsonObject *device_properties; /* chosen "Device to imitate" */

  gboolean session_owned;
  gboolean watch_started;
  gboolean refreshing, refresh_again;
  guint retry_id;
  guint recovery_id;
  guint waiting; /* pending waits keep the status polled */
};

enum {
  PROP_0,
  PROP_SESSION,
  PROP_BOOT_COMPLETED,
  PROP_ANDROID_VERSION,
  PROP_PERSIST_STATE,
  PROP_PRIVILEGED_STATE,
  PROP_CONFIG_STATE,
  N_PROPS
};
static GParamSpec *pspecs[N_PROPS];

enum { VALUE_CHANGED, N_SIGNALS };
static guint signals[N_SIGNALS];

G_DEFINE_FINAL_TYPE (CsModel, cs_model, G_TYPE_OBJECT)

static CsStartFn start_fn;
static gpointer start_data;

void
cs_model_set_start_handler (CsStartFn fn, gpointer data)
{
  start_fn = fn;
  start_data = data;
}

static const PropDef *
find_prop (const char *nick)
{
  for (guint i = 0; i < G_N_ELEMENTS (props); i++)
    if (g_str_equal (props[i].nick, nick))
      return &props[i];
  return NULL;
}

static gboolean
str_true (const char *s)
{
  g_autofree char *t = g_ascii_strdown (g_strstrip (g_strdup (s ? s : "")), -1);
  return g_str_equal (t, "true") || g_str_equal (t, "1") || g_str_equal (t, "yes") || g_str_equal (t, "on");
}

/* A raw value read back normalised the way the Python model stored it */
static char *
normalise (const PropDef *def, const char *raw)
{
  if (def->style == B_NONE)
    return g_strdup (raw ? raw : "");
  gboolean b = str_true (raw);
  switch (def->style)
    {
    case B_TITLE: return g_strdup (b ? "True" : "False");
    case B_LOWER: return g_strdup (b ? "true" : "false");
    case B_DIGIT: return g_strdup (b ? "1" : "0");
    case B_NONE:
    default: return g_strdup (raw);
    }
}

static void
store (CsModel *self, const char *nick, const char *raw)
{
  const PropDef *def = find_prop (nick);
  g_autofree char *value = def ? normalise (def, raw) : g_strdup (raw);
  const char *old = g_hash_table_lookup (self->values, nick);

  if (g_strcmp0 (old, value) == 0)
    return;
  g_hash_table_insert (self->values, g_strdup (nick), g_steal_pointer (&value));
  g_signal_emit (self, signals[VALUE_CHANGED], g_quark_from_string (nick), nick);
}

static void
set_state (CsModel *self, CsCategory category, CsPropsState state)
{
  static const int map[] = { PROP_PERSIST_STATE, PROP_PRIVILEGED_STATE, PROP_CONFIG_STATE };

  if (self->states[category] == state)
    return;
  self->states[category] = state;
  g_object_notify_by_pspec (G_OBJECT (self), pspecs[map[category]]);
}

static void
set_boot (CsModel *self, gboolean ready)
{
  if (self->boot_completed == ready)
    return;
  self->boot_completed = ready;
  g_object_notify_by_pspec (G_OBJECT (self), pspecs[PROP_BOOT_COMPLETED]);
}

static void
cs_model_get_property (GObject *object, guint id, GValue *value, GParamSpec *pspec)
{
  CsModel *self = CS_MODEL (object);

  switch (id)
    {
    case PROP_SESSION: g_value_set_int (value, self->session); break;
    case PROP_BOOT_COMPLETED: g_value_set_boolean (value, self->boot_completed); break;
    case PROP_ANDROID_VERSION: g_value_set_string (value, self->android_version); break;
    case PROP_PERSIST_STATE: g_value_set_int (value, self->states[CS_CAT_PERSIST]); break;
    case PROP_PRIVILEGED_STATE: g_value_set_int (value, self->states[CS_CAT_PRIVILEGED]); break;
    case PROP_CONFIG_STATE: g_value_set_int (value, self->states[CS_CAT_CONFIG]); break;
    default: G_OBJECT_WARN_INVALID_PROPERTY_ID (object, id, pspec);
    }
}

static void
cs_model_finalize (GObject *object)
{
  CsModel *self = CS_MODEL (object);

  g_clear_handle_id (&self->retry_id, g_source_remove);
  g_clear_handle_id (&self->recovery_id, g_source_remove);
  g_free (self->android_version);
  g_hash_table_unref (self->values);
  g_clear_pointer (&self->device_properties, json_object_unref);
  G_OBJECT_CLASS (cs_model_parent_class)->finalize (object);
}

static void
cs_model_class_init (CsModelClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->get_property = cs_model_get_property;
  object_class->finalize = cs_model_finalize;
  pspecs[PROP_SESSION] = g_param_spec_int ("session", NULL, NULL, 0, 3, 0, G_PARAM_READABLE);
  pspecs[PROP_BOOT_COMPLETED] = g_param_spec_boolean ("boot-completed", NULL, NULL, FALSE, G_PARAM_READABLE);
  pspecs[PROP_ANDROID_VERSION] = g_param_spec_string ("android-version", NULL, NULL, "", G_PARAM_READABLE);
  pspecs[PROP_PERSIST_STATE] = g_param_spec_int ("persist-state", NULL, NULL, 0, 3, 0, G_PARAM_READABLE);
  pspecs[PROP_PRIVILEGED_STATE] = g_param_spec_int ("privileged-state", NULL, NULL, 0, 3, 0, G_PARAM_READABLE);
  pspecs[PROP_CONFIG_STATE] = g_param_spec_int ("config-state", NULL, NULL, 0, 3, 0, G_PARAM_READABLE);
  g_object_class_install_properties (object_class, N_PROPS, pspecs);
  signals[VALUE_CHANGED] = g_signal_new ("value-changed", G_TYPE_FROM_CLASS (klass),
                                         G_SIGNAL_RUN_LAST | G_SIGNAL_DETAILED, 0,
                                         NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_STRING);
}

static void
cs_model_init (CsModel *self)
{
  self->session = CS_SESSION_LOADING;
  self->android_version = g_strdup ("");
  self->values = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
  for (guint i = 0; i < G_N_ELEMENTS (props); i++)
    g_hash_table_insert (self->values, g_strdup (props[i].nick), g_strdup (props[i].fallback));
}

/* ---- Accessors ----------------------------------------------------------- */

CsSessionState cs_model_session (CsModel *self) { return self->session; }
gboolean cs_model_boot_completed (CsModel *self) { return self->boot_completed; }
const char *cs_model_android_version (CsModel *self) { return self->android_version; }
CsPropsState cs_model_props_state (CsModel *self, CsCategory c) { return self->states[c]; }

const char *
cs_model_get (CsModel *self, const char *nick)
{
  const char *v = g_hash_table_lookup (self->values, nick);
  return v ? v : "";
}

gboolean
cs_model_get_bool (CsModel *self, const char *nick)
{
  return str_true (cs_model_get (self, nick));
}

void
cs_model_set (CsModel *self, const char *nick, const char *value)
{
  store (self, nick, value);
}

void
cs_model_set_bool (CsModel *self, const char *nick, gboolean value)
{
  store (self, nick, value ? "true" : "false");
}

/* ---- Reading cocoon.cfg ---------------------------------------------------- */

static GKeyFile *
read_config (void)
{
  g_autoptr(GKeyFile) kf = g_key_file_new ();
  g_autoptr(GError) error = NULL;

  if (!g_key_file_load_from_file (kf, CS_CONFIG_FILE, G_KEY_FILE_NONE, &error))
    {
      g_warning ("%s: %s", CS_CONFIG_FILE, error->message);
      return NULL;
    }
  return g_steal_pointer (&kf);
}

static char *
cfg_get (GKeyFile *kf, const char *section, const char *key)
{
  char *v = kf ? g_key_file_get_value (kf, section, key, NULL) : NULL;
  return v ? g_strstrip (v) : NULL;
}

GHashTable *
cs_model_read_privileged (const char *const *keys)
{
  g_autoptr(GKeyFile) kf = read_config ();
  GHashTable *table = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);

  for (int i = 0; keys && keys[i]; i++)
    g_hash_table_insert (table, g_strdup (keys[i]), cfg_get (kf, "properties", keys[i]));
  return table;
}

static void
load_category_from_config (CsModel *self, CsCategory category)
{
  g_autoptr(GKeyFile) kf = read_config ();
  const char *section = category == CS_CAT_PRIVILEGED ? "properties" : "waydroid";

  set_state (self, category, CS_PROPS_LOADING);
  if (!kf && !g_file_test (CS_CONFIG_FILE, G_FILE_TEST_EXISTS))
    {
      /* like the Python fallback: a minimal configuration */
      for (guint i = 0; i < G_N_ELEMENTS (props); i++)
        if (props[i].category == category)
          store (self, props[i].nick, props[i].fallback);
      set_state (self, category, CS_PROPS_READY);
      return;
    }
  if (!kf)
    {
      set_state (self, category, CS_PROPS_ERROR);
      return;
    }
  if (category == CS_CAT_PRIVILEGED)
    g_clear_pointer (&self->device_properties, json_object_unref);
  for (guint i = 0; i < G_N_ELEMENTS (props); i++)
    {
      g_autofree char *v = NULL;
      if (props[i].category != category)
        continue;
      v = cfg_get (kf, section, props[i].nick);
      if (g_str_equal (props[i].nick, "images_path") && (!v || !*v))
        {
          g_free (v);
          v = g_strdup (CS_DEFAULT_IMAGES);
        }
      store (self, props[i].nick, v ? v : (props[i].style == B_NONE ? "" : props[i].fallback));
    }
  set_state (self, category, CS_PROPS_READY);
}

void cs_model_reload_privileged (CsModel *self) { load_category_from_config (self, CS_CAT_PRIVILEGED); }
void cs_model_reload_config (CsModel *self) { load_category_from_config (self, CS_CAT_CONFIG); }

/* Android version from system.img (debugfs), like the Python Settings */
static void
on_android_version (CsResult *result, gpointer data)
{
  CsModel *self = data;
  g_auto(GStrv) lines = g_strsplit (result->out, "\n", -1);

  for (int i = 0; lines[i]; i++)
    if (g_str_has_prefix (lines[i], "ro.build.version.release="))
      {
        g_autofree char *v = g_strstrip (g_strdup (lines[i] + strlen ("ro.build.version.release=")));
        if (*v && g_strcmp0 (v, self->android_version) != 0)
          {
            g_free (self->android_version);
            self->android_version = g_steal_pointer (&v);
            g_object_notify_by_pspec (G_OBJECT (self), pspecs[PROP_ANDROID_VERSION]);
          }
        break;
      }
  g_object_unref (self);
}

static void
load_android_version (CsModel *self)
{
  g_autofree char *image = g_build_filename (cs_model_get (self, "images_path"), "system.img", NULL);
  const char *script =
    "for d in /usr/sbin /sbin /usr/local/sbin /usr/local/bin /usr/bin /bin; do PATH=\"$PATH:$d\"; done; "
    "export PATH; command -v debugfs >/dev/null 2>&1 && exec debugfs -R \"cat $2\" -- \"$1\"; exit 127";
  const char *argv[] = { "/bin/sh", "-c", script, "cocoon-debugfs", image, "/system/build.prop", NULL };

  cs_run (argv, NULL, 10, on_android_version, g_object_ref (self));
}

/* ---- Persist properties (Android) ------------------------------------------ */

static const char *prop_env[] = { "LC_ALL=C", NULL };

typedef struct {
  CsModel *self;
  int pending;
  gboolean failed;
  GHashTable *got;
} PersistLoad;

static gboolean
prop_output (CsResult *result, char **value)
{
  g_autofree char *out = g_strstrip (g_strdup (result->out));
  g_autofree char *err = g_ascii_strdown (result->err, -1);
  g_autofree char *lower = g_ascii_strdown (out, -1);

  if (result->status != 0 || strstr (err, "session is stopped") ||
      g_str_has_prefix (lower, "cocoon is not initialized,") ||
      g_str_has_prefix (lower, "waydroid is not initialized,"))
    return FALSE;
  /* the engine may print a gbinder line first: keep the last one */
  g_auto(GStrv) lines = g_strsplit (out, "\n", -1);
  guint n = g_strv_length (lines);
  *value = g_strstrip (g_strdup (n ? lines[n - 1] : ""));
  if (strstr (*value, "[gbinder]"))
    {
      g_free (*value);
      *value = g_strdup ("");
    }
  return TRUE;
}

static void
on_persist_prop (CsResult *result, gpointer data)
{
  PersistLoad *load = ((gpointer *) data)[0];
  char *nick = ((gpointer *) data)[1];
  char *value = NULL;

  if (prop_output (result, &value))
    g_hash_table_insert (load->got, nick, value);
  else
    {
      load->failed = TRUE;
      g_free (nick);
    }
  g_free (data);
  if (--load->pending > 0)
    return;
  if (load->failed)
    set_state (load->self, CS_CAT_PERSIST, CS_PROPS_ERROR);
  else
    {
      GHashTableIter iter;
      gpointer k, v;
      g_hash_table_iter_init (&iter, load->got);
      while (g_hash_table_iter_next (&iter, &k, &v))
        store (load->self, k, v);
      set_state (load->self, CS_CAT_PERSIST, CS_PROPS_READY);
    }
  g_hash_table_unref (load->got);
  g_object_unref (load->self);
  g_free (load);
}

static void
load_persist (CsModel *self)
{
  PersistLoad *load = g_new0 (PersistLoad, 1);

  set_state (self, CS_CAT_PERSIST, CS_PROPS_LOADING);
  load->self = g_object_ref (self);
  load->got = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
  for (guint i = 0; i < G_N_ELEMENTS (props); i++)
    if (props[i].category == CS_CAT_PERSIST && props[i].shown)
      load->pending++;
  for (guint i = 0; i < G_N_ELEMENTS (props); i++)
    {
      gpointer *pair;
      const char *argv[] = { CS_ENGINE, "prop", "get", props[i].nick, NULL };
      if (props[i].category != CS_CAT_PERSIST || !props[i].shown)
        continue;
      pair = g_new (gpointer, 2);
      pair[0] = load;
      pair[1] = g_strdup (props[i].nick);
      cs_run (argv, prop_env, 20, on_persist_prop, pair);
    }
}

static void
on_persist_saved (CsResult *result, gpointer data)
{
  char *nick = data;
  char *value = NULL;

  if (!prop_output (result, &value))
    g_warning ("Failed to save persist property %s: %s", nick, result->err);
  else
    g_info ("Saved persist property %s", nick);
  g_free (value);
  g_free (nick);
}

void
cs_model_save_persist (CsModel *self, const char *nick)
{
  const char *argv[] = { CS_ENGINE, "prop", "set", nick, cs_model_get (self, nick), NULL };
  cs_run (argv, prop_env, 20, on_persist_saved, g_strdup (nick));
}

void
cs_model_reset_persist (CsModel *self)
{
  set_state (self, CS_CAT_PERSIST, CS_PROPS_LOADING);
  for (guint i = 0; i < G_N_ELEMENTS (props); i++)
    if (props[i].category == CS_CAT_PERSIST)
      {
        store (self, props[i].nick, props[i].fallback);
        cs_model_save_persist (self, props[i].nick);
      }
  set_state (self, CS_CAT_PERSIST, CS_PROPS_READY);
}

/* ---- Session state ---------------------------------------------------------- */

static void refresh_now (CsModel *self);

static gboolean
retry_cb (gpointer data)
{
  CsModel *self = data;
  self->retry_id = 0;
  refresh_now (self);
  return G_SOURCE_REMOVE;
}

static void
retry_status (CsModel *self)
{
  if (!self->retry_id)
    self->retry_id = g_timeout_add_seconds (2, retry_cb, self);
}

static void
recover_errors (CsModel *self)
{
  if (self->states[CS_CAT_PERSIST] == CS_PROPS_ERROR && self->session == CS_SESSION_RUNNING)
    load_persist (self);
  if (self->states[CS_CAT_PRIVILEGED] == CS_PROPS_ERROR)
    load_category_from_config (self, CS_CAT_PRIVILEGED);
  if (self->states[CS_CAT_CONFIG] == CS_PROPS_ERROR)
    load_category_from_config (self, CS_CAT_CONFIG);
}

static void
transition (CsModel *self, CsSessionState old, CsSessionState now, gboolean initial)
{
  if (initial)
    {
      if (now == CS_SESSION_STOPPED || now == CS_SESSION_RUNNING)
        {
          load_category_from_config (self, CS_CAT_PRIVILEGED);
          load_category_from_config (self, CS_CAT_CONFIG);
          load_android_version (self);
        }
      if (now == CS_SESSION_RUNNING)
        load_persist (self);
      return;
    }
  if (now == CS_SESSION_RUNNING && old != CS_SESSION_RUNNING)
    {
      if (old == CS_SESSION_UNINITIALIZED || old == CS_SESSION_LOADING)
        {
          load_android_version (self);
          load_category_from_config (self, CS_CAT_PRIVILEGED);
          load_category_from_config (self, CS_CAT_CONFIG);
        }
      load_persist (self);
    }
  else if (now == CS_SESSION_STOPPED && old == CS_SESSION_RUNNING)
    set_state (self, CS_CAT_PERSIST, CS_PROPS_UNINITIALIZED);
  else if (now == CS_SESSION_STOPPED && (old == CS_SESSION_UNINITIALIZED || old == CS_SESSION_LOADING))
    {
      load_category_from_config (self, CS_CAT_PRIVILEGED);
      load_category_from_config (self, CS_CAT_CONFIG);
      load_android_version (self);
    }
  else if (now == CS_SESSION_UNINITIALIZED)
    {
      set_state (self, CS_CAT_PERSIST, CS_PROPS_UNINITIALIZED);
      set_state (self, CS_CAT_PRIVILEGED, CS_PROPS_UNINITIALIZED);
      set_state (self, CS_CAT_CONFIG, CS_PROPS_UNINITIALIZED);
    }
  if (old == now)
    recover_errors (self);
}

typedef struct {
  CsModel *self;
  CsSessionState state;
  gboolean initial;
} StatusCheck;

static void
finish_status (StatusCheck *check, gboolean ready)
{
  CsModel *self = check->self;
  CsSessionState old = self->session;
  gboolean starting, booting;

  set_boot (self, ready);
  if (old != check->state)
    {
      self->session = check->state;
      g_object_notify_by_pspec (G_OBJECT (self), pspecs[PROP_SESSION]);
    }
  starting = self->session_owned && check->state != CS_SESSION_RUNNING;
  booting = check->state == CS_SESSION_RUNNING && !ready;
  if (starting || booting || check->state == CS_SESSION_LOADING || self->waiting)
    retry_status (self);
  else
    g_clear_handle_id (&self->retry_id, g_source_remove);
  transition (self, old, check->state, check->initial);

  self->refreshing = FALSE;
  if (self->refresh_again)
    {
      self->refresh_again = FALSE;
      refresh_now (self);
    }
  g_object_unref (self);
  g_free (check);
}

static void
on_boot_prop (CsResult *result, gpointer data)
{
  StatusCheck *check = data;
  g_autofree char *value = NULL;

  finish_status (check, prop_output (result, &value) && g_str_equal (value, "1"));
}

static void
on_status (CsResult *result, gpointer data)
{
  StatusCheck *check = data;
  g_autofree char *lower = g_utf8_casefold (result->out, -1);
  CsSessionState state = CS_SESSION_LOADING;

  if (result->status != 0 && !strstr (lower, "is not initialized"))
    state = CS_SESSION_UNINITIALIZED; /* the command failed */
  else if (strstr (lower, "is not initialized"))
    state = CS_SESSION_UNINITIALIZED;
  else
    {
      g_auto(GStrv) lines = g_strsplit (result->out, "\n", -1);
      for (int i = 0; lines[i]; i++)
        {
          char *colon = strchr (lines[i], ':');
          g_autofree char *name = NULL;
          g_autofree char *value = NULL;
          if (!colon)
            continue;
          name = g_utf8_casefold (g_strstrip (g_strndup (lines[i], colon - lines[i])), -1);
          value = g_ascii_strup (g_strstrip (g_strdup (colon + 1)), -1);
          if (g_str_equal (name, "session"))
            {
              if (g_str_equal (value, "RUNNING"))
                state = CS_SESSION_RUNNING;
              else if (g_str_equal (value, "STOPPED"))
                state = CS_SESSION_STOPPED;
            }
        }
      if (state == CS_SESSION_LOADING)
        g_warning ("Unrecognized Cocoon status output: %s", result->out);
    }
  check->state = state;
  if (state == CS_SESSION_RUNNING)
    {
      const char *argv[] = { CS_ENGINE, "prop", "get", "sys.boot_completed", NULL };
      cs_run (argv, prop_env, 20, on_boot_prop, check);
      return;
    }
  finish_status (check, FALSE);
}

static void
refresh_full (CsModel *self, gboolean initial)
{
  const char *argv[] = { CS_ENGINE, "status", NULL };
  StatusCheck *check;

  if (self->refreshing)
    {
      self->refresh_again = TRUE;
      return;
    }
  self->refreshing = TRUE;
  check = g_new0 (StatusCheck, 1);
  check->self = g_object_ref (self);
  check->initial = initial;
  cs_run (argv, prop_env, 20, on_status, check);
}

static void
refresh_now (CsModel *self)
{
  refresh_full (self, FALSE);
}

void
cs_model_refresh (CsModel *self)
{
  refresh_now (self);
}

static void
on_session_owner (G_GNUC_UNUSED GDBusConnection *connection, G_GNUC_UNUSED const char *name,
                  const char *owner, gpointer data)
{
  CsModel *self = data;
  gboolean initial = !self->watch_started;

  self->watch_started = TRUE;
  self->session_owned = owner != NULL;
  if (!owner)
    set_boot (self, FALSE);
  refresh_full (self, initial);
}

static void
on_session_vanished (GDBusConnection *connection, const char *name, gpointer data)
{
  on_session_owner (connection, name, NULL, data);
}

static gboolean
recovery_tick (gpointer data)
{
  CsModel *self = data;

  if (self->session == CS_SESSION_UNINITIALIZED)
    refresh_now (self);
  else
    recover_errors (self);
  return G_SOURCE_CONTINUE;
}

static CsModel *model;

/* Cocoon tells the Settings when it sees the session start or end, so they
 * follow it even when the session's D-Bus name is late or missing */
void
cs_model_session_changed (void)
{
  if (model)
    refresh_now (model);
}

CsModel *
cs_model_get_default (void)
{
  if (!model)
    {
      model = g_object_new (CS_TYPE_MODEL, NULL);
      g_bus_watch_name (G_BUS_TYPE_SESSION, CS_SESSION_BUS_NAME, G_BUS_NAME_WATCHER_FLAGS_NONE,
                        on_session_owner, on_session_vanished, model, NULL);
      model->recovery_id = g_timeout_add_seconds (10, recovery_tick, model);
    }
  return model;
}

/* ---- Session actions -------------------------------------------------------- */

void
cs_model_start_session (CsModel *self)
{
  /* Cocoon owns the session: Android draws into its compositor */
  if (start_fn)
    start_fn (start_data);
  else
    {
      const char *argv[] = { "cocoon", NULL };
      cs_run_detached (argv);
    }
  retry_status (self);
}

typedef struct {
  CsModel *self;
  CsDone done;
  gpointer data;
} Call;

static Call *
call_new (CsModel *self, CsDone done, gpointer data)
{
  Call *call = g_new0 (Call, 1);
  call->self = g_object_ref (self);
  call->done = done;
  call->data = data;
  return call;
}

static void
call_finish (Call *call, gboolean ok, const char *message)
{
  if (call->done)
    call->done (ok, message, call->data);
  g_object_unref (call->self);
  g_free (call);
}

static void
on_stopped (CsResult *result, gpointer data)
{
  Call *call = data;

  if (result->status != 0)
    g_warning ("Failed to stop the Cocoon session: %s", result->error ? result->error : result->err);
  refresh_now (call->self);
  call_finish (call, result->status == 0, result->err);
}

void
cs_model_stop_session (CsModel *self, gboolean wait, CsDone done, gpointer data)
{
  const char *argv[] = { CS_ENGINE, "session", "stop", NULL };

  set_boot (self, FALSE);
  retry_status (self);
  if (!wait && !done)
    {
      cs_run_detached (argv);
      return;
    }
  cs_run (argv, prop_env, 20, on_stopped, call_new (self, done, data));
}

static gboolean
start_later (gpointer data)
{
  cs_model_start_session (data);
  g_object_unref (data);
  return G_SOURCE_REMOVE;
}

static void
restart_stopped (gboolean ok, G_GNUC_UNUSED const char *message, gpointer data)
{
  CsModel *self = data;

  if (ok)
    g_timeout_add_seconds (1, start_later, g_object_ref (self));
  g_object_unref (self);
}

void
cs_model_restart_session (CsModel *self)
{
  cs_model_stop_session (self, TRUE, restart_stopped, g_object_ref (self));
}

static void
on_upgraded (CsResult *result, gpointer data)
{
  Call *call = data;

  if (result->status != 0)
    g_warning ("Failed to upgrade Cocoon: %s", result->err);
  load_category_from_config (call->self, CS_CAT_PRIVILEGED);
  load_category_from_config (call->self, CS_CAT_CONFIG);
  refresh_now (call->self);
  call_finish (call, result->status == 0, result->err);
}

void
cs_model_upgrade (CsModel *self, CsDone done, gpointer data)
{
  const char *argv[] = { "pkexec", CS_HELPER_CLI, "upgrade", "-o", NULL };
  cs_run (argv, NULL, 0, on_upgraded, call_new (self, done, data));
}

static void
on_container_restarted (CsResult *result, gpointer data)
{
  Call *call = data;

  if (result->status != 0)
    g_warning ("Failed to restart the Cocoon container: %s", result->err);
  refresh_now (call->self);
  call_finish (call, result->status == 0, result->err);
}

void
cs_model_restart_container (CsModel *self, CsDone done, gpointer data)
{
  const char *argv[] = { "pkexec", CS_HELPER_CLI, "restart_container", NULL };
  cs_run (argv, NULL, 0, on_container_restarted, call_new (self, done, data));
}

/* ---- Privileged transactions ----------------------------------------------- */

typedef struct {
  char *plan_path;
  CsLineFn line_fn;
  CsStreamDone done;
  gpointer data;
} Tx;

static gboolean
tx_line (CsStream *stream, const char *line, gpointer user_data)
{
  Tx *tx = user_data;
  return tx->line_fn ? tx->line_fn (stream, line, tx->data) : FALSE;
}

static void
tx_done (int status, const char *error, gpointer user_data)
{
  Tx *tx = user_data;

  if (tx->plan_path)
    g_unlink (tx->plan_path);
  if (tx->done)
    tx->done (status, error, tx->data);
  g_free (tx->plan_path);
  g_free (tx);
}

void
cs_privileged_tx (JsonArray *steps, JsonObject *checkpoints, const char *dir,
                  CsLineFn line_fn, CsStreamDone done, gpointer data)
{
  g_autoptr(JsonBuilder) builder = json_builder_new ();
  g_autoptr(JsonNode) root = NULL;
  g_autoptr(GError) error = NULL;
  g_autofree char *cache = NULL;
  g_autofree char *text = NULL;
  g_autofree char *tmpl = NULL;
  Tx *tx = g_new0 (Tx, 1);
  int fd;

  json_builder_begin_object (builder);
  json_builder_set_member_name (builder, "steps");
  json_builder_add_value (builder, json_node_init_array (json_node_alloc (), steps));
  json_builder_set_member_name (builder, "checkpoints");
  if (checkpoints)
    json_builder_add_value (builder, json_node_init_object (json_node_alloc (), checkpoints));
  else
    {
      json_builder_begin_object (builder);
      json_builder_end_object (builder);
    }
  json_builder_end_object (builder);
  root = json_builder_get_root (builder);
  text = cs_json_to_string (root, FALSE);

  cache = dir ? g_strdup (dir) : cs_cache_dir ();
  g_mkdir_with_parents (cache, 0700);
  tmpl = g_build_filename (cache, "tmpXXXXXX.json", NULL);
  fd = g_mkstemp_full (tmpl, O_RDWR, 0600);
  if (fd < 0 || write (fd, text, strlen (text)) != (ssize_t) strlen (text))
    {
      if (fd >= 0)
        close (fd);
      g_free (tx);
      if (done)
        done (-1, g_strerror (errno), data);
      return;
    }
  close (fd);
  tx->plan_path = g_strdup (tmpl);
  tx->line_fn = line_fn;
  tx->done = done;
  tx->data = data;
  {
    const char *argv[] = { "pkexec", CS_HELPER_CLI, "run_tx", tx->plan_path, NULL };
    cs_stream_start (argv, NULL, TRUE, tx_line, tx_done, tx);
  }
}

typedef struct {
  Call *call;
  gboolean reload_privileged, reload_config;
  GString *output;
  gboolean restart_after;
  gboolean upgrade_after;
} SaveTx;

static gboolean
save_line (G_GNUC_UNUSED CsStream *stream, const char *line, gpointer data)
{
  SaveTx *save = data;
  g_string_append_printf (save->output, "%s\n", line);
  return FALSE;
}

static void save_chain (CsModel *self, Call *call, gboolean restart, gboolean upgrade);

static void
save_tx_done (int status, const char *error, gpointer data)
{
  SaveTx *save = data;
  CsModel *self = save->call->self;
  g_autofree char *message = NULL;

  if (status == 126)
    message = g_strdup (S_("Administrator authorization was cancelled."));
  else if (status != 0)
    {
      /* the helper's last "Error: " line */
      g_auto(GStrv) lines = g_strsplit (save->output->str, "\n", -1);
      for (int i = 0; lines[i]; i++)
        if (g_str_has_prefix (lines[i], "Error: "))
          {
            g_free (message);
            message = g_strdup (lines[i] + 7);
          }
      if (!message)
        message = g_strdup (error ? error : save->output->str);
    }
  if (save->reload_privileged)
    load_category_from_config (self, CS_CAT_PRIVILEGED);
  if (save->reload_config || status != 0)
    load_category_from_config (self, CS_CAT_CONFIG);
  g_string_free (save->output, TRUE);
  if (status == 0 && (save->restart_after || save->upgrade_after))
    save_chain (self, save->call, save->restart_after, save->upgrade_after);
  else
    call_finish (save->call, status == 0, message);
  g_free (save);
}

/* After a configuration change: stop the session, restart the container,
 * then (for the GPU and a reset) rebuild with "upgrade -o" */
typedef struct {
  Call *call;
  gboolean upgrade;
} Chain;

static void
chain_done (gboolean ok, const char *message, gpointer data)
{
  Chain *chain = data;
  call_finish (chain->call, ok, message);
  g_free (chain);
}

static void
chain_container (gboolean ok, const char *message, gpointer data)
{
  Chain *chain = data;

  if (ok && chain->upgrade)
    cs_model_upgrade (chain->call->self, chain_done, chain);
  else
    chain_done (ok, message, chain);
}

static void
chain_stopped (G_GNUC_UNUSED gboolean ok, G_GNUC_UNUSED const char *message, gpointer data)
{
  Chain *chain = data;
  cs_model_restart_container (chain->call->self, chain_container, chain);
}

static void
save_chain (CsModel *self, Call *call, gboolean restart, gboolean upgrade)
{
  Chain *chain = g_new0 (Chain, 1);

  chain->call = call;
  chain->upgrade = upgrade;
  if (restart)
    cs_model_stop_session (self, TRUE, chain_stopped, chain);
  else
    cs_model_upgrade (self, chain_done, chain);
}

static JsonNode *
string_map (GHashTable *table)
{
  JsonObject *object = json_object_new ();
  GHashTableIter iter;
  gpointer k, v;

  if (table)
    {
      g_hash_table_iter_init (&iter, table);
      while (g_hash_table_iter_next (&iter, &k, &v))
        {
          if (v)
            json_object_set_string_member (object, k, v);
          else
            json_object_set_null_member (object, k);
        }
    }
  return json_node_init_object (json_node_alloc (), object);
}

static void
run_set_props (CsModel *self, GHashTable *properties, GHashTable *config, GHashTable *expected,
               SaveTx *save)
{
  JsonArray *steps = json_array_new ();
  JsonObject *step = json_object_new ();

  (void) self;
  json_object_set_string_member (step, "action", "set_props");
  json_object_set_member (step, "set", string_map (properties));
  json_object_set_member (step, "config", string_map (config));
  if (expected)
    json_object_set_member (step, "expected", string_map (expected));
  json_array_add_object_element (steps, step);
  if (properties && g_hash_table_size (properties))
    {
      JsonObject *up = json_object_new ();
      json_object_set_string_member (up, "action", "upgrade_offline");
      json_array_add_object_element (steps, up);
    }
  save->output = g_string_new (NULL);
  cs_privileged_tx (steps, NULL, NULL, save_line, save_tx_done, save);
  json_array_unref (steps);
}

static GHashTable *
new_table (void)
{
  return g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
}

void
cs_model_set_device_info (CsModel *self, JsonObject *properties)
{
  g_clear_pointer (&self->device_properties, json_object_unref);
  self->device_properties = json_object_ref (properties);
  for (guint i = 0; i < G_N_ELEMENTS (props); i++)
    if (props[i].category == CS_CAT_PRIVILEGED && json_object_has_member (properties, props[i].nick))
      store (self, props[i].nick, cs_json_str (properties, props[i].nick, ""));
}

void
cs_model_save_privileged (CsModel *self, CsDone done, gpointer data)
{
  g_autoptr(GHashTable) values = new_table ();
  SaveTx *save = g_new0 (SaveTx, 1);

  if (self->device_properties)
    {
      JsonObjectIter iter;
      const char *key;
      JsonNode *node;
      json_object_iter_init (&iter, self->device_properties);
      while (json_object_iter_next (&iter, &key, &node))
        if (JSON_NODE_HOLDS_VALUE (node))
          g_hash_table_insert (values, g_strdup (key), g_strdup (json_node_get_string (node)));
    }
  for (guint i = 0; i < G_N_ELEMENTS (props); i++)
    if (props[i].category == CS_CAT_PRIVILEGED)
      g_hash_table_insert (values, g_strdup (props[i].nick), g_strdup (cs_model_get (self, props[i].nick)));
  save->call = call_new (self, done, data);
  save->reload_privileged = TRUE;
  run_set_props (self, values, NULL, NULL, save);
}

void
cs_model_save_privileged_values (CsModel *self, GHashTable *values, GHashTable *expected,
                                 CsDone done, gpointer data)
{
  SaveTx *save = g_new0 (SaveTx, 1);

  save->call = call_new (self, done, data);
  save->reload_privileged = TRUE;
  run_set_props (self, values, NULL, expected, save);
}

void
cs_model_restore_privileged (CsModel *self)
{
  load_category_from_config (self, CS_CAT_PRIVILEGED);
}

void
cs_model_reset_privileged (CsModel *self, CsDone done, gpointer data)
{
  g_autoptr(GHashTable) values = new_table ();
  SaveTx *save = g_new0 (SaveTx, 1);

  set_state (self, CS_CAT_PRIVILEGED, CS_PROPS_LOADING);
  for (guint i = 0; i < G_N_ELEMENTS (props); i++)
    if (props[i].category == CS_CAT_PRIVILEGED)
      {
        store (self, props[i].nick, props[i].fallback);
        g_hash_table_insert (values, g_strdup (props[i].nick), g_strdup (""));
      }
  save->call = call_new (self, done, data);
  save->reload_privileged = TRUE;
  run_set_props (self, values, NULL, NULL, save);
}

static GHashTable *
config_values (CsModel *self)
{
  GHashTable *values = new_table ();

  for (guint i = 0; i < G_N_ELEMENTS (props); i++)
    if (props[i].category == CS_CAT_CONFIG)
      g_hash_table_insert (values, g_strdup (props[i].nick), g_strdup (cs_model_get (self, props[i].nick)));
  return values;
}

void
cs_model_save_config (CsModel *self, gboolean upgrade, CsDone done, gpointer data)
{
  g_autoptr(GHashTable) values = config_values (self);
  SaveTx *save = g_new0 (SaveTx, 1);

  save->call = call_new (self, done, data);
  save->reload_config = TRUE;
  save->restart_after = TRUE;
  save->upgrade_after = upgrade;
  run_set_props (self, NULL, values, NULL, save);
}

void
cs_model_restore_config (CsModel *self)
{
  load_category_from_config (self, CS_CAT_CONFIG);
}

static void
reset_config_detected (CsResult *result, gpointer data)
{
  SaveTx *save = data;
  CsModel *self = save->call->self;
  g_autofree char *path = g_strstrip (g_strdup (result->out));
  g_autoptr(GHashTable) values = NULL;

  store (self, "images_path", *path ? path : CS_DEFAULT_IMAGES);
  values = config_values (self);
  save->upgrade_after = TRUE;
  run_set_props (self, NULL, values, NULL, save);
}

void
cs_model_reset_config (CsModel *self, CsDone done, gpointer data)
{
  const char *probe =
    "image_exists() { [ -f \"$1\" ] || [ -b \"$1\" ]; }; for dir do "
    "if image_exists \"$dir/system.img\" && image_exists \"$dir/vendor.img\"; then "
    "printf '%s\\n' \"$dir\"; break; fi; done";
  const char *argv[] = { "sh", "-c", probe, "cocoon-images",
                         "/etc/cocoon-extra/images", "/usr/share/cocoon-extra/images", NULL };
  SaveTx *save = g_new0 (SaveTx, 1);

  set_state (self, CS_CAT_CONFIG, CS_PROPS_LOADING);
  for (guint i = 0; i < G_N_ELEMENTS (props); i++)
    if (props[i].category == CS_CAT_CONFIG)
      store (self, props[i].nick, props[i].fallback);
  save->call = call_new (self, done, data);
  save->reload_config = TRUE;
  cs_run (argv, NULL, 5, reset_config_detected, save);
}

/* ---- Waiting ---------------------------------------------------------------- */

typedef struct {
  CsModel *self;
  CsSessionState state;
  gboolean boot;
  gulong handler;
  guint timeout_id;
  CsDone done;
  gpointer data;
} Wait;

static void
wait_finish (Wait *wait, gboolean ok)
{
  if (wait->handler)
    wait->self->waiting--;
  g_clear_signal_handler (&wait->handler, wait->self);
  g_clear_handle_id (&wait->timeout_id, g_source_remove);
  if (wait->done)
    wait->done (ok, NULL, wait->data);
  g_object_unref (wait->self);
  g_free (wait);
}

static gboolean
wait_reached (Wait *wait)
{
  return wait->boot ? wait->self->boot_completed : wait->self->session == wait->state;
}

static void
wait_notify (G_GNUC_UNUSED GObject *object, G_GNUC_UNUSED GParamSpec *pspec, gpointer data)
{
  Wait *wait = data;
  if (wait_reached (wait))
    wait_finish (wait, TRUE);
}

static gboolean
wait_timeout (gpointer data)
{
  Wait *wait = data;
  wait->timeout_id = 0;
  wait_finish (wait, FALSE);
  return G_SOURCE_REMOVE;
}

static void
wait_start (CsModel *self, CsSessionState state, gboolean boot, guint timeout, CsDone done, gpointer data)
{
  Wait *wait = g_new0 (Wait, 1);

  wait->self = g_object_ref (self);
  wait->state = state;
  wait->boot = boot;
  wait->done = done;
  wait->data = data;
  if (wait_reached (wait))
    {
      wait_finish (wait, TRUE);
      return;
    }
  wait->handler = g_signal_connect (self, boot ? "notify::boot-completed" : "notify::session",
                                    G_CALLBACK (wait_notify), wait);
  wait->timeout_id = g_timeout_add_seconds (timeout, wait_timeout, wait);
  self->waiting++;
  retry_status (self);
}

void
cs_model_wait_session (CsModel *self, CsSessionState state, guint timeout, CsDone done, gpointer data)
{
  wait_start (self, state, FALSE, timeout, done, data);
}

void
cs_model_wait_boot (CsModel *self, guint timeout, CsDone done, gpointer data)
{
  refresh_now (self);
  wait_start (self, CS_SESSION_RUNNING, TRUE, timeout, done, data);
}
