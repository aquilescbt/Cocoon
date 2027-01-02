/* cs-ext-internal.h: Cocoon Settings, extension catalog internals
 *
 * Copyright 2027 aquilescbt
 * Ported to C from Waydroid Helper (https://github.com/ayasa520/waydroid-helper),
 * Copyright 2024 rikka (ayasa520) and contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "cs-ext.h"

G_BEGIN_DECLS

typedef struct {
  int refs;
  JsonNode *root;          /* normalised copy */
  GPtrArray *categories;   /* JsonObject*, sorted by (order, id) */
  GPtrArray *extensions;   /* JsonObject* */
  GHashTable *by_id;       /* id -> extension */
  GHashTable *cat_by_id;   /* id -> category */
  GHashTable *legacy;      /* legacy name -> extension, with "variant" in legacy_variant */
  GHashTable *legacy_variant; /* legacy name -> variant id (or absent) */
  char *fingerprint;       /* serialised, to compare catalogs */
} CsCatalog;

CsCatalog *cs_catalog_new_empty (void);
CsCatalog *cs_catalog_parse (JsonNode *raw, GError **error);
CsCatalog *cs_catalog_ref (CsCatalog *catalog);
void cs_catalog_unref (CsCatalog *catalog);
CsCatalog *cs_catalog_with_release_hooks (CsCatalog *catalog, const char *ext_id, const char *release_id,
                                          JsonObject *hooks);
G_DEFINE_AUTOPTR_CLEANUP_FUNC (CsCatalog, cs_catalog_unref)

char *cs_helper_requirement (const char *minimum);
GStrv cs_hooks_unit_paths (JsonObject *hooks); /* link + enable */
JsonObject *cs_hooks_normalize (JsonNode *raw, GError **error); /* new object */

/* Installed records: normalised objects in record.json form */
JsonObject *cs_record_normalize (JsonObject *data, GError **error);
JsonObject *cs_record_from_legacy (JsonObject *desc, const char *dir_name, CsCatalog *catalog,
                                   JsonNode *legacy_hooks);
char *cs_object_fingerprint (JsonObject *object);

/* Resolver */
CsCompat *cs_check_compat (JsonObject *release, const char *arch, const char *android);
gboolean cs_has_compatible (JsonObject *ext, const char *arch, const char *android, const char *variant);
JsonObject *cs_recommend_variant (JsonObject *ext, const char *arch, const char *android);
JsonObject *cs_recommend_release (JsonObject *ext, const char *arch, const char *android, const char *variant);
GPtrArray *cs_detect_conflicts (JsonObject *ext, GHashTable *installed, CsCatalog *catalog);
JsonObject *cs_find_update (JsonObject *ext, JsonObject *record, const char *arch, const char *android,
                            gboolean include_blocked);
CsPlan *cs_plan_install_new (JsonObject *ext, JsonObject *release, GHashTable *installed, CsCatalog *catalog,
                             const char *arch, const char *android);
CsPlan *cs_plan_uninstall_new (JsonObject *ext, JsonObject *record);
char *cs_plan_fingerprint (CsPlan *plan);
void cs_conflict_free (CsConflict *conflict);

/* Execution plan (hooks) */
typedef struct {
  JsonArray *pre_runtime;
  JsonArray *host;
  JsonArray *post_runtime;
  gboolean props_changed;
} CsExecPlan;

void cs_exec_plan_free (CsExecPlan *plan);
CsExecPlan *cs_exec_plan_install (CsOpKind kind, JsonObject *release, const char *startdir,
                                  const char *archive, JsonObject *existing, GPtrArray *conflicting,
                                  GPtrArray *restore);
CsExecPlan *cs_exec_plan_uninstall (JsonObject *record, GPtrArray *restore, GHashTable *config_changes);
GPtrArray *cs_apk_data_paths (const char *const *apks); /* "app/…" paths, may be empty */

G_END_DECLS
