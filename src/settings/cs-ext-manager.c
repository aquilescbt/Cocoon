/* cs-ext-manager.c: Cocoon Settings, the extension manager: catalog
 * refresh, installed records, downloads, package builds and the privileged
 * transaction (ported from Waydroid Helper's extensions/manager.py,
 * repository.py, downloader.py, runner.py and systemd_user.py)
 *
 * Copyright 2027 aquilescbt
 * Ported to C from Waydroid Helper (https://github.com/ayasa520/waydroid-helper),
 * Copyright 2024 rikka (ayasa520) and contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "cs-ext-internal.h"

#include <glib/gstdio.h>
#include <unistd.h>

#include <errno.h>
#include <fcntl.h>
#include <libsoup/soup.h>
#include <linux/fs.h>
#include <string.h>
#include <sys/ioctl.h>

#define DEFAULT_REMOTE "https://raw.githubusercontent.com/waydroid-helper/extension-catalog/main/"
#define HOOKS_FILENAME "hooks.yaml"
#define CHUNK_SIZE (64 * 1024)

typedef struct {
  char *stage;
  char *message;
  double fraction;
} Progress;

static void
progress_free (gpointer data)
{
  Progress *p = data;
  g_free (p->stage);
  g_free (p->message);
  g_free (p);
}

struct _CsExtManager {
  GObject parent_instance;

  CsExtState state;
  char *error_message;
  gboolean refreshing;
  gboolean fetching;
  GQueue fetch_waiters;

  CsCatalog *catalog;
  GHashTable *installed; /* id -> record (JsonObject, ref) */

  char *storage_dir, *cache_dir, *remote;
  SoupSession *meta_session, *download_session;

  char *active_ext, *active_release, *active_kind;
  gboolean saving;
  GHashTable *progress; /* id -> Progress */
  GHashTable *logs;     /* id -> GPtrArray of char* */
};

enum { PROP_0, PROP_STATE, PROP_REFRESHING, N_PROPS };
static GParamSpec *pspecs[N_PROPS];

enum {
  SIG_REFRESH_FINISHED,
  SIG_CATALOG_UPDATED,
  SIG_INSTALLED_CHANGED,
  SIG_OP_STARTED,
  SIG_OP_PROGRESS,
  SIG_OP_LOG,
  SIG_OP_COMPLETED,
  SIG_OP_FAILED,
  N_SIGNALS
};
static guint signals[N_SIGNALS];

G_DEFINE_FINAL_TYPE (CsExtManager, cs_ext_manager, G_TYPE_OBJECT)

static void
cs_ext_manager_get_property (GObject *object, guint id, GValue *value, GParamSpec *pspec)
{
  CsExtManager *self = CS_EXT_MANAGER (object);

  switch (id)
    {
    case PROP_STATE: g_value_set_int (value, self->state); break;
    case PROP_REFRESHING: g_value_set_boolean (value, self->refreshing); break;
    default: G_OBJECT_WARN_INVALID_PROPERTY_ID (object, id, pspec);
    }
}

static void
cs_ext_manager_finalize (GObject *object)
{
  CsExtManager *self = CS_EXT_MANAGER (object);

  g_free (self->error_message);
  cs_catalog_unref (self->catalog);
  g_hash_table_unref (self->installed);
  g_free (self->storage_dir);
  g_free (self->cache_dir);
  g_free (self->remote);
  g_clear_object (&self->meta_session);
  g_clear_object (&self->download_session);
  g_free (self->active_ext);
  g_free (self->active_release);
  g_free (self->active_kind);
  g_hash_table_unref (self->progress);
  g_hash_table_unref (self->logs);
  G_OBJECT_CLASS (cs_ext_manager_parent_class)->finalize (object);
}

static void
cs_ext_manager_class_init (CsExtManagerClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GType type = G_TYPE_FROM_CLASS (klass);

  object_class->get_property = cs_ext_manager_get_property;
  object_class->finalize = cs_ext_manager_finalize;
  pspecs[PROP_STATE] = g_param_spec_int ("state", NULL, NULL, 0, 3, 0, G_PARAM_READABLE);
  pspecs[PROP_REFRESHING] = g_param_spec_boolean ("refreshing", NULL, NULL, FALSE, G_PARAM_READABLE);
  g_object_class_install_properties (object_class, N_PROPS, pspecs);

  signals[SIG_REFRESH_FINISHED] = g_signal_new ("refresh-finished", type, G_SIGNAL_RUN_FIRST, 0, NULL, NULL,
                                                NULL, G_TYPE_NONE, 1, G_TYPE_BOOLEAN);
  signals[SIG_CATALOG_UPDATED] = g_signal_new ("catalog-updated", type, G_SIGNAL_RUN_FIRST, 0, NULL, NULL,
                                               NULL, G_TYPE_NONE, 0);
  signals[SIG_INSTALLED_CHANGED] = g_signal_new ("installed-changed", type, G_SIGNAL_RUN_FIRST, 0, NULL, NULL,
                                                 NULL, G_TYPE_NONE, 0);
  signals[SIG_OP_STARTED] = g_signal_new ("operation-started", type, G_SIGNAL_RUN_FIRST, 0, NULL, NULL, NULL,
                                          G_TYPE_NONE, 3, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
  signals[SIG_OP_PROGRESS] = g_signal_new ("operation-progress", type, G_SIGNAL_RUN_FIRST, 0, NULL, NULL, NULL,
                                           G_TYPE_NONE, 5, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING,
                                           G_TYPE_STRING, G_TYPE_DOUBLE);
  signals[SIG_OP_LOG] = g_signal_new ("operation-log", type, G_SIGNAL_RUN_FIRST, 0, NULL, NULL, NULL,
                                      G_TYPE_NONE, 2, G_TYPE_STRING, G_TYPE_STRING);
  signals[SIG_OP_COMPLETED] = g_signal_new ("operation-completed", type, G_SIGNAL_RUN_FIRST, 0, NULL, NULL, NULL,
                                            G_TYPE_NONE, 4, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING,
                                            G_TYPE_STRING);
  signals[SIG_OP_FAILED] = g_signal_new ("operation-failed", type, G_SIGNAL_RUN_FIRST, 0, NULL, NULL, NULL,
                                         G_TYPE_NONE, 3, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
}

/* Like the Python Settings (httpx), the proxy variables of the environment
 * count; otherwise the system's proxy settings do */
static void
use_env_proxy (SoupSession *session)
{
  const char *https = g_getenv ("https_proxy");
  const char *http = g_getenv ("http_proxy");
  const char *all = g_getenv ("all_proxy");
  const char *no = g_getenv ("no_proxy");
  g_autoptr(GProxyResolver) resolver = NULL;
  g_auto(GStrv) ignore = NULL;

  if (!https) https = g_getenv ("HTTPS_PROXY");
  if (!http) http = g_getenv ("HTTP_PROXY");
  if (!all) all = g_getenv ("ALL_PROXY");
  if (!no) no = g_getenv ("NO_PROXY");
  if (!(https && *https) && !(http && *http) && !(all && *all))
    return;
  ignore = no && *no ? g_strsplit (no, ",", -1) : NULL;
  resolver = g_simple_proxy_resolver_new (all && *all ? all : NULL, ignore);
  if (https && *https)
    g_simple_proxy_resolver_set_uri_proxy (G_SIMPLE_PROXY_RESOLVER (resolver), "https", https);
  if (http && *http)
    g_simple_proxy_resolver_set_uri_proxy (G_SIMPLE_PROXY_RESOLVER (resolver), "http", http);
  soup_session_set_proxy_resolver (session, resolver);
}

static void
cs_ext_manager_init (CsExtManager *self)
{
  const char *remote = g_getenv ("WAYDROID_EXTENSIONS_REMOTE");

  self->catalog = cs_catalog_new_empty ();
  self->installed = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, (GDestroyNotify) json_object_unref);
  self->storage_dir = cs_data_dir ();
  self->cache_dir = cs_cache_dir ();
  remote = remote && *remote ? remote : DEFAULT_REMOTE;
  self->remote = g_str_has_suffix (remote, "/") ? g_strdup (remote) : g_strconcat (remote, "/", NULL);
  self->meta_session = soup_session_new_with_options ("timeout", 30, "user-agent", "Cocoon-Settings", NULL);
  self->download_session = soup_session_new_with_options ("timeout", 60, "user-agent", "Cocoon-Settings", NULL);
  use_env_proxy (self->meta_session);
  use_env_proxy (self->download_session);
  self->progress = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, progress_free);
  self->logs = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, (GDestroyNotify) g_ptr_array_unref);
  g_queue_init (&self->fetch_waiters);
  g_mkdir_with_parents (self->storage_dir, 0755);
  g_mkdir_with_parents (self->cache_dir, 0755);
}

static void
set_state (CsExtManager *self, CsExtState state)
{
  if (self->state == state)
    return;
  self->state = state;
  g_object_notify_by_pspec (G_OBJECT (self), pspecs[PROP_STATE]);
}

static void
set_refreshing (CsExtManager *self, gboolean refreshing)
{
  if (self->refreshing == refreshing)
    return;
  self->refreshing = refreshing;
  g_object_notify_by_pspec (G_OBJECT (self), pspecs[PROP_REFRESHING]);
}

static gboolean
array_contains_str (JsonArray *array, const char *s)
{
  for (guint i = 0; array && s && i < json_array_get_length (array); i++)
    if (g_strcmp0 (json_array_get_string_element (array, i), s) == 0)
      return TRUE;
  return FALSE;
}

/* ---- Queries -------------------------------------------------------------------- */

const char *
cs_ext_manager_android_version (G_GNUC_UNUSED CsExtManager *self)
{
  return cs_model_android_version (cs_model_get_default ());
}

const char *cs_ext_manager_arch (G_GNUC_UNUSED CsExtManager *self) { return cs_host_arch (); }
CsExtState cs_ext_manager_state (CsExtManager *self) { return self->state; }
const char *cs_ext_manager_error (CsExtManager *self) { return self->error_message ? self->error_message : ""; }
gboolean cs_ext_manager_refreshing (CsExtManager *self) { return self->refreshing; }
gboolean cs_ext_manager_is_busy (CsExtManager *self) { return self->active_ext != NULL; }
const char *cs_ext_manager_active (CsExtManager *self) { return self->active_ext; }

GPtrArray *
cs_ext_manager_categories (CsExtManager *self)
{
  return g_ptr_array_ref (self->catalog->categories);
}

JsonObject *
cs_ext_manager_extension (CsExtManager *self, const char *id)
{
  return id ? g_hash_table_lookup (self->catalog->by_id, id) : NULL;
}

JsonObject *
cs_ext_manager_category (CsExtManager *self, const char *id)
{
  return id ? g_hash_table_lookup (self->catalog->cat_by_id, id) : NULL;
}

static gboolean
match_query (JsonObject *ext, const char *query)
{
  g_autofree char *q = g_utf8_strdown (query, -1);
  g_auto(GStrv) terms = g_strsplit_set (g_strstrip (q), " \t\n", -1);
  GString *hay = g_string_new (NULL);
  g_autofree char *haystack = NULL;
  JsonArray *variants = cs_ext_variants (ext);
  gboolean ok = TRUE;

  for (const char *const *k = (const char *const[]) { "id", "name", "summary", "description", "category", NULL }; *k; k++)
    g_string_append_printf (hay, "%s ", cs_json_str (ext, *k, ""));
  for (const char *const *k = (const char *const[]) { "tags", "provides", NULL }; *k; k++)
    {
      g_auto(GStrv) items = cs_json_strv (ext, *k);
      for (int i = 0; items[i]; i++)
        g_string_append_printf (hay, "%s ", items[i]);
    }
  for (guint i = 0; variants && i < json_array_get_length (variants); i++)
    g_string_append_printf (hay, "%s ", cs_json_str (json_array_get_object_element (variants, i), "name", ""));
  for (guint i = 0; variants && i < json_array_get_length (variants); i++)
    g_string_append_printf (hay, "%s ", cs_json_str (json_array_get_object_element (variants, i), "description", ""));
  haystack = g_utf8_strdown (hay->str, -1);
  g_string_free (hay, TRUE);
  for (int i = 0; terms[i]; i++)
    if (*terms[i] && !strstr (haystack, terms[i]))
      ok = FALSE;
  return ok;
}

GPtrArray *
cs_ext_manager_extensions (CsExtManager *self, const char *category, const char *query, gboolean compatible_only)
{
  GPtrArray *out = g_ptr_array_new ();

  for (guint i = 0; i < self->catalog->extensions->len; i++)
    {
      JsonObject *ext = self->catalog->extensions->pdata[i];
      if (category && g_strcmp0 (cs_json_str (ext, "category", ""), category) != 0)
        continue;
      if (query && *query && !match_query (ext, query))
        {
          JsonObject *cat = cs_ext_manager_category (self, cs_json_str (ext, "category", ""));
          g_autofree char *q = g_utf8_casefold (g_strstrip (g_strdup (query)), -1);
          g_autofree char *name = cat ? g_utf8_casefold (cs_json_str (cat, "name", ""), -1) : NULL;
          if (!name || !strstr (name, q))
            continue;
        }
      if (compatible_only && !cs_ext_manager_has_compatible (self, ext, NULL))
        continue;
      g_ptr_array_add (out, ext);
    }
  return out;
}

GPtrArray *
cs_ext_manager_installed_list (CsExtManager *self)
{
  GPtrArray *out = g_ptr_array_new ();
  g_autoptr(GList) keys = g_hash_table_get_keys (self->installed);

  keys = g_list_sort (keys, (GCompareFunc) g_strcmp0);
  for (GList *l = keys; l; l = l->next)
    g_ptr_array_add (out, g_hash_table_lookup (self->installed, l->data));
  return out;
}

JsonObject *
cs_ext_manager_installed (CsExtManager *self, const char *id)
{
  return id ? g_hash_table_lookup (self->installed, id) : NULL;
}

CsCompat *
cs_ext_manager_check (CsExtManager *self, JsonObject *release)
{
  return cs_check_compat (release, cs_host_arch (), cs_ext_manager_android_version (self));
}

gboolean
cs_ext_manager_has_compatible (CsExtManager *self, JsonObject *ext, const char *variant)
{
  return cs_has_compatible (ext, cs_host_arch (), cs_ext_manager_android_version (self), variant);
}

