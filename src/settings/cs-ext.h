/* cs-ext.h: Cocoon Settings, extensions shared between the manager and
 * the pages
 *
 * Copyright 2027 aquilescbt
 * Ported to C from Waydroid Helper (https://github.com/ayasa520/waydroid-helper),
 * Copyright 2024 rikka (ayasa520) and contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The catalog format is the one of waydroid-helper/extension-catalog
 * (schema 2). Extensions, releases and installed records stay JSON objects,
 * normalised when read: defaults filled in, hooks in their full form, the
 * release "settings" already checked ("settings" empty when not usable).
 */

#pragma once

#include "cs-private.h"

G_BEGIN_DECLS

typedef enum {
  CS_OP_INSTALL,
  CS_OP_UPGRADE,
  CS_OP_DOWNGRADE,
  CS_OP_REINSTALL,
  CS_OP_SWITCH_VARIANT,
  CS_OP_UNINSTALL,
} CsOpKind;

const char *cs_op_kind_name (CsOpKind kind); /* "install", "upgrade"… */

typedef struct {
  gboolean arch_ok;
  gboolean android_ok;
  char *helper_error; /* "" when fine */
  GPtrArray *messages;
} CsCompat;

void cs_compat_free (CsCompat *compat);
gboolean cs_compat_ok (CsCompat *compat);
G_DEFINE_AUTOPTR_CLEANUP_FUNC (CsCompat, cs_compat_free)

typedef struct {
  char *extension_id;
  char *display_name;
  char *installed_version;
  char *installed_variant;
  GPtrArray *reasons;
} CsConflict;

typedef struct {
  CsOpKind kind;
  JsonObject *extension;
  JsonObject *release;   /* NULL for uninstall */
  JsonObject *existing;  /* installed record or NULL */
  GPtrArray *conflicts;  /* CsConflict */
  CsCompat *compat;      /* NULL for uninstall */
  GPtrArray *notices;    /* char* */
} CsPlan;

void cs_plan_free (CsPlan *plan);
G_DEFINE_AUTOPTR_CLEANUP_FUNC (CsPlan, cs_plan_free)

/* Accessors with the catalog's defaults */
const char *cs_ext_id (JsonObject *ext);
const char *cs_ext_name (JsonObject *ext);
JsonArray *cs_ext_releases (JsonObject *ext);
JsonArray *cs_ext_variants (JsonObject *ext);
JsonObject *cs_ext_variant (JsonObject *ext, const char *variant_id);
JsonObject *cs_ext_release (JsonObject *ext, const char *release_id);
GPtrArray *cs_ext_releases_for_variant (JsonObject *ext, const char *variant_id); /* JsonObject* */
const char *cs_rel_variant (JsonObject *release); /* NULL when none */
JsonObject *cs_rel_hooks (JsonObject *release_or_record);
GPtrArray *cs_hooks_active_phases (JsonObject *hooks); /* static strings */
extern const char *const cs_hook_phases[];

/* Manager: the parts the pages need */
CsCompat *cs_ext_manager_check (CsExtManager *self, JsonObject *release);
GPtrArray *cs_ext_manager_conflicts (CsExtManager *self, JsonObject *ext); /* CsConflict */
CsPlan *cs_ext_manager_plan_install (CsExtManager *self, const char *ext_id, const char *release_id);
CsPlan *cs_ext_manager_plan_uninstall (CsExtManager *self, const char *ext_id);
GPtrArray *cs_ext_manager_seccomp_candidates (CsExtManager *self, CsPlan *plan); /* char* */
JsonObject *cs_ext_manager_find_update (CsExtManager *self, const char *ext_id, gboolean include_blocked);
const char *cs_ext_manager_active (CsExtManager *self); /* extension id or NULL */
GPtrArray *cs_ext_manager_logs (CsExtManager *self, const char *ext_id); /* may be NULL */
gboolean cs_ext_manager_last_progress (CsExtManager *self, const char *ext_id,
                                       const char **stage, const char **message, double *fraction);
const char *cs_ext_manager_android_version (CsExtManager *self);

typedef void (*CsPlanDone) (CsPlan *plan, const char *error, gpointer data);
void cs_ext_manager_prepare_install (CsExtManager *self, const char *ext_id, const char *release_id,
                                     CsPlanDone done, gpointer data);
/* restore: syscalls to restrict again (may be empty). done gets NULL plan. */
void cs_ext_manager_install (CsExtManager *self, CsPlan *confirmed, GPtrArray *restore,
                             CsDone done, gpointer data);
void cs_ext_manager_uninstall (CsExtManager *self, const char *ext_id, GPtrArray *restore,
                               GHashTable *config_changes, CsDone done, gpointer data);

GHashTable *cs_ext_manager_read_settings (CsExtManager *self, JsonObject *record); /* id -> value|NULL */
typedef void (*CsConfirmFn) (gpointer data, void (*answer) (gboolean ok, gpointer answer_data),
                             gpointer answer_data);
void cs_ext_manager_save_settings (CsExtManager *self, JsonObject *record, GHashTable *original,
                                   GHashTable *changes, CsConfirmFn confirm, gpointer confirm_data,
                                   CsDone done, gpointer data);

/* Pages (cs-ext-ui.c, cs-ext-detail.c) */
GtkWidget *cs_ext_detail_page_new (CsExtManager *manager, const char *extension_id);
GtkWidget *cs_ext_settings_button (CsExtManager *manager, JsonObject *record);
void cs_ext_confirm_operation (GtkWidget *parent, const char *heading, const char *body,
                               const char *confirm_label, gboolean destructive,
                               GPtrArray *release_candidates,
                               void (*done) (gboolean confirmed, GPtrArray *restore, gpointer data),
                               gpointer data);

G_END_DECLS
