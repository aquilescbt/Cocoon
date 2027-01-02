/* cs-private.h: Cocoon Settings, shared declarations
 *
 * Copyright 2027 aquilescbt
 * Ported to C from Waydroid Helper (https://github.com/ayasa520/waydroid-helper),
 * Copyright 2024 rikka (ayasa520) and contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The Settings used to be a separate Python program (an adapted Waydroid
 * Helper) shown in a second compositor. They now live in the Cocoon process
 * as native widgets. The texts are the ones the Python version had, with
 * "Waydroid" already replaced by "Cocoon" where the old English translation
 * did it, so the existing translations carry over (gettext domain
 * "cocoon-settings"). Placeholders keep the Python form ({0}, {name}) and go
 * through cs_fmt().
 */

#pragma once

#include <adwaita.h>
#include <json-glib/json-glib.h>

G_BEGIN_DECLS

#define CS_DOMAIN "cocoon-settings"
#define S_(s) g_dgettext (CS_DOMAIN, s)
#define NS_(s) (s)

/* Version the extension catalog checks ("min_helper"). Cocoon Settings are
 * based on Waydroid Helper 0.3.6. */
#define CS_HELPER_VERSION "0.3.6"

#define CS_ENGINE "cocoonctl"
#define CS_HELPER_CLI "/usr/bin/waydroid-cli"
#define CS_VAR_DIR "/var/lib/cocoon"
#define CS_CONFIG_FILE CS_VAR_DIR "/cocoon.cfg"
#define CS_OVERLAY_DIR CS_VAR_DIR "/overlay"
#define CS_DEFAULT_IMAGES CS_VAR_DIR "/images"
/* devices.json and the scripts, installed by Cocoon */
#define CS_DATA_DIR "/usr/share/cocoon/settings"
#define CS_SESSION_BUS_NAME "io.github.aquilescbt.Cocoon.Session"
#define CS_APP_ID "io.github.aquilescbt.Cocoon.Settings"

/* ---- cs-util.c ---------------------------------------------------------- */

char *cs_fmt (const char *template, ...) G_GNUC_NULL_TERMINATED;
char *cs_fmtv (const char *template, const char *const *values);

char *cs_data_dir (void);          /* ~/.local/share/waydroid-helper */
char *cs_cache_dir (void);         /* ~/.cache/waydroid-helper */
char *cs_android_data_dir (void);  /* ~/.local/share/cocoon/data */
const char *cs_host_arch (void);   /* x86_64, x86, arm64, arm */
gboolean cs_version_meets (const char *found, const char *required);

gboolean cs_write_file_atomic (const char *path, const char *contents, GError **error);
gboolean cs_write_json_atomic (const char *path, JsonNode *node, GError **error);
char *cs_json_to_string (JsonNode *node, gboolean pretty);
JsonNode *cs_json_parse_file (const char *path, GError **error);
const char *cs_json_str (JsonObject *object, const char *member, const char *fallback);
JsonArray *cs_json_array (JsonObject *object, const char *member); /* may be NULL */
JsonObject *cs_json_object (JsonObject *object, const char *member); /* may be NULL */
GStrv cs_json_strv (JsonObject *object, const char *member);
gboolean cs_strv_contains (const char *const *strv, const char *s);

JsonNode *cs_yaml_parse (const char *data, gsize length, GError **error);

char *cs_markup (const char *text); /* g_markup_escape_text, never NULL */

/* One command, collected. status is the wait status decoded: exit code, or
 * -1 when it did not run, was killed or timed out. */
typedef struct {
  int status;
  char *out;
  char *err;
  gboolean timed_out;
  char *error; /* could not start it */
} CsResult;

typedef void (*CsRunDone) (CsResult *result, gpointer data);

/* env: NULL-terminated "KEY=VALUE" overrides; timeout 0 = none */
void cs_run (const char *const *argv, const char *const *env, guint timeout,
             CsRunDone done, gpointer data);
void cs_run_detached (const char *const *argv);

/* A command whose output is read line by line (stderr merged). When
 * line_fn returns TRUE, reading waits until cs_stream_answer() writes "ok"
 * or "abort" to its stdin (the run_tx protocol). */
typedef struct _CsStream CsStream;
typedef gboolean (*CsLineFn) (CsStream *stream, const char *line, gpointer data);
typedef void (*CsStreamDone) (int status, const char *error, gpointer data);