JsonObject *
cs_ext_manager_recommend_variant (CsExtManager *self, JsonObject *ext)
{
  return cs_recommend_variant (ext, cs_host_arch (), cs_ext_manager_android_version (self));
}

JsonObject *
cs_ext_manager_recommend_release (CsExtManager *self, JsonObject *ext, const char *variant)
{
  return cs_recommend_release (ext, cs_host_arch (), cs_ext_manager_android_version (self), variant);
}

GPtrArray *
cs_ext_manager_conflicts (CsExtManager *self, JsonObject *ext)
{
  return cs_detect_conflicts (ext, self->installed, self->catalog);
}

JsonObject *
cs_ext_manager_find_update (CsExtManager *self, const char *ext_id, gboolean include_blocked)
{
  JsonObject *ext = cs_ext_manager_extension (self, ext_id);
  JsonObject *record = cs_ext_manager_installed (self, ext_id);

  if (!ext || !record)
    return NULL;
  return cs_find_update (ext, record, cs_host_arch (), cs_ext_manager_android_version (self), include_blocked);
}

CsPlan *
cs_ext_manager_plan_install (CsExtManager *self, const char *ext_id, const char *release_id)
{
  JsonObject *ext = cs_ext_manager_extension (self, ext_id);
  JsonObject *rel = ext ? cs_ext_release (ext, release_id) : NULL;

  if (!rel)
    return NULL;
  return cs_plan_install_new (ext, rel, self->installed, self->catalog, cs_host_arch (),
                              cs_ext_manager_android_version (self));
}

CsPlan *
cs_ext_manager_plan_uninstall (CsExtManager *self, const char *ext_id)
{
  JsonObject *record = cs_ext_manager_installed (self, ext_id);

  if (!record)
    return NULL;
  return cs_plan_uninstall_new (cs_ext_manager_extension (self, ext_id), record);
}

/* Syscalls whose last installed requester leaves in this operation */
GPtrArray *
cs_ext_manager_seccomp_candidates (CsExtManager *self, CsPlan *plan)
{
  g_autoptr(GHashTable) replaced = g_hash_table_new (g_str_hash, g_str_equal);
  g_autoptr(GHashTable) outgoing = g_hash_table_new (g_str_hash, g_str_equal);
  g_autoptr(GHashTable) remaining = g_hash_table_new (g_str_hash, g_str_equal);
  GPtrArray *out = g_ptr_array_new_with_free_func (g_free);
  GHashTableIter iter;
  gpointer key, value;

  for (guint i = 0; i < plan->conflicts->len; i++)
    g_hash_table_add (replaced, ((CsConflict *) plan->conflicts->pdata[i])->extension_id);
  g_hash_table_add (replaced, (gpointer) cs_ext_id (plan->extension));
  g_hash_table_iter_init (&iter, self->installed);
  while (g_hash_table_iter_next (&iter, &key, &value))
    {
      JsonArray *calls = cs_json_array (cs_rel_hooks (value), "seccomp_allow");
      GHashTable *dest = g_hash_table_contains (replaced, cs_json_str (value, "extension_id", "")) ? outgoing : remaining;
      for (guint i = 0; calls && i < json_array_get_length (calls); i++)
        g_hash_table_add (dest, (gpointer) json_array_get_string_element (calls, i));
    }
  if (plan->release)
    {
      JsonArray *calls = cs_json_array (cs_rel_hooks (plan->release), "seccomp_allow");
      for (guint i = 0; calls && i < json_array_get_length (calls); i++)
        g_hash_table_add (remaining, (gpointer) json_array_get_string_element (calls, i));
    }
  g_hash_table_iter_init (&iter, outgoing);
  while (g_hash_table_iter_next (&iter, &key, NULL))
    if (!g_hash_table_contains (remaining, key))
      g_ptr_array_add (out, g_strdup (key));
  g_ptr_array_sort_values (out, (GCompareFunc) g_strcmp0);
  return out;
}

GPtrArray *
cs_ext_manager_logs (CsExtManager *self, const char *ext_id)
{
  return g_hash_table_lookup (self->logs, ext_id);
}

gboolean
cs_ext_manager_last_progress (CsExtManager *self, const char *ext_id, const char **stage,
                              const char **message, double *fraction)
{
  Progress *p = g_hash_table_lookup (self->progress, ext_id);

  if (!p)
    return FALSE;
  *stage = p->stage;
  *message = p->message;
  *fraction = p->fraction;
  return TRUE;
}

/* ---- Installed records --------------------------------------------------------------- */

static GHashTable *
load_local_records (CsExtManager *self)
{
  g_autofree char *dir_path = g_build_filename (self->storage_dir, "local_v2", NULL);
  g_autoptr(GDir) dir = g_dir_open (dir_path, 0, NULL);
  GHashTable *installed = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, (GDestroyNotify) json_object_unref);
  g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func (g_free);
  const char *name;

  while (dir && (name = g_dir_read_name (dir)))
    g_ptr_array_add (names, g_strdup (name));
  g_ptr_array_sort_values (names, (GCompareFunc) g_strcmp0);
  for (guint i = 0; i < names->len; i++)
    {
      g_autofree char *path = g_build_filename (dir_path, names->pdata[i], "record.json", NULL);
      g_autoptr(GError) error = NULL;
      g_autoptr(JsonNode) node = NULL;
      JsonObject *record;

      if (!g_file_test (path, G_FILE_TEST_IS_REGULAR))
        continue;
      node = cs_json_parse_file (path, &error);
      if (!node || !JSON_NODE_HOLDS_OBJECT (node) ||
          !(record = cs_record_normalize (json_node_get_object (node), &error)))
        {
          g_warning ("Skipping corrupted v2 installed record %s: %s", path, error ? error->message : "invalid");
          continue;
        }
      g_hash_table_insert (installed, g_strdup (cs_json_str (record, "extension_id", "")), record);
    }
  return installed;
}

static GHashTable *
load_installed (CsExtManager *self, CsCatalog *catalog)
{
  GHashTable *installed = load_local_records (self);
  g_autofree char *legacy_path = g_build_filename (self->storage_dir, "local", NULL);
  g_autoptr(GDir) dir = g_dir_open (legacy_path, 0, NULL);
  g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func (g_free);
  const char *name;

  while (dir && (name = g_dir_read_name (dir)))
    g_ptr_array_add (names, g_strdup (name));
  g_ptr_array_sort_values (names, (GCompareFunc) g_strcmp0);
  for (guint i = 0; i < names->len; i++)
    {
      g_autofree char *desc_path = g_build_filename (legacy_path, names->pdata[i], "desc", NULL);
      g_autofree char *install_path = g_build_filename (legacy_path, names->pdata[i], "install", NULL);
      g_autoptr(GError) error = NULL;
      g_autoptr(JsonNode) desc = NULL;
      g_autoptr(JsonNode) hooks = NULL;
      JsonObject *record;

      if (!g_file_test (desc_path, G_FILE_TEST_IS_REGULAR))
        continue;
      desc = cs_json_parse_file (desc_path, &error);
      if (!desc || !JSON_NODE_HOLDS_OBJECT (desc))
        {
          g_warning ("Skipping unreadable legacy record %s: %s", desc_path, error ? error->message : "invalid");
          continue;
        }
      if (g_file_test (install_path, G_FILE_TEST_IS_REGULAR))
        {
          g_autofree char *text = NULL;
          gsize length;
          if (g_file_get_contents (install_path, &text, &length, NULL))
            hooks = cs_yaml_parse (text, length, &error);
          if (!hooks)
            {
              g_warning ("Skipping unreadable legacy record %s: %s", desc_path, error ? error->message : "");
              continue;
            }
          if (JSON_NODE_HOLDS_NULL (hooks))
            {
              json_node_unref (hooks);
              hooks = json_node_init_object (json_node_alloc (), json_object_new ());
            }
        }
      record = cs_record_from_legacy (json_node_get_object (desc), names->pdata[i], catalog, hooks);
      if (!record)
        continue;
      if (!g_hash_table_contains (installed, cs_json_str (record, "extension_id", "")))
        g_hash_table_insert (installed, g_strdup (cs_json_str (record, "extension_id", "")), record);
      else
        json_object_unref (record);
    }
  return installed;
}

static char *
installed_fingerprint (GHashTable *installed)
{
  g_autoptr(GList) keys = g_list_sort (g_hash_table_get_keys (installed), (GCompareFunc) g_strcmp0);
  GString *s = g_string_new (NULL);

  for (GList *l = keys; l; l = l->next)
    {
      g_autofree char *f = cs_object_fingerprint (g_hash_table_lookup (installed, l->data));
      g_string_append_printf (s, "%s\n", f);
    }
  return g_string_free (s, FALSE);
}

/* Keep the previous records until both the helper and the local write
 * succeed: stage, then commit (rename), or roll back. */
typedef struct {
  char *staging;
  GPtrArray *olds;    /* original dir paths */
  GPtrArray *backups; /* where they went */
  char *pending;      /* staged new record dir, or NULL */
  char *published;
  char *dest;
} RecordTx;

static void
remove_tree (const char *path)
{
  g_autoptr(GFile) file = g_file_new_for_path (path);
  g_autoptr(GFileEnumerator) children = NULL;
  GFileInfo *info;

  if (g_file_query_file_type (file, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL) == G_FILE_TYPE_DIRECTORY)
    {
      children = g_file_enumerate_children (file, G_FILE_ATTRIBUTE_STANDARD_NAME,
                                            G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
      while (children && (info = g_file_enumerator_next_file (children, NULL, NULL)))
        {
          g_autofree char *child = g_build_filename (path, g_file_info_get_name (info), NULL);
          remove_tree (child);
          g_object_unref (info);
        }
    }
  g_file_delete (file, NULL, NULL);
}

static void
record_tx_free (RecordTx *tx)
{
  if (!tx)
    return;
  if (tx->staging)
    remove_tree (tx->staging);
  g_free (tx->staging);
  g_ptr_array_unref (tx->olds);
  g_ptr_array_unref (tx->backups);
  g_free (tx->pending);
  g_free (tx->published);
  g_free (tx->dest);
  g_free (tx);
}

static RecordTx *
record_tx_new (CsExtManager *self, JsonObject *new_record, GPtrArray *removed, GError **error)
{
  RecordTx *tx = g_new0 (RecordTx, 1);
  g_autofree char *tmpl = g_build_filename (self->storage_dir, ".ext-records-XXXXXX", NULL);
  g_autoptr(GPtrArray) records = g_ptr_array_new ();

  tx->olds = g_ptr_array_new_with_free_func (g_free);
  tx->backups = g_ptr_array_new_with_free_func (g_free);
  g_mkdir_with_parents (self->storage_dir, 0755);
  if (!g_mkdtemp (tmpl))
    {
      g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (errno), "%s", g_strerror (errno));
      record_tx_free (tx);
      return NULL;
    }
  tx->staging = g_strdup (tmpl);
  for (guint i = 0; removed && i < removed->len; i++)
    g_ptr_array_add (records, removed->pdata[i]);
  if (new_record)
    g_ptr_array_add (records, new_record);
  for (guint i = 0; i < records->len; i++)
    {
      JsonObject *r = records->pdata[i];
      g_autofree char *v2 = g_build_filename (self->storage_dir, "local_v2", cs_json_str (r, "extension_id", ""), NULL);
      const char *legacy = cs_json_str (r, "legacy_dir_name", NULL);
      g_autofree char *old_legacy = legacy ? g_build_filename (self->storage_dir, "local", legacy, NULL) : NULL;
      for (const char *const *p = (const char *const[]) { v2, old_legacy, NULL }; *p; p++)
        {
          gboolean seen = FALSE;
          for (guint j = 0; j < tx->olds->len; j++)
            seen |= g_str_equal (tx->olds->pdata[j], *p);
          if (seen || !g_file_test (*p, G_FILE_TEST_IS_DIR))
            continue;
          g_ptr_array_add (tx->olds, g_strdup (*p));
          g_ptr_array_add (tx->backups, g_strdup_printf ("%s/%u", tx->staging, tx->backups->len));
        }
    }
  if (new_record)
    {
      g_autofree char *record_path = NULL;
      g_autofree char *text = cs_object_fingerprint (new_record);
      g_autoptr(JsonNode) node = json_node_init_object (json_node_alloc (), new_record);
      g_autofree char *pretty = cs_json_to_string (node, TRUE);
      g_autofree char *v2_dir = g_build_filename (self->storage_dir, "local_v2", NULL);
      tx->pending = g_build_filename (tx->staging, "new", NULL);
      g_mkdir (tx->pending, 0755);
      record_path = g_build_filename (tx->pending, "record.json", NULL);
      if (!g_file_set_contents (record_path, pretty, -1, error))
        {
          record_tx_free (tx);
          return NULL;
        }
      g_mkdir_with_parents (v2_dir, 0755);
      tx->dest = g_build_filename (v2_dir, cs_json_str (new_record, "extension_id", ""), NULL);
    }
  return tx;
}

static gboolean
record_tx_commit (RecordTx *tx, GError **error)
{
  for (guint i = 0; i < tx->olds->len; i++)
    if (g_rename (tx->olds->pdata[i], tx->backups->pdata[i]) != 0)
      {
        g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (errno), "%s: %s",
                     (char *) tx->olds->pdata[i], g_strerror (errno));
        return FALSE;
      }
  if (tx->pending)
    {
      if (g_rename (tx->pending, tx->dest) != 0)
        {
          g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (errno), "%s: %s", tx->dest, g_strerror (errno));
          return FALSE;
        }
      tx->published = g_strdup (tx->dest);
    }
  return TRUE;
}

static void
record_tx_rollback (RecordTx *tx)
{
  if (tx->published)
    g_rename (tx->published, tx->pending);
  for (int i = tx->olds->len - 1; i >= 0; i--)
    if (g_file_test (tx->backups->pdata[i], G_FILE_TEST_EXISTS))
      g_rename (tx->backups->pdata[i], tx->olds->pdata[i]);
}

/* ---- Catalog refresh -------------------------------------------------------------------- */

static void
commit_catalog (CsExtManager *self, CsCatalog *catalog)
{
  GHashTable *installed = load_installed (self, catalog);
  gboolean catalog_changed = !g_str_equal (catalog->fingerprint, self->catalog->fingerprint);
  g_autofree char *a = installed_fingerprint (installed);
  g_autofree char *b = installed_fingerprint (self->installed);
  gboolean installed_changed = !g_str_equal (a, b);
  gboolean was_ready = self->state == CS_EXT_READY;

  cs_catalog_unref (self->catalog);
  self->catalog = cs_catalog_ref (catalog);
  g_hash_table_unref (self->installed);
  self->installed = installed;
  g_clear_pointer (&self->error_message, g_free);
  if (!was_ready)
    set_state (self, CS_EXT_READY);
  if (catalog_changed || !was_ready)
    g_signal_emit (self, signals[SIG_CATALOG_UPDATED], 0);
  if (installed_changed || !was_ready)
    g_signal_emit (self, signals[SIG_INSTALLED_CHANGED], 0);
}

static void
record_refresh_failure (CsExtManager *self, const char *message)
{
  g_warning ("Failed to refresh v2 extension catalog: %s", message);
  g_free (self->error_message);
  self->error_message = g_strdup (message);
  if (self->state == CS_EXT_LOADING)
    {
      g_hash_table_unref (self->installed);
      self->installed = load_installed (self, self->catalog);
      set_state (self, CS_EXT_ERROR);
      g_signal_emit (self, signals[SIG_INSTALLED_CHANGED], 0);
    }
  else if (self->state != CS_EXT_READY)
    set_state (self, CS_EXT_ERROR);
}

typedef void (*FetchDone) (GBytes *bytes, const char *error, gpointer data);

typedef struct {
  FetchDone done;
  gpointer data;
  gboolean optional;
  char *url;
} Fetch;

static void
fetch_finished (GObject *source, GAsyncResult *res, gpointer user_data)
{
  Fetch *f = user_data;
  g_autoptr(GError) error = NULL;
  g_autoptr(GBytes) bytes = soup_session_send_and_read_finish (SOUP_SESSION (source), res, &error);
  SoupMessage *msg = soup_session_get_async_result_message (SOUP_SESSION (source), res);
  guint status = msg ? soup_message_get_status (msg) : 0;

  if (error)
    f->done (NULL, error->message, f->data);
  else if (f->optional && status == 404)
    f->done (NULL, NULL, f->data);
  else if (!SOUP_STATUS_IS_SUCCESSFUL (status))
    {
      g_autofree char *message = g_strdup_printf ("Client error '%u %s' for url '%s'", status,
                                                  soup_message_get_reason_phrase (msg), f->url);
      f->done (NULL, message, f->data);
    }
  else
    f->done (bytes, NULL, f->data);
  g_free (f->url);
  g_free (f);
}

/* Catalog and hooks: same freshness and missing-file rules (file:// too) */
static void
fetch_metadata (CsExtManager *self, const char *url, gboolean optional, FetchDone done, gpointer data)
{
  if (g_str_has_prefix (url, "file://"))
    {
      g_autofree char *path = g_filename_from_uri (url, NULL, NULL);
      g_autofree char *contents = NULL;
      gsize length = 0;
      g_autoptr(GError) error = NULL;
      if (path && g_file_get_contents (path, &contents, &length, &error))
        {
          g_autoptr(GBytes) bytes = g_bytes_new_take (g_steal_pointer (&contents), length);
          done (bytes, NULL, data);
        }
      else if (optional && error && g_error_matches (error, G_FILE_ERROR, G_FILE_ERROR_NOENT))
        done (NULL, NULL, data);
      else
        done (NULL, error ? error->message : url, data);
      return;
    }
  {
    SoupMessage *msg = soup_message_new ("GET", url);
    Fetch *f = g_new0 (Fetch, 1);
    if (!msg)
      {
        done (NULL, url, data);
        g_free (f);
        return;
      }
    soup_message_headers_replace (soup_message_get_request_headers (msg), "Cache-Control", "no-cache");
    soup_message_headers_replace (soup_message_get_request_headers (msg), "Pragma", "no-cache");
    f->done = done;
    f->data = data;
    f->optional = optional;
    f->url = g_strdup (url);
    soup_session_send_and_read_async (self->meta_session, msg, G_PRIORITY_DEFAULT, NULL, fetch_finished, f);
    g_object_unref (msg);
  }
}

static char *
remote_url (CsExtManager *self, const char *rel)
{
  while (*rel == '/')
    rel++;
  return g_strconcat (self->remote, rel, NULL);
}

typedef void (*IndexDone) (CsCatalog *catalog, const char *error, gpointer data);

typedef struct {
  CsExtManager *self;
  IndexDone done;
  gpointer data;
} IndexFetch;

static void
on_index (GBytes *bytes, const char *error, gpointer data)
{
  IndexFetch *f = data;
  g_autoptr(GError) parse_error = NULL;
  g_autoptr(JsonParser) parser = json_parser_new ();
  CsCatalog *catalog = NULL;

  if (error)
    {
      f->done (NULL, error, f->data);
      goto out;
    }
  if (!json_parser_load_from_data (parser, g_bytes_get_data (bytes, NULL), g_bytes_get_size (bytes), &parse_error) ||
      !(catalog = cs_catalog_parse (json_parser_get_root (parser), &parse_error)))
    {
      f->done (NULL, parse_error->message, f->data);
      goto out;
    }
  if (!g_str_has_prefix (f->self->remote, "file://"))
    {
      g_autofree char *cache = g_build_filename (f->self->storage_dir, "extension-catalog.json", NULL);
      g_autoptr(GError) write_error = NULL;
      if (!cs_write_json_atomic (cache, json_parser_get_root (parser), &write_error))
        g_warning ("Failed to cache v2 index %s: %s", cache, write_error->message);
    }
  f->done (catalog, NULL, f->data);
  cs_catalog_unref (catalog);
out:
  g_object_unref (f->self);
  g_free (f);
}

static void
fetch_index (CsExtManager *self, IndexDone done, gpointer data)
{
  g_autofree char *url = remote_url (self, "index.json");
  IndexFetch *f = g_new0 (IndexFetch, 1);

  f->self = g_object_ref (self);
  f->done = done;
  f->data = data;
  fetch_metadata (self, url, FALSE, on_index, f);
}

static CsCatalog *
load_cached_index (CsExtManager *self)
{
  g_autofree char *cache = g_build_filename (self->storage_dir, "extension-catalog.json", NULL);
  g_autoptr(GError) error = NULL;
  g_autoptr(JsonNode) node = NULL;
  CsCatalog *catalog;

  if (g_str_has_prefix (self->remote, "file://"))
    return NULL;
  node = cs_json_parse_file (cache, &error);
  if (!node)
    {
      if (!g_error_matches (error, G_FILE_ERROR, G_FILE_ERROR_NOENT))
        g_warning ("Failed to read cached v2 index %s: %s", cache, error->message);
      return NULL;
    }
  catalog = cs_catalog_parse (node, &error);
  if (!catalog)
    g_warning ("Failed to read cached v2 index %s: %s", cache, error->message);
  return catalog;
}

/* one catalog fetch at a time (refresh or preparing an install) */
typedef void (*LockedFn) (CsExtManager *self, gpointer data);

typedef struct {
  LockedFn fn;
  gpointer data;
} Waiter;

static void
fetch_lock (CsExtManager *self, LockedFn fn, gpointer data)
{
  if (!self->fetching)
    {
      self->fetching = TRUE;
      fn (self, data);
      return;
    }
  Waiter *w = g_new0 (Waiter, 1);
  w->fn = fn;
  w->data = data;
  g_queue_push_tail (&self->fetch_waiters, w);
}

static void
fetch_unlock (CsExtManager *self)
{
  Waiter *w = g_queue_pop_head (&self->fetch_waiters);

  if (!w)
    {
      self->fetching = FALSE;
      return;
    }
  w->fn (self, w->data);
  g_free (w);
}

static void
on_refresh_index (CsCatalog *catalog, const char *error, gpointer data)
{
  CsExtManager *self = data;
  gboolean success = catalog != NULL;

  if (catalog)
    commit_catalog (self, catalog);
  else
    record_refresh_failure (self, error);
  fetch_unlock (self);
  set_refreshing (self, FALSE);
  g_signal_emit (self, signals[SIG_REFRESH_FINISHED], 0, success);
  g_object_unref (self);
}

static void
refresh_locked (CsExtManager *self, G_GNUC_UNUSED gpointer data)
{
  if (self->state == CS_EXT_UNINITIALIZED)
    {
      g_autoptr(CsCatalog) cached = NULL;
      set_state (self, CS_EXT_LOADING);
      cached = load_cached_index (self);
      if (cached)
        commit_catalog (self, cached);
    }
  fetch_index (self, on_refresh_index, self);
}

void
cs_ext_manager_refresh (CsExtManager *self)
{
  if (self->refreshing)
    return;
  set_refreshing (self, TRUE);
  g_object_ref (self);
  fetch_lock (self, refresh_locked, NULL);
}

static void
on_android_version (G_GNUC_UNUSED GObject *model, G_GNUC_UNUSED GParamSpec *pspec, gpointer data)
{
  CsExtManager *self = data;
  /* compatibility depends on it */
  g_signal_emit (self, signals[SIG_CATALOG_UPDATED], 0);
}

CsExtManager *
cs_ext_manager_new (void)
{
  CsExtManager *self = g_object_new (CS_TYPE_EXT_MANAGER, NULL);

  g_signal_connect_object (cs_model_get_default (), "notify::android-version",
                           G_CALLBACK (on_android_version), self, 0);
  cs_ext_manager_refresh (self);
  return self;
}

/* ---- Operation bookkeeping --------------------------------------------------------------- */

static void
emit_progress (CsExtManager *self, const char *ext_id, const char *release_id, const char *stage,
               const char *message, double fraction)
{
  Progress *p = g_new0 (Progress, 1);

  p->stage = g_strdup (stage);
  p->message = g_strdup (message);
  p->fraction = CLAMP (fraction, 0.0, 1.0);
  g_hash_table_insert (self->progress, g_strdup (ext_id), p);
  g_signal_emit (self, signals[SIG_OP_PROGRESS], 0, ext_id, release_id, stage, message, p->fraction);
}

static void
emit_log (CsExtManager *self, const char *ext_id, const char *line)
{
  GPtrArray *logs = g_hash_table_lookup (self->logs, ext_id);

  if (!logs)
    {
      logs = g_ptr_array_new_with_free_func (g_free);
      g_hash_table_insert (self->logs, g_strdup (ext_id), logs);
    }
  if (logs->len >= 1000)
    g_ptr_array_remove_index (logs, 0);
  g_ptr_array_add (logs, g_strdup (line));
  g_signal_emit (self, signals[SIG_OP_LOG], 0, ext_id, line);
}

static void
op_start (CsExtManager *self, CsPlan *plan, const char *release_id)
{
  const char *ext_id = cs_ext_id (plan->extension);
  const char *kind = cs_op_kind_name (plan->kind);
  g_autofree char *line = g_strdup_printf ("Starting %s for %s@%s", kind, ext_id, release_id);

  g_hash_table_insert (self->logs, g_strdup (ext_id), g_ptr_array_new_with_free_func (g_free));
  g_hash_table_remove (self->progress, ext_id);
  g_free (self->active_ext);
  g_free (self->active_release);
  g_free (self->active_kind);
  self->active_ext = g_strdup (ext_id);
  self->active_release = g_strdup (release_id);
  self->active_kind = g_strdup (kind);
  g_signal_emit (self, signals[SIG_OP_STARTED], 0, ext_id, release_id, kind);
  emit_log (self, ext_id, line);
}

static void
clear_active (CsExtManager *self)
{
  g_clear_pointer (&self->active_ext, g_free);
  g_clear_pointer (&self->active_release, g_free);
  g_clear_pointer (&self->active_kind, g_free);
}

static void
op_fail (CsExtManager *self, CsPlan *plan, const char *release_id, const char *error)
{
  const char *ext_id = cs_ext_id (plan->extension);
  g_autofree char *message = cs_fmt (S_("Operation failed: {0}"), "0", error, NULL);
  const char *stage, *last_message;
  double fraction = 0;

  g_warning ("Operation failed for %s@%s: %s", ext_id, release_id, error);
  emit_log (self, ext_id, message);
  cs_ext_manager_last_progress (self, ext_id, &stage, &last_message, &fraction);
  emit_progress (self, ext_id, release_id, "failed", message, fraction);
  clear_active (self);
  g_signal_emit (self, signals[SIG_OP_FAILED], 0, ext_id, release_id, *error ? error : message);
}

static void
op_complete (CsExtManager *self, CsPlan *plan, const char *release_id)
{
  const char *ext_id = cs_ext_id (plan->extension);
  const char *kind = cs_op_kind_name (plan->kind);
  g_autofree char *line = g_strdup_printf ("Successfully completed %s.", kind);
  g_autoptr(JsonArray) notices = json_array_new ();
  g_autoptr(JsonNode) node = NULL;
  g_autofree char *notices_json = NULL;

  emit_progress (self, ext_id, release_id, "completed",
                 plan->kind == CS_OP_UNINSTALL ? S_("Uninstalled") : S_("Completed"), 1.0);
  emit_log (self, ext_id, line);
  clear_active (self);
  g_signal_emit (self, signals[SIG_INSTALLED_CHANGED], 0);
  for (guint i = 0; i < plan->notices->len; i++)
    json_array_add_string_element (notices, plan->notices->pdata[i]);
  node = json_node_init_array (json_node_alloc (), notices);
  notices_json = cs_json_to_string (node, FALSE);
  g_signal_emit (self, signals[SIG_OP_COMPLETED], 0, ext_id, release_id, kind, notices_json);
}

/* ---- Session helpers ----------------------------------------------------------------------- */

typedef void (*StepDone) (const char *error, gpointer data);

typedef struct {
  StepDone done;
  gpointer data;
  gboolean running;
} SessionStep;

static void
session_reached (gboolean ok, G_GNUC_UNUSED const char *message, gpointer data)
{
  SessionStep *s = data;
  s->done (ok ? NULL : S_("Timed out waiting for the Cocoon session"), s->data);
  g_free (s);
}

static void
session_stopped (gboolean ok, G_GNUC_UNUSED const char *message, gpointer data)
{
  SessionStep *s = data;

  if (!ok)
    {
      s->done (S_("Could not stop Cocoon"), s->data);
      g_free (s);
      return;
    }
  cs_model_wait_session (cs_model_get_default (), CS_SESSION_STOPPED, 30, session_reached, s);
}