CsStream *cs_stream_start (const char *const *argv, const char *const *env,
                           gboolean with_stdin, CsLineFn line_fn,
                           CsStreamDone done, gpointer data);
void cs_stream_answer (CsStream *stream, gboolean ok);

/* Dialogs */
void cs_message (GtkWidget *parent, const char *heading, const char *body);
typedef void (*CsChoiceDone) (const char *response, gpointer data);
AdwAlertDialog *cs_alert_new (const char *heading, const char *body);

/* Lifetime guard for async work tied to a widget */
typedef struct {
  int refs;
  gboolean dead;
} CsAlive;
CsAlive *cs_alive_new (GtkWidget *owner);
CsAlive *cs_alive_ref (CsAlive *alive);
void cs_alive_unref (CsAlive *alive);

/* Widgets shared by pages */
GtkListItemFactory *cs_choice_factory (gboolean popup, gboolean with_label_prop);
GtkWidget *cs_badge (const char *text, const char *style);
GtkWidget *cs_badge_strip (const char *const *texts, const char *const *styles);
GtkWidget *cs_wrapped_label (const char *text);
GtkWidget *cs_banner (const char *icon, const char *title, const char *body, const char *tone);
GtkWidget *cs_spinner (int size);
void cs_load_css (void);

/* InfoBar: a bar that slides up at the bottom of a page */
GtkWidget *cs_infobar_new (const char *label,
                           GCallback cancel_cb, GCallback ok_cb, gpointer data);
void cs_infobar_reveal (GtkWidget *bar, gboolean reveal);
gboolean cs_infobar_revealed (GtkWidget *bar);

/* ---- cs-model.c --------------------------------------------------------- */

typedef enum {
  CS_SESSION_LOADING,
  CS_SESSION_UNINITIALIZED,
  CS_SESSION_STOPPED,
  CS_SESSION_RUNNING,
} CsSessionState;

typedef enum {
  CS_PROPS_UNINITIALIZED,
  CS_PROPS_LOADING,
  CS_PROPS_READY,
  CS_PROPS_ERROR,
} CsPropsState;

typedef enum {
  CS_CAT_PERSIST,
  CS_CAT_PRIVILEGED,
  CS_CAT_CONFIG,
} CsCategory;

#define CS_TYPE_MODEL (cs_model_get_type ())
G_DECLARE_FINAL_TYPE (CsModel, cs_model, CS, MODEL, GObject)

CsModel *cs_model_get_default (void);
CsSessionState cs_model_session (CsModel *self);
gboolean cs_model_boot_completed (CsModel *self);
const char *cs_model_android_version (CsModel *self);
CsPropsState cs_model_props_state (CsModel *self, CsCategory category);

const char *cs_model_get (CsModel *self, const char *nick);
gboolean cs_model_get_bool (CsModel *self, const char *nick);
void cs_model_set (CsModel *self, const char *nick, const char *value);
void cs_model_set_bool (CsModel *self, const char *nick, gboolean value);

typedef void (*CsDone) (gboolean ok, const char *message, gpointer data);

void cs_model_refresh (CsModel *self);
void cs_model_session_changed (void);
void cs_model_start_session (CsModel *self);
void cs_model_stop_session (CsModel *self, gboolean wait, CsDone done, gpointer data);
void cs_model_restart_session (CsModel *self);
void cs_model_upgrade (CsModel *self, CsDone done, gpointer data);
void cs_model_restart_container (CsModel *self, CsDone done, gpointer data);

void cs_model_save_persist (CsModel *self, const char *nick);
void cs_model_reset_persist (CsModel *self);

void cs_model_set_device_info (CsModel *self, JsonObject *properties);
void cs_model_save_privileged (CsModel *self, CsDone done, gpointer data);
/* Named privileged properties, applied only if they still hold expected
 * (NULL values = not set). */
void cs_model_save_privileged_values (CsModel *self, GHashTable *values, GHashTable *expected,
                                      CsDone done, gpointer data);
void cs_model_restore_privileged (CsModel *self);
void cs_model_reset_privileged (CsModel *self, CsDone done, gpointer data);
GHashTable *cs_model_read_privileged (const char *const *keys); /* fresh from cfg */
void cs_model_reload_privileged (CsModel *self);
void cs_model_reload_config (CsModel *self);