static void
set_session (gboolean running, StepDone done, gpointer data)
{
  CsModel *model = cs_model_get_default ();
  CsSessionState target = running ? CS_SESSION_RUNNING : CS_SESSION_STOPPED;
  CsSessionState now = cs_model_session (model);
  SessionStep *s;

  if (now == target || (!running && now == CS_SESSION_UNINITIALIZED))
    {
      done (NULL, data);
      return;
    }
  s = g_new0 (SessionStep, 1);
  s->done = done;
  s->data = data;
  s->running = running;
  if (running)
    {
      cs_model_start_session (model);
      cs_model_wait_session (model, CS_SESSION_RUNNING, 30, session_reached, s);
    }
  else
    cs_model_stop_session (model, FALSE, session_stopped, s);
}

typedef struct {
  StepDone done;
  gpointer data;
} RuntimeStep;

static void
runtime_booted (gboolean ok, G_GNUC_UNUSED const char *message, gpointer data)
{
  RuntimeStep *r = data;
  r->done (ok ? NULL : S_("Android did not finish booting"), r->data);
  g_free (r);
}

static void
runtime_started (const char *error, gpointer data)
{
  RuntimeStep *r = data;

  if (error)
    {
      r->done (error, r->data);
      g_free (r);
      return;
    }
  cs_model_wait_boot (cs_model_get_default (), 30, runtime_booted, r);
}

static void
prepare_runtime (StepDone done, gpointer data)
{
  RuntimeStep *r = g_new0 (RuntimeStep, 1);
  r->done = done;
  r->data = data;
  set_session (TRUE, runtime_started, r);
}

/* ---- Host commands with their output in the operation log ----------------------------------- */

typedef void (*HostDone) (GPtrArray *lines, const char *error, gpointer data);

typedef struct {
  CsExtManager *self;
  char *ext_id;
  GPtrArray *lines;
  HostDone done;
  gpointer data;
  char *argv0;
} HostRun;

static gboolean
host_line (G_GNUC_UNUSED CsStream *stream, const char *line, gpointer user_data)
{
  HostRun *h = user_data;
  g_ptr_array_add (h->lines, g_strdup (line));
  emit_log (h->self, h->ext_id, line);
  return FALSE;
}

static void
host_done (int status, const char *error, gpointer user_data)
{
  HostRun *h = user_data;
  g_autofree char *message = NULL;

  if (status != 0)
    {
      g_autofree char *joined = NULL;
      g_ptr_array_add (h->lines, NULL);
      joined = g_strjoinv ("\n", (char **) h->lines->pdata);
      g_ptr_array_remove_index (h->lines, h->lines->len - 1);
      if (*joined)
        message = g_steal_pointer (&joined);
      else if (error)
        message = g_strdup (error);
      else
        {
          g_autofree char *code = g_strdup_printf ("%d", status);
          message = cs_fmt (S_("{0} failed with exit code {1}"), "0", h->argv0, "1", code, NULL);
        }
    }
  h->done (h->lines, message, h->data);
  g_ptr_array_unref (h->lines);
  g_free (h->ext_id);
  g_free (h->argv0);
  g_object_unref (h->self);
  g_free (h);
}

static void
run_host (CsExtManager *self, const char *ext_id, const char *const *argv, HostDone done, gpointer data)
{
  HostRun *h = g_new0 (HostRun, 1);
  g_autofree char *line = g_strjoinv (" ", (char **) argv);
  g_autofree char *logged = g_strdup_printf ("$ %s", line);

  h->self = g_object_ref (self);
  h->ext_id = g_strdup (ext_id);
  h->lines = g_ptr_array_new_with_free_func (g_free);
  h->done = done;
  h->data = data;
  h->argv0 = g_strdup (argv[0]);
  emit_log (self, ext_id, logged);
  cs_stream_start (argv, NULL, FALSE, host_line, host_done, h);
}

/* ---- systemd user units owned by extensions -------------------------------------------------- */

typedef struct {
  char *path;
  char *file_state;
  gboolean active;
} UnitState;

static void
unit_state_free (gpointer data)
{
  UnitState *u = data;
  g_free (u->path);
  g_free (u->file_state);
  g_free (u);
}

typedef struct {
  CsExtManager *self;
  char *ext_id;
  GStrv incoming_link, incoming_enable, incoming_all;
  GStrv outgoing;
  GHashTable *previous; /* unit name -> UnitState */
  GPtrArray *previous_order;
  gboolean started;
} Units;

static Units *
units_new (CsExtManager *self, const char *ext_id, JsonObject *incoming_hooks, GStrv outgoing)
{
  Units *u = g_new0 (Units, 1);
  JsonObject *su = cs_json_object (incoming_hooks, "systemd_user");
  g_autoptr(GStrvBuilder) all = g_strv_builder_new ();

  u->self = g_object_ref (self);
  u->ext_id = g_strdup (ext_id);
  u->incoming_link = cs_json_strv (su, "link");
  u->incoming_enable = cs_json_strv (su, "enable");
  g_strv_builder_addv (all, (const char **) u->incoming_link);
  g_strv_builder_addv (all, (const char **) u->incoming_enable);
  u->incoming_all = g_strv_builder_end (all);
  u->outgoing = outgoing;
  u->previous = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, unit_state_free);
  u->previous_order = g_ptr_array_new_with_free_func (g_free);
  return u;
}

static void
units_free (Units *u)
{
  g_object_unref (u->self);
  g_free (u->ext_id);
  g_strfreev (u->incoming_link);
  g_strfreev (u->incoming_enable);
  g_strfreev (u->incoming_all);
  g_strfreev (u->outgoing);
  g_hash_table_unref (u->previous);
  g_ptr_array_unref (u->previous_order);
  g_free (u);
}

static char *
overlay_path (const char *relative)
{
  return g_build_filename (CS_OVERLAY_DIR, relative, NULL);
}

typedef void (*UnitStateDone) (UnitState *state, const char *error, gpointer data);

typedef struct {
  Units *u;
  UnitState *state;
  UnitStateDone done;
  gpointer data;
} StateQuery;

static void
state_readlink (GPtrArray *lines, const char *error, gpointer data)
{
  StateQuery *q = data;

  if (error)
    q->done (NULL, error, q->data);
  else
    {
      g_free (q->state->path);
      q->state->path = g_strdup (lines->len ? lines->pdata[0] : "");
      q->done (q->state, NULL, q->data);
      q->state = NULL;
    }
  if (q->state)
    unit_state_free (q->state);
  g_free (q);
}

static void
state_shown (GPtrArray *lines, const char *error, gpointer data)
{
  StateQuery *q = data;
  const char *fragment = "", *file_state = NULL, *active = NULL;

  if (error)
    {
      q->done (NULL, error, q->data);
      g_free (q);
      return;
    }
  for (guint i = 0; i < lines->len; i++)
    {
      const char *line = lines->pdata[i];
      if (g_str_has_prefix (line, "FragmentPath="))
        fragment = line + strlen ("FragmentPath=");
      else if (g_str_has_prefix (line, "UnitFileState="))
        file_state = line + strlen ("UnitFileState=");
      else if (g_str_has_prefix (line, "ActiveState="))
        active = line + strlen ("ActiveState=");
    }
  q->state = g_new0 (UnitState, 1);
  q->state->file_state = g_strdup (file_state ? file_state : "");
  q->state->active = g_strcmp0 (active, "active") == 0;
  if (*fragment)
    {
      const char *argv[] = { "readlink", "-m", "--", fragment, NULL };
      run_host (q->u->self, q->u->ext_id, argv, state_readlink, q);
      return;
    }
  q->state->path = g_strdup ("");
  q->done (q->state, NULL, q->data);
  g_free (q);
}

static void
unit_state (Units *u, const char *name, UnitStateDone done, gpointer data)
{
  const char *argv[] = { "systemctl", "--user", "show", "--property=FragmentPath,UnitFileState,ActiveState",
                         "--", name, NULL };
  StateQuery *q = g_new0 (StateQuery, 1);

  q->u = u;
  q->done = done;
  q->data = data;
  run_host (u->self, u->ext_id, argv, state_shown, q);
}

/* systemctl --user <action> [flags] -- names…, then done */
typedef struct {
  StepDone done;
  gpointer data;
} SimpleStep;

static void
simple_host_done (G_GNUC_UNUSED GPtrArray *lines, const char *error, gpointer data)
{
  SimpleStep *s = data;
  s->done (error, s->data);
  g_free (s);
}

static void
systemctl (Units *u, const char *action, const char *flag, GPtrArray *names, StepDone done, gpointer data)
{
  g_autoptr(GStrvBuilder) b = g_strv_builder_new ();
  g_auto(GStrv) argv = NULL;
  SimpleStep *s = g_new0 (SimpleStep, 1);

  g_strv_builder_add_many (b, "systemctl", "--user", action, NULL);
  if (flag)
    g_strv_builder_add (b, flag);
  g_strv_builder_add (b, "--");
  for (guint i = 0; i < names->len; i++)
    g_strv_builder_add (b, names->pdata[i]);
  argv = g_strv_builder_end (b);
  s->done = done;
  s->data = data;
  run_host (u->self, u->ext_id, (const char *const *) argv, simple_host_done, s);
}

/* stop, then disable */
typedef struct {
  Units *u;
  GPtrArray *names;
  StepDone done;
  gpointer data;
} Unregister;

static void
unregister_disabled (const char *error, gpointer data)
{
  Unregister *r = data;
  r->done (error, r->data);
  g_ptr_array_unref (r->names);
  g_free (r);
}

static void
unregister_stopped (const char *error, gpointer data)
{
  Unregister *r = data;

  if (error)
    {
      unregister_disabled (error, r);
      return;
    }
  systemctl (r->u, "disable", NULL, r->names, unregister_disabled, r);
}

static void
unregister (Units *u, GPtrArray *names, StepDone done, gpointer data)
{
  Unregister *r = g_new0 (Unregister, 1);

  r->u = u;
  r->names = g_ptr_array_ref (names);
  r->done = done;
  r->data = data;
  systemctl (u, "stop", NULL, names, unregister_stopped, r);
}

/* deactivate_previous: check each unit, remember and unregister ours */
typedef struct {
  Units *u;
  GPtrArray *paths; /* relative */
  guint index;
  StepDone done;
  gpointer data;
} Deactivate;

static void deactivate_next (Deactivate *d);

static void
deactivate_finish (Deactivate *d, const char *error)
{
  d->done (error, d->data);
  g_ptr_array_unref (d->paths);
  g_free (d);
}

static void
deactivate_unregistered (const char *error, gpointer data)
{
  deactivate_finish (data, error);
}

static void
deactivate_state (UnitState *state, const char *error, gpointer data)
{
  Deactivate *d = data;
  const char *relative = d->paths->pdata[d->index];
  g_autofree char *path = overlay_path (relative);
  g_autofree char *name = g_path_get_basename (path);

  if (error)
    {
      deactivate_finish (d, error);
      return;
    }
  if (g_str_equal (state->path, path))
    {
      if (!cs_strv_contains ((const char *const *) d->u->outgoing, relative))
        {
          g_autofree char *message = cs_fmt (S_("The user unit {0} is already installed outside this extension. Remove it with its original installer first."),
                                             "0", name, NULL);
          unit_state_free (state);
          deactivate_finish (d, message);
          return;
        }
      g_ptr_array_add (d->u->previous_order, g_strdup (name));
      g_hash_table_insert (d->u->previous, g_strdup (name), state);
    }
  else
    {
      if (*state->path && cs_strv_contains ((const char *const *) d->u->incoming_all, relative))
        {
          g_autofree char *message = cs_fmt (S_("The systemd user unit {0} already points to {1}."),
                                             "0", name, "1", state->path, NULL);
          unit_state_free (state);
          deactivate_finish (d, message);
          return;
        }
      unit_state_free (state);
    }
  d->index++;
  deactivate_next (d);
}

static void
deactivate_next (Deactivate *d)
{
  if (d->index < d->paths->len)
    {
      g_autofree char *path = overlay_path (d->paths->pdata[d->index]);
      g_autofree char *name = g_path_get_basename (path);
      unit_state (d->u, name, deactivate_state, d);
      return;
    }
  if (d->u->previous_order->len)
    unregister (d->u, d->u->previous_order, deactivate_unregistered, d);
  else
    deactivate_finish (d, NULL);
}

static void
units_deactivate_previous (Units *u, StepDone done, gpointer data)
{
  Deactivate *d = g_new0 (Deactivate, 1);

  d->u = u;
  d->paths = g_ptr_array_new ();
  d->done = done;
  d->data = data;
  g_hash_table_remove_all (u->previous);
  g_ptr_array_set_size (u->previous_order, 0);
  for (int i = 0; u->outgoing[i]; i++)
    if (!g_ptr_array_find_with_equal_func (d->paths, u->outgoing[i], g_str_equal, NULL))
      g_ptr_array_add (d->paths, u->outgoing[i]);
  for (int i = 0; u->incoming_all[i]; i++)
    if (!g_ptr_array_find_with_equal_func (d->paths, u->incoming_all[i], g_str_equal, NULL))
      g_ptr_array_add (d->paths, u->incoming_all[i]);
  deactivate_next (d);
}

/* activate: link, then enable --now */
typedef struct {
  Units *u;
  StepDone done;
  gpointer data;
} Activate;

static GPtrArray *
overlay_paths (GStrv relative)
{
  GPtrArray *out = g_ptr_array_new_with_free_func (g_free);
  for (int i = 0; relative[i]; i++)
    g_ptr_array_add (out, overlay_path (relative[i]));
  return out;
}

static void
activate_enabled (const char *error, gpointer data)
{
  Activate *a = data;
  a->done (error, a->data);
  g_free (a);
}

static void
activate_linked (const char *error, gpointer data)
{
  Activate *a = data;
  g_autoptr(GPtrArray) paths = NULL;

  if (error || !a->u->incoming_enable[0])
    {
      activate_enabled (error, a);
      return;
    }
  paths = overlay_paths (a->u->incoming_enable);
  systemctl (a->u, "enable", "--now", paths, activate_enabled, a);
}

static void
units_activate (Units *u, StepDone done, gpointer data)
{
  Activate *a;
  g_autoptr(GPtrArray) paths = NULL;

  if (u->started || !u->incoming_all[0])
    {
      done (NULL, data);
      return;
    }
  u->started = TRUE;
  a = g_new0 (Activate, 1);
  a->u = u;
  a->done = done;
  a->data = data;
  if (!u->incoming_link[0])
    {
      activate_linked (NULL, a);
      return;
    }
  paths = overlay_paths (u->incoming_link);
  systemctl (u, "link", NULL, paths, activate_linked, a);
}

/* deactivate_incoming: unregister the new units that point into the overlay */
typedef struct {
  Units *u;
  guint index;
  GPtrArray *registered;
  StepDone done;
  gpointer data;
} Incoming;

static void incoming_next (Incoming *in);

static void
incoming_finish (Incoming *in, const char *error)
{
  if (!error)
    in->u->started = FALSE;
  in->done (error, in->data);
  g_ptr_array_unref (in->registered);
  g_free (in);
}

static void
incoming_unregistered (const char *error, gpointer data)
{
  incoming_finish (data, error);
}

static void
incoming_state (UnitState *state, const char *error, gpointer data)
{
  Incoming *in = data;
  g_autofree char *path = overlay_path (in->u->incoming_all[in->index]);

  if (error)
    {
      incoming_finish (in, error);
      return;
    }
  if (g_str_equal (state->path, path))
    g_ptr_array_add (in->registered, g_path_get_basename (path));
  unit_state_free (state);
  in->index++;
  incoming_next (in);
}

static void
incoming_next (Incoming *in)
{
  if (in->u->incoming_all[in->index])
    {
      g_autofree char *path = overlay_path (in->u->incoming_all[in->index]);
      g_autofree char *name = g_path_get_basename (path);
      unit_state (in->u, name, incoming_state, in);
      return;
    }
  if (in->registered->len)
    unregister (in->u, in->registered, incoming_unregistered, in);
  else
    incoming_finish (in, NULL);
}

static void
units_deactivate_incoming (Units *u, StepDone done, gpointer data)
{
  Incoming *in;

  if (!u->started)
    {
      done (NULL, data);
      return;
    }
  in = g_new0 (Incoming, 1);
  in->u = u;
  in->registered = g_ptr_array_new_with_free_func (g_free);
  in->done = done;
  in->data = data;
  incoming_next (in);
}

/* restore: put the previous units back as they were */
typedef struct {
  Units *u;
  int step; /* 0..3 link/enable x runtime, 4 start */
  StepDone done;
  gpointer data;
} Restore;

static void restore_next (const char *error, gpointer data);

static void
units_restore (Units *u, StepDone done, gpointer data)
{
  Restore *r = g_new0 (Restore, 1);

  r->u = u;
  r->step = -1;
  r->done = done;
  r->data = data;
  units_deactivate_incoming (u, restore_next, r);
}

static void
restore_next (const char *error, gpointer data)
{
  Restore *r = data;

  if (error)
    g_warning ("Restoring user units: %s", error);
  while (++r->step < 5)
    {
      g_autoptr(GPtrArray) paths = g_ptr_array_new_with_free_func (g_free);
      if (r->step < 4)
        {
          const char *action = r->step < 2 ? "link" : "enable";
          const char *state_name = r->step < 2 ? "linked" : "enabled";
          gboolean runtime = r->step % 2 == 1;
          g_autofree char *wanted = runtime ? g_strdup_printf ("%s-runtime", state_name) : g_strdup (state_name);
          for (guint i = 0; i < r->u->previous_order->len; i++)
            {
              UnitState *s = g_hash_table_lookup (r->u->previous, r->u->previous_order->pdata[i]);
              if (s && g_str_equal (s->file_state, wanted))
                g_ptr_array_add (paths, g_strdup (s->path));
            }
          if (paths->len)
            {
              systemctl (r->u, action, runtime ? "--runtime" : NULL, paths, restore_next, r);
              return;
            }
        }
      else
        {
          for (guint i = 0; i < r->u->previous_order->len; i++)
            {
              UnitState *s = g_hash_table_lookup (r->u->previous, r->u->previous_order->pdata[i]);
              if (s && s->active)
                g_ptr_array_add (paths, g_strdup (r->u->previous_order->pdata[i]));
            }
          if (paths->len)
            {
              systemctl (r->u, "start", NULL, paths, restore_next, r);
              return;
            }
        }
    }
  r->done (NULL, r->data);
  g_free (r);
}

/* ---- Transactions -------------------------------------------------------------------------------- */

typedef struct {
  CsExtManager *self;
  CsPlan *plan;
  char *ext_id, *release_id;
  CsExecPlan *exec;
  JsonObject *new_record;
  GPtrArray *removed;      /* records */
  JsonArray *steps;
  JsonObject *checkpoints;
  GPtrArray *expected;     /* phase names in order */
  guint expected_index;
  gboolean was_running;
  double range_start, range_end;
  RecordTx *records;
  Units *units;
  CsStream *stream;
  char *current_phase;
  char *last_error;
  char *phase_error;
  gboolean completed;
  gboolean has_config;
  StepDone done;
  gpointer data;
} Tx;

static void
tx_free (Tx *tx)
{
  g_object_unref (tx->self);
  g_free (tx->ext_id);
  g_free (tx->release_id);
  if (tx->steps)
    json_array_unref (tx->steps);
  if (tx->checkpoints)
    json_object_unref (tx->checkpoints);
  g_ptr_array_unref (tx->expected);
  record_tx_free (tx->records);
  if (tx->units)
    units_free (tx->units);
  g_free (tx->current_phase);
  g_free (tx->last_error);
  g_free (tx->phase_error);
  g_free (tx);
}

static void
tx_reload_props (Tx *tx)
{
  if (!tx->exec->props_changed)
    return;
  cs_model_reload_privileged (cs_model_get_default ());
  if (tx->has_config)
    cs_model_reload_config (cs_model_get_default ());
}

static void
tx_end (Tx *tx, const char *error)
{
  if (!error)
    {
      for (guint i = 0; i < tx->removed->len; i++)
        g_hash_table_remove (tx->self->installed, cs_json_str (tx->removed->pdata[i], "extension_id", ""));
      if (tx->new_record)
        g_hash_table_insert (tx->self->installed, g_strdup (cs_json_str (tx->new_record, "extension_id", "")),
                             json_object_ref (tx->new_record));
    }
  else if (tx->records)
    record_tx_rollback (tx->records);
  tx_reload_props (tx);
  tx->done (error, tx->data);
  tx_free (tx);
}

/* After a failure: restore the units and the session, then end */
typedef struct {
  Tx *tx;
  char *error;
} TxUnwind;

static void
unwind_session (G_GNUC_UNUSED const char *error, gpointer data)
{
  TxUnwind *w = data;
  tx_end (w->tx, w->error);
  g_free (w->error);
  g_free (w);
}

static void
unwind_units (G_GNUC_UNUSED const char *error, gpointer data)
{
  TxUnwind *w = data;
  set_session (w->tx->was_running, unwind_session, w);
}

static void
tx_fail (Tx *tx, const char *error)
{
  TxUnwind *w;

  if (!tx->current_phase)
    {
      tx_end (tx, error);
      return;
    }
  w = g_new0 (TxUnwind, 1);
  w->tx = tx;
  w->error = g_strdup (error);
  units_restore (tx->units, unwind_units, w);
}

static void
phase_answer (Tx *tx, const char *error)
{
  if (error && !tx->phase_error)
    tx->phase_error = g_strdup (error);
  cs_stream_answer (tx->stream, error == NULL);
}

static void
phase_step_done (const char *error, gpointer data)
{
  phase_answer (data, error);
}

/* commit: activate units, restore the session, publish the records */
static void
commit_session (const char *error, gpointer data)
{
  Tx *tx = data;
  g_autoptr(GError) commit_error = NULL;

  if (error)
    {
      phase_answer (tx, error);
      return;
    }
  if (!record_tx_commit (tx->records, &commit_error))
    {
      phase_answer (tx, commit_error->message);
      return;
    }
  tx->completed = TRUE;
  phase_answer (tx, NULL);
}

static void
commit_units (const char *error, gpointer data)
{
  Tx *tx = data;

  if (error)
    {
      phase_answer (tx, error);
      return;
    }
  set_session (tx->was_running, commit_session, tx);
}

static void
applying_session (const char *error, gpointer data)
{
  Tx *tx = data;

  if (error)
    {
      phase_answer (tx, error);
      return;
    }
  units_deactivate_previous (tx->units, phase_step_done, tx);
}

static void
post_units (const char *error, gpointer data)
{
  Tx *tx = data;

  if (error)
    {
      phase_answer (tx, error);
      return;
    }
  prepare_runtime (phase_step_done, tx);
}

static void
rollback_session (G_GNUC_UNUSED const char *error, gpointer data)
{
  Tx *tx = data;
  units_deactivate_incoming (tx->units, phase_step_done, tx);
}

static void
on_phase (Tx *tx, const char *phase)
{
  const char *expected;

  if (g_str_equal (phase, "rollback"))
    {
      set_session (FALSE, rollback_session, tx);
      return;
    }
  expected = tx->expected_index < tx->expected->len ? tx->expected->pdata[tx->expected_index] : NULL;
  tx->expected_index++;
  if (g_strcmp0 (phase, expected) != 0)
    {
      phase_answer (tx, S_("Unexpected transaction phase"));
      return;
    }
  g_free (tx->current_phase);
  tx->current_phase = g_strdup (phase);
  if (g_str_equal (phase, "applying"))
    set_session (FALSE, applying_session, tx);
  else if (g_str_equal (phase, "pre_hooks"))
    prepare_runtime (phase_step_done, tx);
  else if (g_str_equal (phase, "post_hooks"))
    units_activate (tx->units, post_units, tx);
  else if (g_str_equal (phase, "commit"))
    units_activate (tx->units, commit_units, tx);
  else
    phase_answer (tx, NULL);
}

static gboolean
tx_line (CsStream *stream, const char *line, gpointer data)
{
  Tx *tx = data;

  tx->stream = stream;
  emit_log (tx->self, tx->ext_id, line);
  if (g_str_has_prefix (line, "[TX_PHASE] "))
    {
      on_phase (tx, line + strlen ("[TX_PHASE] "));
      return TRUE;
    }
  if (g_str_has_prefix (line, "Error: "))
    {
      g_free (tx->last_error);
      tx->last_error = g_strdup (line + strlen ("Error: "));
    }
  if (g_str_has_prefix (line, "[TX_STEP "))
    {
      const char *action = strstr (line, "] ");
      guint index = (guint) g_ascii_strtoull (line + strlen ("[TX_STEP "), NULL, 10);
      guint total = json_array_get_length (tx->steps);
      if (action && total)
        {
          g_autofree char *i = g_strdup_printf ("%u", index);
          g_autofree char *n = g_strdup_printf ("%u", total);
          g_autofree char *message = cs_fmt (S_("Executing {0} ({1}/{2})..."), "0", action + 2, "1", i, "2", n, NULL);
          emit_progress (tx->self, tx->ext_id, tx->release_id, tx->current_phase ? tx->current_phase : "",
                         message, tx->range_start + (tx->range_end - tx->range_start) * index / total);
        }
    }
  return FALSE;
}

static void
tx_finished (int status, G_GNUC_UNUSED const char *error, gpointer data)
{
  Tx *tx = data;
  g_autofree char *message = NULL;

  if (tx->phase_error)
    message = g_strdup (tx->phase_error);
  else if (status == 126 && !tx->current_phase && !tx->last_error)
    message = g_strdup (S_("Administrator authorization was cancelled."));
  else if (status != 0 || !tx->completed)
    {
      g_autofree char *code = g_strdup_printf ("%d", status);
      message = tx->last_error ? g_strdup (tx->last_error)
                               : cs_fmt (S_("Privileged transaction failed with exit code {0}"), "0", code, NULL);
    }
  if (message)
    tx_fail (tx, message);
  else
    tx_end (tx, NULL);
}