void cs_model_save_config (CsModel *self, gboolean upgrade, CsDone done, gpointer data);
void cs_model_restore_config (CsModel *self);
void cs_model_reset_config (CsModel *self, CsDone done, gpointer data);

/* Wait until the session reaches state (or boot completes); FALSE on timeout */
void cs_model_wait_session (CsModel *self, CsSessionState state, guint timeout,
                            CsDone done, gpointer data);
void cs_model_wait_boot (CsModel *self, guint timeout, CsDone done, gpointer data);

/* Privileged transaction through pkexec waydroid-cli run_tx. steps is a JSON
 * array; checkpoints may be NULL. */
void cs_privileged_tx (JsonArray *steps, JsonObject *checkpoints, const char *dir,
                       CsLineFn line_fn, CsStreamDone done, gpointer data);

/* Cocoon owns the Android session: the window sets how to start it */
typedef void (*CsStartFn) (gpointer data);
void cs_model_set_start_handler (CsStartFn fn, gpointer data);

/* ---- pages ---------------------------------------------------------------- */

GtkWidget *cs_settings_dialog_new (void); /* AdwDialog */
GtkWidget *cs_home_page_new (AdwNavigationView *nav);
GtkWidget *cs_details_page_new (AdwNavigationView *nav);
void cs_details_page_refresh_extensions (GtkWidget *page);
GtkWidget *cs_details_tab_new (void);
GtkWidget *cs_system_tab_new (GtkWidget *extensions_page);
GtkWidget *cs_folders_group_new (GtkWidget *infobar_holder);
void cs_gsf_dialog_present (GtkWidget *parent);
GtkWidget *cs_scripts_tab_new (void);

/* Extensions: manager (cs-ext-manager.c). Extensions, releases and
 * installed records are the JSON objects of the catalog and of record.json. */
#define CS_TYPE_EXT_MANAGER (cs_ext_manager_get_type ())
G_DECLARE_FINAL_TYPE (CsExtManager, cs_ext_manager, CS, EXT_MANAGER, GObject)

typedef enum {
  CS_EXT_UNINITIALIZED,
  CS_EXT_LOADING,
  CS_EXT_READY,
  CS_EXT_ERROR,
} CsExtState;

CsExtManager *cs_ext_manager_new (void);
CsExtState cs_ext_manager_state (CsExtManager *self);
const char *cs_ext_manager_error (CsExtManager *self);
gboolean cs_ext_manager_refreshing (CsExtManager *self);
void cs_ext_manager_refresh (CsExtManager *self);
gboolean cs_ext_manager_is_busy (CsExtManager *self);
GPtrArray *cs_ext_manager_categories (CsExtManager *self);  /* JsonObject*, sorted */
GPtrArray *cs_ext_manager_extensions (CsExtManager *self, const char *category,
                                      const char *query, gboolean compatible_only);
JsonObject *cs_ext_manager_extension (CsExtManager *self, const char *id);
JsonObject *cs_ext_manager_category (CsExtManager *self, const char *id);
GPtrArray *cs_ext_manager_installed_list (CsExtManager *self); /* records */
JsonObject *cs_ext_manager_installed (CsExtManager *self, const char *id);
JsonObject *cs_ext_manager_recommend_release (CsExtManager *self, JsonObject *ext, const char *variant);
JsonObject *cs_ext_manager_recommend_variant (CsExtManager *self, JsonObject *ext);
gboolean cs_ext_manager_has_compatible (CsExtManager *self, JsonObject *ext, const char *variant);
const char *cs_ext_manager_arch (CsExtManager *self);

/* Confirm, then uninstall. config_changes (nick -> value) may be NULL */
void cs_ext_confirm_and_uninstall (GtkWidget *parent, CsExtManager *manager, const char *extension_id,
                                   const char *message, GHashTable *config_changes);

/* Extensions */
GtkWidget *cs_extensions_page_new (AdwNavigationView *nav);
CsExtManager *cs_extensions_page_manager (GtkWidget *page);
void cs_extensions_page_refresh (GtkWidget *page);
GtkWidget *cs_extensions_page_open_detail (GtkWidget *page, const char *extension_id);
void cs_extension_detail_prompt_install (GtkWidget *detail, const char *release_id);

G_END_DECLS