static void
execute_plan (CsExtManager *self, CsPlan *plan, const char *release_id, CsExecPlan *exec,
              JsonObject *new_record, GPtrArray *removed, double start, double end,
              StepDone done, gpointer data)
{
  Tx *tx = g_new0 (Tx, 1);
  const char *phases[] = { "pre_hooks", "applying", "post_hooks" };
  JsonArray *batches[] = { exec->pre_runtime, exec->host, exec->post_runtime };
  g_autoptr(GPtrArray) previous = g_ptr_array_new ();
  g_autoptr(GStrvBuilder) outgoing = g_strv_builder_new ();
  g_autoptr(GError) error = NULL;
  JsonObject *replaced;
  g_auto(GStrv) incoming = NULL;
  g_autofree char *tx_dir = NULL;

  tx->self = g_object_ref (self);
  tx->plan = plan;
  tx->ext_id = g_strdup (cs_ext_id (plan->extension));
  tx->release_id = g_strdup (release_id);
  tx->exec = exec;
  tx->new_record = new_record;
  tx->removed = removed;
  tx->steps = json_array_new ();
  tx->checkpoints = json_object_new ();
  tx->expected = g_ptr_array_new ();
  tx->range_start = start;
  tx->range_end = end;
  tx->done = done;
  tx->data = data;

  for (guint b = 0; b < G_N_ELEMENTS (batches); b++)
    {
      if (json_array_get_length (batches[b]))
        {
          g_autofree char *key = g_strdup_printf ("%u", json_array_get_length (tx->steps));
          json_object_set_string_member (tx->checkpoints, key, phases[b]);
          g_ptr_array_add (tx->expected, (gpointer) phases[b]);
        }
      for (guint i = 0; i < json_array_get_length (batches[b]); i++)
        {
          JsonObject *step = json_array_get_object_element (batches[b], i);
          if (g_strcmp0 (cs_json_str (step, "action", ""), "rm_apk") == 0)
            {
              g_auto(GStrv) apks = cs_json_strv (step, "apks");
              g_autoptr(GPtrArray) paths = cs_apk_data_paths ((const char *const *) apks);
              if (paths->len)
                {
                  JsonObject *rm = json_object_new ();
                  JsonArray *list = json_array_new ();
                  for (guint k = 0; k < paths->len; k++)
                    json_array_add_string_element (list, paths->pdata[k]);
                  json_object_set_string_member (rm, "action", "rm_data");
                  json_object_set_array_member (rm, "paths", list);
                  json_array_add_object_element (tx->steps, rm);
                }
            }
          if (cs_json_object (step, "config"))
            tx->has_config = TRUE;
          json_array_add_object_element (tx->steps, json_object_ref (step));
        }
    }
  {
    g_autofree char *key = g_strdup_printf ("%u", json_array_get_length (tx->steps));
    json_object_set_string_member (tx->checkpoints, key, "commit");
    g_ptr_array_add (tx->expected, (gpointer) "commit");
  }
  tx->was_running = cs_model_session (cs_model_get_default ()) == CS_SESSION_RUNNING;

  for (guint i = 0; i < removed->len; i++)
    g_ptr_array_add (previous, removed->pdata[i]);
  replaced = new_record ? cs_ext_manager_installed (self, cs_json_str (new_record, "extension_id", "")) : NULL;
  if (replaced)
    g_ptr_array_add (previous, replaced);
  incoming = cs_hooks_unit_paths (new_record ? cs_rel_hooks (new_record) : NULL);
  if (new_record && incoming[0])
    {
      JsonArray *files = cs_json_array (new_record, "installed_files");
      g_autoptr(GPtrArray) missing = g_ptr_array_new ();
      for (int i = 0; incoming[i]; i++)
        {
          gboolean found = FALSE;
          for (guint j = 0; files && j < json_array_get_length (files); j++)
            found |= g_strcmp0 (json_array_get_string_element (files, j), incoming[i]) == 0;
          if (!found)
            g_ptr_array_add (missing, incoming[i]);
        }
      if (missing->len)
        {
          g_autofree char *list = NULL;
          g_autofree char *message = NULL;
          g_ptr_array_sort (missing, (GCompareFunc) g_strcmp0);
          g_ptr_array_add (missing, NULL);
          list = g_strjoinv (", ", (char **) missing->pdata);
          message = cs_fmt (S_("Package is missing the following systemd user units. {0}"), "0", list, NULL);
          tx_end (tx, message);
          return;
        }
      {
        g_autoptr(GHashTable) replaced_ids = g_hash_table_new (g_str_hash, g_str_equal);
        g_autoptr(GPtrArray) dup = g_ptr_array_new ();
        GHashTableIter iter;
        gpointer key, value;
        for (guint i = 0; i < previous->len; i++)
          g_hash_table_add (replaced_ids, (gpointer) cs_json_str (previous->pdata[i], "extension_id", ""));
        g_hash_table_iter_init (&iter, self->installed);
        while (g_hash_table_iter_next (&iter, &key, &value))
          {
            g_auto(GStrv) theirs = NULL;
            if (g_hash_table_contains (replaced_ids, key))
              continue;
            theirs = cs_hooks_unit_paths (cs_rel_hooks (value));
            for (int i = 0; incoming[i]; i++)
              if (cs_strv_contains ((const char *const *) theirs, incoming[i]) &&
                  !g_ptr_array_find_with_equal_func (dup, incoming[i], g_str_equal, NULL))
                g_ptr_array_add (dup, incoming[i]);
          }
        if (dup->len)
          {
            g_autofree char *list = NULL;
            g_autofree char *message = NULL;
            g_ptr_array_sort (dup, (GCompareFunc) g_strcmp0);
            g_ptr_array_add (dup, NULL);
            list = g_strjoinv (", ", (char **) dup->pdata);
            message = cs_fmt (S_("Another installed extension owns the following systemd user units. {0}"),
                              "0", list, NULL);
            tx_end (tx, message);
            return;
          }
      }
    }
  for (guint i = 0; i < previous->len; i++)
    {
      g_auto(GStrv) theirs = cs_hooks_unit_paths (cs_rel_hooks (previous->pdata[i]));
      g_strv_builder_addv (outgoing, (const char **) theirs);
    }
  tx->units = units_new (self, tx->ext_id, new_record ? cs_rel_hooks (new_record) : NULL,
                         g_strv_builder_end (outgoing));

  tx->records = record_tx_new (self, new_record, removed, &error);
  if (!tx->records)
    {
      tx_end (tx, error->message);
      return;
    }
  if (json_array_get_length (tx->steps) == 0)
    {
      if (!record_tx_commit (tx->records, &error))
        tx_end (tx, error->message);
      else
        tx_end (tx, NULL);
      return;
    }
  tx_dir = g_build_filename (self->cache_dir, "extensions_v2", "tx", NULL);
  cs_privileged_tx (tx->steps, tx->checkpoints, tx_dir, tx_line, tx_finished, tx);
}

/* ---- Downloads ----------------------------------------------------------------------------------- */

typedef void (*DlProgress) (const char *label, goffset done, goffset total, gpointer data);
typedef void (*DlDone) (const char *error, gpointer data);

typedef struct {
  CsExtManager *self;
  char *url, *dest, *part, *label;
  GChecksumType algorithm;
  char *digest; /* NULL = none */
  int attempt;
  GChecksum *checksum;
  GOutputStream *out;
  GInputStream *in;
  goffset done_bytes, total;
  char *last_error;
  DlProgress progress;
  DlDone done;
  gpointer data;
} Download;

static void download_attempt (Download *d);

static void
download_free (Download *d)
{
  g_object_unref (d->self);
  g_free (d->url);
  g_free (d->dest);
  g_free (d->part);
  g_free (d->label);
  g_free (d->digest);
  g_clear_pointer (&d->checksum, g_checksum_free);
  g_clear_object (&d->out);
  g_clear_object (&d->in);
  g_free (d->last_error);
  g_free (d);
}

static gboolean
download_retry (gpointer data)
{
  download_attempt (data);
  return G_SOURCE_REMOVE;
}

static void
download_failed (Download *d, const char *error)
{
  g_clear_object (&d->out);
  g_clear_object (&d->in);
  g_unlink (d->part);
  g_free (d->last_error);
  d->last_error = g_strdup (error);
  if (d->attempt < 3)
    {
      g_warning ("Download attempt %d/3 failed for %s: %s. Retrying in 2.0s...", d->attempt, d->url, error);
      g_timeout_add_seconds (2, download_retry, d);
      return;
    }
  {
    g_autofree char *message = g_strdup_printf ("Failed to download %s after 3 attempts: %s", d->url, error);
    d->done (message, d->data);
  }
  download_free (d);
}

static void
download_read (GObject *source, GAsyncResult *res, gpointer data)
{
  Download *d = data;
  g_autoptr(GError) error = NULL;
  g_autoptr(GBytes) bytes = g_input_stream_read_bytes_finish (G_INPUT_STREAM (source), res, &error);
  gsize size;
  const guint8 *chunk;

  if (!bytes)
    {
      download_failed (d, error->message);
      return;
    }
  chunk = g_bytes_get_data (bytes, &size);
  if (size == 0)
    {
      g_output_stream_close (d->out, NULL, NULL);
      if (d->done_bytes == 0)
        {
          g_autofree char *message = g_strdup_printf ("Downloaded file is empty: %s", d->url);
          download_failed (d, message);
          return;
        }
      if (d->checksum && g_strcmp0 (g_checksum_get_string (d->checksum), d->digest) != 0)
        {
          g_autofree char *message = g_strdup_printf ("%s mismatch for %s: expected %s, got %s",
                                                      d->algorithm == G_CHECKSUM_SHA256 ? "sha256" : "md5",
                                                      d->label, d->digest, g_checksum_get_string (d->checksum));
          download_failed (d, message);
          return;
        }
      if (g_rename (d->part, d->dest) != 0)
        {
          download_failed (d, g_strerror (errno));
          return;
        }
      g_info ("Downloaded and verified %s -> %s", d->label, d->dest);
      d->done (NULL, d->data);
      download_free (d);
      return;
    }
  if (!g_output_stream_write_all (d->out, chunk, size, NULL, NULL, &error))
    {
      download_failed (d, error->message);
      return;
    }
  d->done_bytes += size;
  if (d->checksum)
    g_checksum_update (d->checksum, chunk, size);
  if (d->progress)
    d->progress (d->label, d->done_bytes, d->total, d->data);
  g_input_stream_read_bytes_async (d->in, CHUNK_SIZE, G_PRIORITY_DEFAULT, NULL, download_read, d);
}

static void
download_sent (GObject *source, GAsyncResult *res, gpointer data)
{
  Download *d = data;
  g_autoptr(GError) error = NULL;
  GInputStream *in = soup_session_send_finish (SOUP_SESSION (source), res, &error);
  SoupMessage *msg = soup_session_get_async_result_message (SOUP_SESSION (source), res);
  g_autoptr(GFile) part = NULL;
  guint status;

  if (!in)
    {
      download_failed (d, error->message);
      return;
    }
  d->in = in;
  status = soup_message_get_status (msg);
  if (!SOUP_STATUS_IS_SUCCESSFUL (status))
    {
      g_autofree char *message = g_strdup_printf ("Client error '%u %s' for url '%s'", status,
                                                  soup_message_get_reason_phrase (msg), d->url);
      download_failed (d, message);
      return;
    }
  d->total = soup_message_headers_get_content_length (soup_message_get_response_headers (msg));
  part = g_file_new_for_path (d->part);
  d->out = G_OUTPUT_STREAM (g_file_replace (part, NULL, FALSE, G_FILE_CREATE_NONE, NULL, &error));
  if (!d->out)
    {
      download_failed (d, error->message);
      return;
    }
  d->done_bytes = 0;
  g_clear_pointer (&d->checksum, g_checksum_free);
  if (d->digest)
    d->checksum = g_checksum_new (d->algorithm);
  g_input_stream_read_bytes_async (d->in, CHUNK_SIZE, G_PRIORITY_DEFAULT, NULL, download_read, d);
}

static gboolean
file_matches (const char *path, GChecksumType algorithm, const char *digest)
{
  g_autoptr(GMappedFile) map = NULL;
  g_autofree char *sum = NULL;

  if (!g_file_test (path, G_FILE_TEST_IS_REGULAR))
    return FALSE;
  if (!digest)
    return TRUE;
  map = g_mapped_file_new (path, FALSE, NULL);
  if (!map)
    return FALSE;
  sum = g_compute_checksum_for_data (algorithm, (const guchar *) g_mapped_file_get_contents (map),
                                     g_mapped_file_get_length (map));
  return g_strcmp0 (sum, digest) == 0;
}

static void
download_attempt (Download *d)
{
  SoupMessage *msg;

  d->attempt++;
  msg = soup_message_new ("GET", d->url);
  if (!msg)
    {
      d->attempt = 3;
      download_failed (d, "invalid URL");
      return;
    }
  soup_message_headers_replace (soup_message_get_request_headers (msg), "Cache-Control", "no-cache");
  soup_message_headers_replace (soup_message_get_request_headers (msg), "Pragma", "no-cache");
  soup_session_send_async (d->self->download_session, msg, G_PRIORITY_DEFAULT, NULL, download_sent, d);
  g_object_unref (msg);
}

static void
download_url (CsExtManager *self, const char *url, const char *dest, GChecksumType algorithm,
              const char *digest, const char *label, DlProgress progress, DlDone done, gpointer data)
{
  g_autofree char *dir = g_path_get_dirname (dest);

  g_mkdir_with_parents (dir, 0755);
  if (g_str_has_prefix (url, "file://"))
    {
      g_autofree char *path = g_filename_from_uri (url, NULL, NULL);
      g_autoptr(GFile) src = path ? g_file_new_for_path (path) : NULL;
      g_autoptr(GFile) dst = g_file_new_for_path (dest);
      g_autoptr(GError) error = NULL;
      if (!path || !g_file_test (path, G_FILE_TEST_IS_REGULAR))
        {
          g_autofree char *message = g_strdup_printf ("Local source not found: %s", path ? path : url);
          done (message, data);
          return;
        }
      if (!g_file_copy (src, dst, G_FILE_COPY_OVERWRITE | G_FILE_COPY_ALL_METADATA, NULL, NULL, NULL, &error))
        {
          done (error->message, data);
          return;
        }
      if (!file_matches (dest, algorithm, digest))
        {
          g_autofree char *message = g_strdup_printf ("Checksum mismatch for %s", label);
          g_unlink (dest);
          done (message, data);
          return;
        }
      if (progress)
        {
          GStatBuf st;
          g_stat (dest, &st);
          progress (label, st.st_size, st.st_size, data);
        }
      done (NULL, data);
      return;
    }
  {
    Download *d = g_new0 (Download, 1);
    d->self = g_object_ref (self);
    d->url = g_strdup (url);
    d->dest = g_strdup (dest);
    d->part = g_strconcat (dest, ".part", NULL);
    d->label = g_strdup (label);
    d->algorithm = algorithm;
    d->digest = digest ? g_ascii_strdown (digest, -1) : NULL;
    d->progress = progress;
    d->done = done;
    d->data = data;
    download_attempt (d);
  }
}

/* A verified cached source placed in startdir: reflink, hard link or copy */
static gboolean
stage_cached (const char *src, const char *dest, GError **error)
{
  g_autofree char *dir = g_path_get_dirname (dest);
  int in, out;

  g_mkdir_with_parents (dir, 0755);
  in = open (src, O_RDONLY | O_CLOEXEC);
  out = open (dest, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (in >= 0 && out >= 0 && ioctl (out, FICLONE, in) == 0)
    {
      close (in);
      close (out);
      return TRUE;
    }
  if (in >= 0)
    close (in);
  if (out >= 0)
    close (out);
  g_unlink (dest);
  if (link (src, dest) == 0)
    return TRUE;
  {
    g_autoptr(GFile) s = g_file_new_for_path (src);
    g_autoptr(GFile) d = g_file_new_for_path (dest);
    return g_file_copy (s, d, G_FILE_COPY_OVERWRITE | G_FILE_COPY_ALL_METADATA, NULL, NULL, NULL, error);
  }
}

static char *
safe_join (const char *root, const char *rel, GError **error)
{
  g_autofree char *base = g_canonicalize_filename (root, NULL);
  char *candidate = g_canonicalize_filename (rel, base);
  g_autofree char *prefix = g_strconcat (base, "/", NULL);

  if (g_str_equal (candidate, base) || !g_str_has_prefix (candidate, prefix))
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_FILENAME, "Unsafe relative path: %s", rel);
      g_free (candidate);
      return NULL;
    }
  return candidate;
}

/* ---- Install -------------------------------------------------------------------------------------- */

typedef struct {
  CsExtManager *self;
  CsPlan *plan;
  GPtrArray *restore;
  JsonObject *release;
  char *release_id;
  char *workdir;
  GPtrArray *conflicting; /* records */
  GPtrArray *queue;       /* download jobs: url, dest, algorithm, digest, label, cache */
  guint queue_index;
  GString *build_log;
  CsExecPlan *exec;
  JsonObject *new_record;
  CsDone done;
  gpointer data;
} Install;

typedef struct {
  char *url, *dest, *digest, *label, *cache;
  GChecksumType algorithm;
  gboolean progress;
} DlJob;

static void
dl_job_free (gpointer data)
{
  DlJob *j = data;
  g_free (j->url);
  g_free (j->dest);
  g_free (j->digest);
  g_free (j->label);
  g_free (j->cache);
  g_free (j);
}

static void
install_free (Install *in)
{
  if (in->workdir)
    remove_tree (in->workdir);
  g_object_unref (in->self);
  cs_plan_free (in->plan);
  if (in->restore)
    g_ptr_array_unref (in->restore);
  g_free (in->release_id);
  g_free (in->workdir);
  g_ptr_array_unref (in->conflicting);
  if (in->queue)
    g_ptr_array_unref (in->queue);
  if (in->build_log)
    g_string_free (in->build_log, TRUE);
  cs_exec_plan_free (in->exec);
  if (in->new_record)
    json_object_unref (in->new_record);
  g_free (in);
}

static void
install_end (Install *in, const char *error)
{
  if (error)
    op_fail (in->self, in->plan, in->release_id, error);
  else
    op_complete (in->self, in->plan, in->release_id);
  if (in->done)
    in->done (error == NULL, error, in->data);
  install_free (in);
}

static void
install_tx_done (const char *error, gpointer data)
{
  install_end (data, error);
}

static const char *
sdk_for (const char *android)
{
  static const char *map[][2] = { { "11", "30" }, { "12", "31" }, { "12L", "32" }, { "13", "33" },
                                  { "14", "34" }, { "15", "35" } };
  for (guint i = 0; i < G_N_ELEMENTS (map); i++)
    if (g_strcmp0 (android, map[i][0]) == 0)
      return map[i][1];
  g_warning ("Unknown Android version '%s', falling back to SDK 30", android ? android : "");
  return "30";
}

static gboolean
build_line (G_GNUC_UNUSED CsStream *stream, const char *line, gpointer data)
{
  Install *in = data;
  emit_log (in->self, cs_ext_id (in->plan->extension), line);
  return FALSE;
}

static void
build_done (int status, const char *error, gpointer data)
{
  Install *in = data;
  CsExtManager *self = in->self;
  const char *package = cs_json_str (in->release, "package_name", "");
  const char *version = cs_json_str (in->release, "version", "");
  g_autofree char *archive_name = g_strdup_printf ("%s-%s.tar.gz", package, version);
  g_autofree char *archive = g_build_filename (in->workdir, archive_name, NULL);
  g_autofree char *manifest = g_build_filename (in->workdir, "manifest.json", NULL);
  g_autoptr(GError) parse_error = NULL;
  g_autoptr(JsonNode) node = NULL;
  JsonArray *files;
  JsonObject *r;
  JsonArray *installed_files, *props;
  g_autoptr(GList) prop_keys = NULL;

  if (status != 0)
    {
      g_autofree char *code = g_strdup_printf ("%d", status);
      g_autofree char *message = error && status < 0 ? g_strdup (error)
                                 : cs_fmt (S_("Package build failed with exit code {0}"), "0", code, NULL);
      install_end (in, message);
      return;
    }
  if (!g_file_test (archive, G_FILE_TEST_IS_REGULAR))
    {
      g_autofree char *message = g_strdup_printf ("Built package archive missing: %s", archive);
      install_end (in, message);
      return;
    }
  if (!g_file_test (manifest, G_FILE_TEST_IS_REGULAR))
    {
      g_autofree char *message = g_strdup_printf ("Built package manifest missing: %s", manifest);
      install_end (in, message);
      return;
    }
  node = cs_json_parse_file (manifest, &parse_error);
  files = node && JSON_NODE_HOLDS_OBJECT (node) ? cs_json_array (json_node_get_object (node), "files") : NULL;
  if (!files)
    {
      g_autofree char *message = g_strdup_printf ("Invalid package manifest: %s", manifest);
      install_end (in, message);
      return;
    }
  in->exec = cs_exec_plan_install (in->plan->kind, in->release, in->workdir, archive, in->plan->existing,
                                   in->conflicting, in->restore);

  r = json_object_new ();
  installed_files = json_array_new ();
  for (guint i = 0; i < json_array_get_length (files); i++)
    {
      g_autofree char *f = NULL;
      JsonNode *n = json_array_get_element (files, i);
      f = JSON_NODE_HOLDS_VALUE (n) && json_node_get_value_type (n) == G_TYPE_STRING
          ? g_strdup (json_node_get_string (n)) : cs_json_to_string (n, FALSE);
      json_array_add_string_element (installed_files, f);
    }
  props = json_array_new ();
  prop_keys = json_object_get_members (cs_json_object (cs_rel_hooks (in->release), "props"));
  prop_keys = g_list_sort (prop_keys, (GCompareFunc) g_strcmp0);
  for (GList *l = prop_keys; l; l = l->next)
    json_array_add_string_element (props, l->data);
  json_object_set_int_member (r, "schema_version", 2);
  json_object_set_string_member (r, "extension_id", cs_ext_id (in->plan->extension));
  json_object_set_string_member (r, "release_id", cs_json_str (in->release, "id", ""));
  json_object_set_string_member (r, "version", version);
  if (cs_rel_variant (in->release))
    json_object_set_string_member (r, "variant", cs_rel_variant (in->release));
  else
    json_object_set_null_member (r, "variant");
  json_object_set_string_member (r, "package_name", package);
  json_object_set_array_member (r, "installed_files", installed_files);
  json_object_set_array_member (r, "props", props);
  json_object_set_array_member (r, "provides", json_array_ref (cs_json_array (in->plan->extension, "provides")));
  json_object_set_array_member (r, "conflicts", json_array_ref (cs_json_array (in->plan->extension, "conflicts")));
  json_object_set_object_member (r, "hooks", json_object_ref (cs_rel_hooks (in->release)));
  json_object_set_int_member (r, "installed_at", g_get_real_time () / G_USEC_PER_SEC);
  if (in->plan->existing && cs_json_str (in->plan->existing, "legacy_dir_name", NULL))
    json_object_set_string_member (r, "legacy_dir_name", cs_json_str (in->plan->existing, "legacy_dir_name", NULL));
  else
    json_object_set_null_member (r, "legacy_dir_name");
  json_object_set_string_member (r, "gpu_driver", cs_json_str (in->plan->extension, "gpu_driver", ""));
  if (*cs_json_str (in->release, "min_helper", ""))
    json_object_set_string_member (r, "min_helper", cs_json_str (in->release, "min_helper", ""));
  if (cs_json_array (in->release, "settings") && json_array_get_length (cs_json_array (in->release, "settings")))
    json_object_set_array_member (r, "settings", json_array_ref (cs_json_array (in->release, "settings")));
  in->new_record = r;

  execute_plan (self, in->plan, in->release_id, in->exec, in->new_record, in->conflicting, 0.55, 0.97,
                install_tx_done, in);
}

static void
install_build (Install *in)
{
  g_autofree char *log = g_strdup_printf ("Downloaded release assets to %s", in->workdir);
  g_autofree char *carch = g_strdup_printf ("CARCH=%s", cs_host_arch ());
  g_autofree char *sdk = g_strdup_printf ("SDK=%s", sdk_for (cs_ext_manager_android_version (in->self)));
  const char *argv[] = { CS_HELPER_CLI, "call_package", in->workdir, cs_json_str (in->release, "package_name", ""),
                         cs_json_str (in->release, "version", ""), NULL };
  const char *env[] = { carch, sdk, NULL };
  g_autofree char *line = g_strjoinv (" ", (char **) argv);
  g_autofree char *logged = g_strdup_printf ("$ %s", line);
  const char *ext_id = cs_ext_id (in->plan->extension);

  emit_log (in->self, ext_id, log);
  emit_progress (in->self, ext_id, in->release_id, "building", S_("Building package in fakeroot..."), 0.38);
  emit_log (in->self, ext_id, logged);
  cs_stream_start (argv, env, FALSE, build_line, build_done, in);
}

static void install_next_download (Install *in);

static void
on_dl_progress (const char *label, goffset done, goffset total, gpointer data)
{
  Install *in = data;
  g_autofree char *message = NULL;
  double fraction;
  char a[32], b[32];

  if (total > 0)
    {
      g_ascii_formatd (a, sizeof a, "%.1f", done / (1024.0 * 1024.0));
      g_ascii_formatd (b, sizeof b, "%.1f", total / (1024.0 * 1024.0));
      message = cs_fmt (S_("Downloading {0} ({1:.1f} / {2:.1f} MB)"), "0", label, "1", a, "2", b, NULL);
      fraction = 0.05 + 0.30 * ((double) done / total);
    }
  else
    {
      g_ascii_formatd (a, sizeof a, "%.1f", done / (1024.0 * 1024.0));
      message = cs_fmt (S_("Downloading {0} ({1:.1f} MB)"), "0", label, "1", a, NULL);
      fraction = 0.20;
    }
  emit_progress (in->self, cs_ext_id (in->plan->extension), in->release_id, "downloading", message, fraction);
}

static void
on_dl_done (const char *error, gpointer data)
{
  Install *in = data;
  DlJob *job = in->queue->pdata[in->queue_index];
  g_autoptr(GError) stage_error = NULL;

  if (error)
    {
      install_end (in, error);
      return;
    }
  if (job->cache && !stage_cached (job->cache, job->dest, &stage_error))
    {
      install_end (in, stage_error->message);
      return;
    }
  in->queue_index++;
  install_next_download (in);
}

static void
install_next_download (Install *in)
{
  DlJob *job;

  if (in->queue_index >= in->queue->len)
    {
      install_build (in);
      return;
    }
  job = in->queue->pdata[in->queue_index];
  if (job->cache)
    {
      if (file_matches (job->cache, job->algorithm, job->digest))
        {
          GStatBuf st;
          g_info ("Using verified cached source %s for %s", job->cache, job->label);
          if (g_stat (job->cache, &st) == 0)
            on_dl_progress (job->label, st.st_size, st.st_size, in);
          on_dl_done (NULL, in);
          return;
        }
      download_url (in->self, job->url, job->cache, job->algorithm, job->digest, job->label,
                    on_dl_progress, on_dl_done, in);
      return;
    }
  download_url (in->self, job->url, job->dest, job->algorithm, job->digest, job->label,
                job->progress ? on_dl_progress : NULL, on_dl_done, in);
}

static gboolean
queue_downloads (Install *in, GError **error)
{
  JsonObject *sources = cs_json_object (in->release, "sources");
  const char *arch = cs_host_arch ();
  JsonArray *list = cs_json_array (sources, arch);
  JsonArray *files = cs_json_array (in->release, "files");
  gboolean has_sources = sources && json_object_get_size (sources);
  gboolean has_files = files && json_array_get_length (files);

  if (!list)
    list = cs_json_array (sources, "any");
  if ((has_sources || !has_files) && (!list || !json_array_get_length (list)))
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "Release %s@%s has no download sources for arch '%s'",
                   cs_ext_id (in->plan->extension), in->release_id, arch);
      return FALSE;
    }
  in->queue = g_ptr_array_new_with_free_func (dl_job_free);
  for (guint i = 0; files && i < json_array_get_length (files); i++)
    {
      const char *name = json_array_get_string_element (files, i);
      g_autofree char *rel = NULL;
      DlJob *job;
      if (!name || g_str_equal (name, HOOKS_FILENAME))
        continue;
      job = g_new0 (DlJob, 1);
      rel = g_strdup_printf ("%s/%s", cs_json_str (in->release, "path", ""), name);
      job->url = remote_url (in->self, rel);
      job->dest = safe_join (in->workdir, name, error);
      job->label = g_strdup (name);
      if (!job->dest)
        {
          dl_job_free (job);
          return FALSE;
        }
      g_ptr_array_add (in->queue, job);
    }
  for (guint i = 0; list && i < json_array_get_length (list); i++)
    {
      JsonObject *src = json_array_get_object_element (list, i);
      const char *sha = cs_json_str (src, "sha256", NULL), *md5 = cs_json_str (src, "md5", NULL);
      DlJob *job = g_new0 (DlJob, 1);
      job->url = g_strdup (cs_json_str (src, "url", ""));
      job->label = g_strdup (cs_json_str (src, "filename", ""));
      job->dest = safe_join (in->workdir, job->label, error);
      job->progress = TRUE;
      if (!job->dest)
        {
          dl_job_free (job);
          return FALSE;
        }
      if (sha || md5)
        {
          g_autofree char *digest = g_ascii_strdown (g_strstrip (g_strdup (sha ? sha : md5)), -1);
          const char *algorithm = sha ? "sha256" : "md5";
          g_autofree char *name = NULL;
          if (!g_regex_match_simple ("^[0-9a-f]+$", digest, 0, 0))
            {
              g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Invalid %s checksum for %s: %s",
                           algorithm, job->label, digest);
              dl_job_free (job);
              return FALSE;
            }
          job->algorithm = sha ? G_CHECKSUM_SHA256 : G_CHECKSUM_MD5;
          job->digest = g_strdup (digest);
          name = g_strdup_printf ("%s-%s", algorithm, digest);
          job->cache = g_build_filename (in->self->cache_dir, "extensions_v2", "sources", name, NULL);
        }
      g_ptr_array_add (in->queue, job);
    }
  return TRUE;
}

void
cs_ext_manager_install (CsExtManager *self, CsPlan *confirmed, GPtrArray *restore, CsDone done, gpointer data)
{
  const char *ext_id = cs_ext_id (confirmed->extension);
  const char *release_id = cs_json_str (confirmed->release, "id", "");
  CsPlan *plan = cs_ext_manager_plan_install (self, ext_id, release_id);
  g_autofree char *a = plan ? cs_plan_fingerprint (plan) : NULL;
  g_autofree char *b = cs_plan_fingerprint (confirmed);
  g_autofree char *tmpl = NULL;
  g_autoptr(GError) error = NULL;
  g_autofree char *message = NULL;
  g_autoptr(GPtrArray) candidates = NULL;
  Install *in;

  if (cs_ext_manager_is_busy (self))
    {
      cs_plan_free (plan);
      if (done)
        done (FALSE, "busy", data);
      return;
    }
  if (plan && *plan->compat->helper_error)
    {
      message = g_strdup (plan->compat->helper_error);
      cs_plan_free (plan);
      if (done)
        done (FALSE, message, data);
      return;
    }
  if (!plan || !g_str_equal (a, b))
    {
      cs_plan_free (plan);
      if (done)
        done (FALSE, S_("The installation plan changed. Select the release again."), data);
      return;
    }

  in = g_new0 (Install, 1);
  in->self = g_object_ref (self);
  in->plan = plan;
  in->release = plan->release;
  in->release_id = g_strdup (release_id);
  in->done = done;
  in->data = data;
  /* only the approved syscalls of those no longer needed go back */
  candidates = cs_ext_manager_seccomp_candidates (self, plan);
  in->restore = g_ptr_array_new_with_free_func (g_free);
  for (guint i = 0; i < candidates->len; i++)
    for (guint j = 0; restore && j < restore->len; j++)
      if (g_str_equal (candidates->pdata[i], restore->pdata[j]))
        g_ptr_array_add (in->restore, g_strdup (candidates->pdata[i]));
  in->conflicting = g_ptr_array_new ();
  for (guint i = 0; i < plan->conflicts->len; i++)
    {
      JsonObject *record = cs_ext_manager_installed (self, ((CsConflict *) plan->conflicts->pdata[i])->extension_id);
      if (record)
        g_ptr_array_add (in->conflicting, record);
    }

  op_start (self, plan, release_id);
  g_mkdir_with_parents (self->cache_dir, 0755);
  tmpl = g_build_filename (self->cache_dir, "extension-build-XXXXXX", NULL);
  if (!g_mkdtemp (tmpl))
    {
      install_end (in, g_strerror (errno));
      return;
    }
  in->workdir = g_strdup (tmpl);
  {
    g_autofree char *m = cs_fmt (S_("Downloading {0} {1}..."), "0", cs_ext_name (plan->extension),
                                 "1", cs_json_str (in->release, "version", ""), NULL);
    emit_progress (self, ext_id, release_id, "downloading", m, 0.02);
  }
  if (!queue_downloads (in, &error))
    {
      install_end (in, error->message);
      return;
    }
  install_next_download (in);
}

/* ---- Preparing an install: fresh catalog and hooks ------------------------------------------------- */

typedef struct {
  CsExtManager *self;
  char *ext_id, *release_id;
  CsCatalog *catalog;
  CsPlanDone done;
  gpointer data;
} Prepare;

static void
prepare_end (Prepare *p, CsPlan *plan, const char *error)
{
  fetch_unlock (p->self);
  p->done (plan, error, p->data);
  if (p->catalog)
    cs_catalog_unref (p->catalog);
  g_object_unref (p->self);
  g_free (p->ext_id);
  g_free (p->release_id);
  g_free (p);
}

static void
on_prepare_hooks (GBytes *bytes, const char *error, gpointer data)
{
  Prepare *p = data;
  g_autoptr(GError) parse_error = NULL;
  g_autoptr(JsonNode) node = NULL;
  JsonObject *hooks = NULL;
  g_autoptr(CsCatalog) fresh = NULL;

  if (error)
    {
      prepare_end (p, NULL, error);
      return;
    }
  if (bytes)
    {
      gsize length;
      const char *text = g_bytes_get_data (bytes, &length);
      node = cs_yaml_parse (text, length, &parse_error);
      if (!node)
        {
          prepare_end (p, NULL, parse_error->message);
          return;
        }
      if (!JSON_NODE_HOLDS_NULL (node) && !JSON_NODE_HOLDS_OBJECT (node))
        {
          g_autofree char *message = g_strdup_printf ("hooks.yaml of %s must contain a mapping of hooks", p->release_id);
          prepare_end (p, NULL, message);
          return;
        }
    }
  hooks = cs_hooks_normalize (node, &parse_error);
  if (!hooks)
    {
      prepare_end (p, NULL, parse_error->message);
      return;
    }
  fresh = cs_catalog_with_release_hooks (p->catalog, p->ext_id, p->release_id, hooks);
  json_object_unref (hooks);
  commit_catalog (p->self, fresh);
  prepare_end (p, cs_ext_manager_plan_install (p->self, p->ext_id, p->release_id), NULL);
}

static void
on_prepare_index (CsCatalog *catalog, const char *error, gpointer data)
{
  Prepare *p = data;
  JsonObject *ext, *rel;
  g_autofree char *requirement = NULL;
  g_autofree char *rel_path = NULL;
  g_autofree char *url = NULL;
  g_auto(GStrv) files = NULL;

  if (!catalog)
    {
      g_autofree char *message = g_strdup_printf ("%s\n%s", S_("Could not refresh the extension catalog."), error);
      record_refresh_failure (p->self, error);
      prepare_end (p, NULL, message);
      return;
    }
  p->catalog = cs_catalog_ref (catalog);
  ext = g_hash_table_lookup (catalog->by_id, p->ext_id);
  rel = ext ? cs_ext_release (ext, p->release_id) : NULL;
  if (!rel)
    {
      g_autofree char *message = ext ? g_strdup_printf ("Unknown release %s for extension %s", p->release_id, p->ext_id)
                                     : g_strdup_printf ("Unknown extension: %s", p->ext_id);
      commit_catalog (p->self, catalog);
      prepare_end (p, NULL, message);
      return;
    }
  requirement = cs_helper_requirement (cs_json_str (rel, "min_helper", ""));
  if (*requirement)
    {
      commit_catalog (p->self, catalog);
      prepare_end (p, NULL, requirement);
      return;
    }
  files = cs_json_strv (rel, "files");
  rel_path = g_strdup_printf ("%s/%s", cs_json_str (rel, "path", ""), HOOKS_FILENAME);
  url = remote_url (p->self, rel_path);
  fetch_metadata (p->self, url, !cs_strv_contains ((const char *const *) files, HOOKS_FILENAME), on_prepare_hooks, p);
}

static void
prepare_locked (CsExtManager *self, gpointer data)
{
  fetch_index (self, on_prepare_index, data);
}

void
cs_ext_manager_prepare_install (CsExtManager *self, const char *ext_id, const char *release_id,
                                CsPlanDone done, gpointer data)
{
  Prepare *p = g_new0 (Prepare, 1);

  p->self = g_object_ref (self);
  p->ext_id = g_strdup (ext_id);
  p->release_id = g_strdup (release_id);
  p->done = done;
  p->data = data;
  fetch_lock (self, prepare_locked, p);
}

/* ---- Uninstall -------------------------------------------------------------------------------------- */

typedef struct {
  CsExtManager *self;
  CsPlan *plan;
  char *release_id;
  CsExecPlan *exec;
  GPtrArray *removed;
  CsDone done;
  gpointer data;
} Uninstall;

static void
uninstall_tx_done (const char *error, gpointer data)
{
  Uninstall *u = data;

  if (error)
    op_fail (u->self, u->plan, u->release_id, error);
  else
    op_complete (u->self, u->plan, u->release_id);
  if (u->done)
    u->done (error == NULL, error, u->data);
  g_object_unref (u->self);
  cs_plan_free (u->plan);
  g_free (u->release_id);
  cs_exec_plan_free (u->exec);
  g_ptr_array_unref (u->removed);
  g_free (u);
}

void
cs_ext_manager_uninstall (CsExtManager *self, const char *ext_id, GPtrArray *restore,
                          GHashTable *config_changes, CsDone done, gpointer data)
{
  CsPlan *plan = cs_ext_manager_plan_uninstall (self, ext_id);
  g_autoptr(GPtrArray) candidates = NULL;
  g_autoptr(GPtrArray) approved = g_ptr_array_new_with_free_func (g_free);
  Uninstall *u;

  if (!plan || cs_ext_manager_is_busy (self))
    {
      g_autofree char *message = plan ? g_strdup ("busy") : g_strdup_printf ("Extension %s is not installed", ext_id);
      cs_plan_free (plan);
      if (done)
        done (FALSE, message, data);
      return;
    }
  candidates = cs_ext_manager_seccomp_candidates (self, plan);
  for (guint i = 0; i < candidates->len; i++)
    for (guint j = 0; restore && j < restore->len; j++)
      if (g_str_equal (candidates->pdata[i], restore->pdata[j]))
        g_ptr_array_add (approved, g_strdup (candidates->pdata[i]));
  u = g_new0 (Uninstall, 1);
  u->self = g_object_ref (self);
  u->plan = plan;
  u->release_id = g_strdup (cs_json_str (plan->existing, "release_id", ""));
  u->exec = cs_exec_plan_uninstall (plan->existing, approved, config_changes);
  u->removed = g_ptr_array_new ();
  g_ptr_array_add (u->removed, plan->existing);
  u->done = done;
  u->data = data;
  op_start (self, plan, u->release_id);
  {
    g_autofree char *m = cs_fmt (S_("Uninstalling {0}..."), "0", cs_ext_name (plan->extension), NULL);
    emit_progress (self, ext_id, u->release_id, "uninstalling", m, 0.10);
  }
  execute_plan (self, plan, u->release_id, u->exec, NULL, u->removed, 0.20, 0.85, uninstall_tx_done, u);
}

/* ---- Release settings --------------------------------------------------------------------------------- */

GHashTable *
cs_ext_manager_read_settings (G_GNUC_UNUSED CsExtManager *self, JsonObject *record)
{
  JsonArray *settings = cs_json_array (record, "settings");
  g_autoptr(GStrvBuilder) keys = g_strv_builder_new ();
  g_auto(GStrv) list = NULL;
  g_autoptr(GHashTable) props = NULL;
  GHashTable *out = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);

  for (guint i = 0; settings && i < json_array_get_length (settings); i++)
    g_strv_builder_add (keys, cs_json_str (json_array_get_object_element (settings, i), "property", ""));
  list = g_strv_builder_end (keys);
  props = cs_model_read_privileged ((const char *const *) list);
  for (guint i = 0; settings && i < json_array_get_length (settings); i++)
    {
      JsonObject *item = json_array_get_object_element (settings, i);
      const char *v = g_hash_table_lookup (props, cs_json_str (item, "property", ""));
      g_hash_table_insert (out, g_strdup (cs_json_str (item, "id", "")), g_strdup (v));
    }
  return out;
}

typedef struct {
  CsExtManager *self;
  JsonObject *record;
  GHashTable *values, *expected;
  CsDone done;
  gpointer data;
} SaveSettings;

static void
save_settings_free (SaveSettings *s)
{
  g_object_unref (s->self);
  json_object_unref (s->record);
  g_hash_table_unref (s->values);
  g_hash_table_unref (s->expected);
  g_free (s);
}

static void
settings_saved (gboolean ok, const char *message, gpointer data)
{
  SaveSettings *s = data;
  s->self->saving = FALSE;
  if (!ok)
    s->done (FALSE, message && *message ? message : S_("Could not save extension settings"), s->data);
  else
    s->done (TRUE, NULL, s->data);
  save_settings_free (s);
}

static void
settings_confirmed (gboolean ok, gpointer data)
{
  SaveSettings *s = data;
  g_autoptr(GHashTable) records = NULL;
  const char *id = cs_json_str (s->record, "extension_id", "");
  g_autofree char *want = cs_object_fingerprint (s->record);
  g_autofree char *mem = NULL, *disk = NULL;

  if (!ok)
    {
      s->self->saving = FALSE;
      s->done (FALSE, NULL, s->data); /* declined: nothing saved, no error */
      save_settings_free (s);
      return;
    }
  records = load_local_records (s->self);
  mem = cs_object_fingerprint (cs_ext_manager_installed (s->self, id));
  disk = cs_object_fingerprint (g_hash_table_lookup (records, id));
  if (!g_str_equal (mem, want) || !g_str_equal (disk, want))
    {
      s->self->saving = FALSE;
      s->done (FALSE, S_("The installed extension changed. Reopen its settings."), s->data);
      save_settings_free (s);
      return;
    }
  cs_model_save_privileged_values (cs_model_get_default (), s->values, s->expected, settings_saved, s);
}

void
cs_ext_manager_save_settings (CsExtManager *self, JsonObject *record, GHashTable *original, GHashTable *changes,
                              CsConfirmFn confirm, gpointer confirm_data, CsDone done, gpointer data)
{
  JsonArray *settings = cs_json_array (record, "settings");
  g_autofree char *requirement = cs_helper_requirement (cs_json_str (record, "min_helper", ""));
  GHashTableIter iter;
  gpointer key, value;
  SaveSettings *s;
  CsModel *model = cs_model_get_default ();

  if (!changes || !g_hash_table_size (changes))
    {
      done (FALSE, NULL, data);
      return;
    }
  if (self->saving)
    {
      done (FALSE, "busy", data);
      return;
    }
  if (*requirement)
    {
      done (FALSE, requirement, data);
      return;
    }
  s = g_new0 (SaveSettings, 1);
  s->self = g_object_ref (self);
  s->record = json_object_ref (record);
  s->values = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
  s->expected = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
  s->done = done;
  s->data = data;
  g_hash_table_iter_init (&iter, changes);
  while (g_hash_table_iter_next (&iter, &key, &value))
    {
      JsonObject *item = NULL;
      for (guint i = 0; settings && i < json_array_get_length (settings); i++)
        if (g_str_equal (cs_json_str (json_array_get_object_element (settings, i), "id", ""), key))
          item = json_array_get_object_element (settings, i);
      if (!item || !array_contains_str (cs_json_array (record, "props"), cs_json_str (item, "property", "")) ||
          !g_hash_table_contains (original, key) ||
          !array_contains_str (cs_json_array (item, "choices"), value))
        {
          done (FALSE, S_("Invalid extension setting."), data);
          save_settings_free (s);
          return;
        }
      g_hash_table_insert (s->values, g_strdup (cs_json_str (item, "property", "")), g_strdup (value));
      g_hash_table_insert (s->expected, g_strdup (cs_json_str (item, "property", "")),
                           g_strdup (g_hash_table_lookup (original, key)));
    }
  if (cs_model_session (model) == CS_SESSION_UNINITIALIZED)
    {
      done (FALSE, S_("Cocoon is not initialized"), data);
      save_settings_free (s);
      return;
    }
  self->saving = TRUE;
  if (cs_model_session (model) != CS_SESSION_STOPPED)
    confirm (confirm_data, settings_confirmed, s);
  else
    settings_confirmed (TRUE, s);
}
