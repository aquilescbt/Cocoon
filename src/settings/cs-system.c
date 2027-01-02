/* cs-system.c: Cocoon Settings, the System tab (Android properties,
 * privileged options, engine configuration)
 *
 * Copyright 2027 aquilescbt
 * Ported to C from Waydroid Helper (https://github.com/ayasa520/waydroid-helper),
 * Copyright 2024 rikka (ayasa520) and contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "cs-private.h"

#include <glib/gstdio.h>
#include <unistd.h>

#include <string.h>

/* ---- A choice with a label and a value (GPU list) ---------------------------- */

#define CS_TYPE_OPTION (cs_option_get_type ())
G_DECLARE_FINAL_TYPE (CsOption, cs_option, CS, OPTION, GObject)

struct _CsOption {
  GObject parent_instance;
  char *label;
  char *value;
};

enum { OPT_PROP_0, OPT_PROP_LABEL, OPT_N_PROPS };
static GParamSpec *opt_props[OPT_N_PROPS];

G_DEFINE_FINAL_TYPE (CsOption, cs_option, G_TYPE_OBJECT)

static void
cs_option_get_property (GObject *object, guint id, GValue *value, GParamSpec *pspec)
{
  if (id == OPT_PROP_LABEL)
    g_value_set_string (value, CS_OPTION (object)->label);
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, id, pspec);
}

static void
cs_option_finalize (GObject *object)
{
  CsOption *self = CS_OPTION (object);
  g_free (self->label);
  g_free (self->value);
  G_OBJECT_CLASS (cs_option_parent_class)->finalize (object);
}

static void
cs_option_class_init (CsOptionClass *klass)
{
  G_OBJECT_CLASS (klass)->get_property = cs_option_get_property;
  G_OBJECT_CLASS (klass)->finalize = cs_option_finalize;
  opt_props[OPT_PROP_LABEL] = g_param_spec_string ("label", NULL, NULL, "", G_PARAM_READABLE);
  g_object_class_install_properties (G_OBJECT_CLASS (klass), OPT_N_PROPS, opt_props);
}

static void cs_option_init (G_GNUC_UNUSED CsOption *self) {}

static CsOption *
cs_option_new (const char *label, const char *value)
{
  CsOption *o = g_object_new (CS_TYPE_OPTION, NULL);
  o->label = g_strdup (label);
  o->value = g_strdup (value);
  return o;
}

/* ---- The tab --------------------------------------------------------------- */

typedef struct {
  CsModel *model;
  CsExtManager *manager;
  GtkWidget *extensions_page;
  CsAlive *alive;
  GtkWidget *root;
  GtkWidget *overlay;

  /* persist */
  GtkWidget *uevent;
  GtkWidget *entries[4]; /* fake_touch, fake_wifi, width, height */
  GtkWidget *reset_persist;
  guint save_ids[4];
  /* privileged */
  GtkWidget *device;
  GtkWidget *wizard;
  GtkWidget *reset_privileged;
  JsonNode *devices;
  GPtrArray *device_names;
  gboolean updating_device;
  gboolean updating_wizard;
  /* config */
  GtkWidget *auto_adb;
  GtkWidget *gpu;
  GtkWidget *reset_config;
  GListStore *gpu_store;
  GPtrArray *gpu_devices; /* path, driver, label triples */
  JsonObject *graphics_package;
  gboolean updating_gpu;
  gboolean gpu_ready;

  GtkWidget *bar_session;
  GtkWidget *bar_privileged;
  GtkWidget *bar_config;
  GtkWidget *bar_config_upgrade;

  gboolean syncing; /* model -> widgets */
  GSList *handlers; /* (instance, id) pairs */
} System;

static const char *entry_nicks[] = {
  "persist.waydroid.fake_touch", "persist.waydroid.fake_wifi",
  "persist.waydroid.width", "persist.waydroid.height",
};

typedef struct {
  gpointer instance;
  gulong id;
} Handler;

static void
track (System *s, gpointer instance, gulong id)
{
  Handler *h = g_new0 (Handler, 1);
  h->instance = instance;
  h->id = id;
  s->handlers = g_slist_prepend (s->handlers, h);
}

static void
system_free (gpointer data)
{
  System *s = data;

  for (GSList *l = s->handlers; l; l = l->next)
    {
      Handler *h = l->data;
      g_signal_handler_disconnect (h->instance, h->id);
      g_free (h);
    }
  g_slist_free (s->handlers);
  for (guint i = 0; i < G_N_ELEMENTS (s->save_ids); i++)
    g_clear_handle_id (&s->save_ids[i], g_source_remove);
  g_clear_pointer (&s->devices, json_node_unref);
  g_clear_pointer (&s->device_names, g_ptr_array_unref);
  g_clear_pointer (&s->gpu_devices, g_ptr_array_unref);
  g_clear_object (&s->gpu_store);
  g_free (s);
}

/* Only one bar shows at a time: the newest goes on top */
static void
reveal (System *s, GtkWidget *bar)
{
  GtkWidget *bars[] = { s->bar_session, s->bar_privileged, s->bar_config, s->bar_config_upgrade };
  gboolean any = FALSE;

  for (guint i = 0; i < G_N_ELEMENTS (bars); i++)
    any |= cs_infobar_revealed (bars[i]);
  if (!any)
    {
      /* raise it above the others */
      g_object_ref (bar);
      gtk_overlay_remove_overlay (GTK_OVERLAY (s->overlay), bar);
      gtk_overlay_add_overlay (GTK_OVERLAY (s->overlay), bar);
      g_object_unref (bar);
    }
  cs_infobar_reveal (bar, TRUE);
}

static void
show_error_bar (System *s, const char *message)
{
  g_warning ("%s", message);
  AdwToast *toast = adw_toast_new (message);
  GtkWidget *overlay = gtk_widget_get_ancestor (s->root, ADW_TYPE_TOAST_OVERLAY);

  adw_toast_set_timeout (toast, 5);
  if (overlay)
    adw_toast_overlay_add_toast (ADW_TOAST_OVERLAY (overlay), toast);
  else
    g_object_unref (toast);
}

/* ---- Sensitivity follows each group's state ----------------------------------- */

static void
sync_states (System *s)
{
  gboolean persist = cs_model_props_state (s->model, CS_CAT_PERSIST) == CS_PROPS_READY;
  gboolean privileged = cs_model_props_state (s->model, CS_CAT_PRIVILEGED) == CS_PROPS_READY;
  gboolean config = cs_model_props_state (s->model, CS_CAT_CONFIG) == CS_PROPS_READY;

  gtk_widget_set_sensitive (s->uevent, persist);
  for (guint i = 0; i < G_N_ELEMENTS (s->entries); i++)
    gtk_widget_set_sensitive (s->entries[i], persist);
  gtk_widget_set_sensitive (s->reset_persist, persist);
  gtk_widget_set_sensitive (s->device, privileged);
  gtk_widget_set_sensitive (s->reset_privileged, privileged);
  gtk_widget_set_sensitive (s->auto_adb, config);
  gtk_widget_set_sensitive (s->gpu, config);
  gtk_widget_set_sensitive (s->reset_config, config);
}

static void
on_state_changed (G_GNUC_UNUSED GObject *model, GParamSpec *pspec, gpointer data)
{
  System *s = data;
  const char *name = g_param_spec_get_name (pspec);

  sync_states (s);
  if (g_str_equal (name, "privileged-state") &&
      cs_model_props_state (s->model, CS_CAT_PRIVILEGED) == CS_PROPS_ERROR)
    show_error_bar (s, S_("Privileged properties in ERROR state, attempting recovery..."));
  else if (g_str_equal (name, "config-state") &&
           cs_model_props_state (s->model, CS_CAT_CONFIG) == CS_PROPS_ERROR)
    show_error_bar (s, S_("Cocoon properties in ERROR state, attempting recovery..."));
}

/* ---- Model -> widgets --------------------------------------------------------- */

static void sync_device (System *s);
static void sync_gpu (System *s);

static void
sync_values (System *s)
{
  s->syncing = TRUE;
  gtk_switch_set_active (GTK_SWITCH (s->uevent), cs_model_get_bool (s->model, "persist.waydroid.uevent"));
  for (guint i = 0; i < G_N_ELEMENTS (entry_nicks); i++)
    if (g_strcmp0 (gtk_editable_get_text (GTK_EDITABLE (s->entries[i])), cs_model_get (s->model, entry_nicks[i])) != 0)
      gtk_editable_set_text (GTK_EDITABLE (s->entries[i]), cs_model_get (s->model, entry_nicks[i]));
  gtk_switch_set_active (GTK_SWITCH (s->auto_adb), cs_model_get_bool (s->model, "auto_adb"));
  s->syncing = FALSE;
}

static void
on_value_changed (G_GNUC_UNUSED CsModel *model, const char *nick, gpointer data)
{
  System *s = data;

  sync_values (s);
  if (g_str_equal (nick, "ro.product.brand") || g_str_equal (nick, "ro.product.model"))
    sync_device (s);
  if (g_str_equal (nick, "drm_device"))
    sync_gpu (s);
}

/* ---- Persist properties -------------------------------------------------------- */

typedef struct {
  System *s;
  guint index;
} EntrySave;

static gboolean
save_entry_later (gpointer data)
{
  EntrySave *e = data;
  e->s->save_ids[e->index] = 0;
  cs_model_save_persist (e->s->model, entry_nicks[e->index]);
  return G_SOURCE_REMOVE;
}

static void
on_entry_changed (GtkEditable *editable, gpointer data)
{
  System *s = data;
  guint index = GPOINTER_TO_UINT (g_object_get_data (G_OBJECT (editable), "cs-index"));
  EntrySave *e;

  if (s->syncing || cs_model_props_state (s->model, CS_CAT_PERSIST) != CS_PROPS_READY)
    return;
  s->syncing = TRUE;
  cs_model_set (s->model, entry_nicks[index], gtk_editable_get_text (editable));
  s->syncing = FALSE;
  g_clear_handle_id (&s->save_ids[index], g_source_remove);
  e = g_new0 (EntrySave, 1);
  e->s = s;
  e->index = index;
  s->save_ids[index] = g_timeout_add_full (G_PRIORITY_DEFAULT, 1000, save_entry_later, e, g_free);
  if (index >= 2) /* the screen size needs a restart; the package lists don't */
    reveal (s, s->bar_session);
}

static void
on_uevent (GtkSwitch *sw, G_GNUC_UNUSED GParamSpec *pspec, gpointer data)
{
  System *s = data;

  if (s->syncing || cs_model_props_state (s->model, CS_CAT_PERSIST) != CS_PROPS_READY)
    return;
  cs_model_set_bool (s->model, "persist.waydroid.uevent", gtk_switch_get_active (sw));
  reveal (s, s->bar_session);
  cs_model_save_persist (s->model, "persist.waydroid.uevent");
}

static void
on_restart_session (G_GNUC_UNUSED GtkButton *b, gpointer data)
{
  System *s = data;
  cs_model_restart_session (s->model);
}

static void
on_reset_persist (G_GNUC_UNUSED GtkButton *b, gpointer data)
{
  System *s = data;
  cs_model_reset_persist (s->model);
}

/* ---- Privileged: device to imitate ---------------------------------------------- */

static void
load_devices (System *s)
{
  g_autofree char *path = g_build_filename (CS_DATA_DIR, "devices.json", NULL);
  g_autoptr(GError) error = NULL;
  JsonObject *index;
  g_autoptr(GList) names = NULL;

  s->device_names = g_ptr_array_new_with_free_func (g_free);
  s->devices = cs_json_parse_file (path, &error);
  if (!s->devices || !JSON_NODE_HOLDS_OBJECT (s->devices) ||
      !(index = cs_json_object (json_node_get_object (s->devices), "index")))
    {
      g_warning ("%s: %s", path, error ? error->message : "invalid");
      return;
    }
  names = json_object_get_members (index);
  for (GList *l = names; l; l = l->next)
    g_ptr_array_add (s->device_names, g_strdup (l->data));
}

/* the entry that imitates no device */
static const char *
device_label (const char *name)
{
  return g_str_equal (name, "Waydroid") ? S_("Default") : name;
}

static gint64
device_index (System *s, const char *name)
{
  JsonObject *index = cs_json_object (json_node_get_object (s->devices), "index");
  return index && json_object_has_member (index, name) ? json_object_get_int_member (index, name) : -1;
}

static void
sync_device (System *s)
{
  g_autofree char *device = NULL;
  guint selected = 0;

  if (!s->devices)
    return;
  device = g_strdup_printf ("%s %s", cs_model_get (s->model, "ro.product.brand"),
                            cs_model_get (s->model, "ro.product.model"));
  for (guint i = 0; i < s->device_names->len; i++)
    if (g_str_equal (s->device_names->pdata[i], device))
      {
        selected = i;
        break;
      }
  if (adw_combo_row_get_selected (ADW_COMBO_ROW (s->device)) == selected)
    return;
  s->updating_device = TRUE;
  adw_combo_row_set_selected (ADW_COMBO_ROW (s->device), selected);
  s->updating_device = FALSE;
}

static void
on_device_selected (AdwComboRow *row, G_GNUC_UNUSED GParamSpec *pspec, gpointer data)
{
  System *s = data;
  guint selected = adw_combo_row_get_selected (row);
  JsonArray *devices;
  gint64 index;
  JsonObject *device, *properties;

  if (s->updating_device || cs_model_props_state (s->model, CS_CAT_PRIVILEGED) != CS_PROPS_READY)
    return;
  reveal (s, s->bar_privileged);
  if (!s->devices || selected >= s->device_names->len)
    return;
  index = device_index (s, s->device_names->pdata[selected]);
  devices = cs_json_array (json_node_get_object (s->devices), "devices");
  if (!devices || index < 0 || index >= json_array_get_length (devices))
    return;
  device = json_array_get_object_element (devices, index);
  properties = cs_json_object (device, "properties");
  if (properties)
    cs_model_set_device_info (s->model, properties);
}

static void
on_privileged_saved (gboolean ok, const char *message, gpointer data)
{
  CsAlive *alive = data;

  if (!ok)
    g_warning ("Failed to save privileged properties: %s", message ? message : "");
  cs_alive_unref (alive);
}

static void
on_apply_privileged (G_GNUC_UNUSED GtkButton *b, gpointer data)
{
  System *s = data;
  cs_model_save_privileged (s->model, on_privileged_saved, cs_alive_ref (s->alive));
}

static void
on_restore_privileged (G_GNUC_UNUSED GtkButton *b, gpointer data)
{
  System *s = data;
  cs_model_restore_privileged (s->model);
}

static void
on_reset_privileged (G_GNUC_UNUSED GtkButton *b, gpointer data)
{
  System *s = data;
  cs_model_reset_privileged (s->model, on_privileged_saved, cs_alive_ref (s->alive));
}

/* ---- Privileged: Android TV setup assistant ------------------------------------ */

typedef struct {
  System *s;
  CsAlive *alive;
} Ctx;

static Ctx *
ctx_new (System *s)
{
  Ctx *c = g_new0 (Ctx, 1);
  c->s = s;
  c->alive = cs_alive_ref (s->alive);
  return c;
}

static gboolean
ctx_done (Ctx *c)
{
  gboolean live = !c->alive->dead;
  cs_alive_unref (c->alive);
  g_free (c);
  return live;
}

static char *
last_line (const char *out)
{
  g_autofree char *text = g_strstrip (g_strdup (out));
  g_auto(GStrv) lines = g_strsplit (text, "\n", -1);
  guint n = g_strv_length (lines);
  return g_strstrip (g_strdup (n ? lines[n - 1] : ""));
}

static void wizard_refresh (System *s);

static void
on_wizard_state (CsResult *result, gpointer data)
{
  Ctx *c = data;
  System *s = c->s;
  g_autofree char *state = last_line (result->out);

  if (!ctx_done (c))
    return;
  if (result->status != 0)
    g_warning ("cocoonctl setup-wizard: %s", result->out);
  /* only images with Google Play have the assistant */
  if (result->status != 0 || !(g_str_equal (state, "on") || g_str_equal (state, "off")))
    {
      gtk_widget_set_visible (s->wizard, FALSE);
      return;
    }
  s->updating_wizard = TRUE;
  adw_switch_row_set_active (ADW_SWITCH_ROW (s->wizard), g_str_equal (state, "on"));
  s->updating_wizard = FALSE;
  gtk_widget_set_sensitive (s->wizard, TRUE);
  gtk_widget_set_visible (s->wizard, TRUE);
}

static void
on_wizard_changed (CsResult *result, gpointer data)
{
  Ctx *c = data;
  System *s = c->s;

  if (result->status == 0)
    {
      on_wizard_state (result, c);
      return;
    }
  if (ctx_done (c))
    wizard_refresh (s); /* shows the real state again */
}

static void
wizard_refresh (System *s)
{
  const char *argv[] = { CS_ENGINE, "setup-wizard", "status", NULL };

  if (cs_model_session (s->model) != CS_SESSION_RUNNING)
    {
      gtk_widget_set_visible (s->wizard, FALSE);
      return;
    }
  cs_run (argv, NULL, 0, on_wizard_state, ctx_new (s));
}

static void
on_wizard_toggled (AdwSwitchRow *row, G_GNUC_UNUSED GParamSpec *pspec, gpointer data)
{
  System *s = data;
  const char *argv[] = { CS_ENGINE, "setup-wizard", adw_switch_row_get_active (row) ? "on" : "off", NULL };

  if (s->updating_wizard)
    return;
  gtk_widget_set_sensitive (GTK_WIDGET (row), FALSE);
  cs_run (argv, NULL, 0, on_wizard_changed, ctx_new (s));
}

static void
on_session_changed (G_GNUC_UNUSED GObject *model, G_GNUC_UNUSED GParamSpec *pspec, gpointer data)
{
  wizard_refresh (data);
}

/* ---- Configuration -------------------------------------------------------------- */

static void
on_auto_adb (GtkSwitch *sw, G_GNUC_UNUSED GParamSpec *pspec, gpointer data)
{
  System *s = data;

  if (s->syncing || cs_model_props_state (s->model, CS_CAT_CONFIG) != CS_PROPS_READY)
    return;
  cs_model_set (s->model, "auto_adb", gtk_switch_get_active (sw) ? "True" : "False");
  reveal (s, s->bar_config);
}

static void
on_config_saved (gboolean ok, const char *message, gpointer data)
{
  if (!ok)
    g_warning ("Failed to save Cocoon properties: %s", message ? message : "");
  cs_alive_unref (data);
}

static void
on_apply_config (G_GNUC_UNUSED GtkButton *b, gpointer data)
{
  System *s = data;
  cs_model_save_config (s->model, FALSE, on_config_saved, cs_alive_ref (s->alive));
}

static void
on_apply_config_upgrade (G_GNUC_UNUSED GtkButton *b, gpointer data)
{
  System *s = data;
  cs_model_save_config (s->model, TRUE, on_config_saved, cs_alive_ref (s->alive));
}

static void
on_restore_config (G_GNUC_UNUSED GtkButton *b, gpointer data)
{
  System *s = data;
  cs_model_restore_config (s->model);
}

static void
on_reset_config (G_GNUC_UNUSED GtkButton *b, gpointer data)
{
  System *s = data;
  cs_model_reset_config (s->model, on_config_saved, cs_alive_ref (s->alive));
}

/* ---- GPU ---------------------------------------------------------------------------- */

static const char *
record_gpu_driver (JsonObject *record)
{
  return cs_json_str (record, "gpu_driver", "");
}

static void
gpu_add (GListStore *store, GHashTable *seen, const char *value, const char *label, gboolean replace)
{
  if (g_hash_table_contains (seen, value))
    {
      if (!replace)
        return;
      for (guint i = 0; i < g_list_model_get_n_items (G_LIST_MODEL (store)); i++)
        {
          g_autoptr(CsOption) o = g_list_model_get_item (G_LIST_MODEL (store), i);
          if (g_str_equal (o->value, value))
            {
              g_free (o->label);
              o->label = g_strdup (label);
              return;
            }
        }
    }
  g_hash_table_add (seen, g_strdup (value));
  g_autoptr(CsOption) o = cs_option_new (label, value);
  g_list_store_append (store, o);
}

static void
sync_gpu (System *s)
{
  g_autoptr(GHashTable) providers = g_hash_table_new (g_str_hash, g_str_equal); /* driver -> ext */
  g_autoptr(GHashTable) drivers = g_hash_table_new (g_str_hash, g_str_equal);   /* ext id -> driver */
  g_autoptr(GHashTable) seen = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  g_autoptr(GPtrArray) extensions = NULL;
  g_autoptr(GPtrArray) installed = NULL;
  JsonObject *package = NULL;
  const char *active_driver = NULL;
  g_autofree char *value = NULL;
  const char *subtitle;
  gboolean provider_option = FALSE;
  guint selected = 0;

  if (!s->gpu_ready)
    return;
  extensions = cs_ext_manager_extensions (s->manager, NULL, NULL, FALSE);
  for (guint i = 0; i < extensions->len; i++)
    {
      JsonObject *ext = extensions->pdata[i];
      const char *driver = cs_json_str (ext, "gpu_driver", "");
      if (*driver && cs_ext_manager_recommend_release (s->manager, ext, NULL))
        {
          g_hash_table_insert (providers, (gpointer) driver, ext);
          g_hash_table_insert (drivers, (gpointer) cs_json_str (ext, "id", ""), (gpointer) driver);
        }
    }
  installed = cs_ext_manager_installed_list (s->manager);
  for (guint i = 0; i < installed->len; i++)
    {
      JsonObject *pkg = installed->pdata[i];
      if (*record_gpu_driver (pkg) || g_hash_table_contains (drivers, cs_json_str (pkg, "extension_id", "")))
        {
          package = pkg;
          break;
        }
    }
  s->graphics_package = package;
  if (package)
    {
      active_driver = record_gpu_driver (package);
      if (!*active_driver)
        active_driver = g_hash_table_lookup (drivers, cs_json_str (package, "extension_id", ""));
    }

  s->updating_gpu = TRUE;
  g_list_store_remove_all (s->gpu_store);
  gpu_add (s->gpu_store, seen, "", S_("Default"), FALSE);
  for (guint i = 0; s->gpu_devices && i + 2 < s->gpu_devices->len; i += 3)
    {
      const char *path, *driver, *label;
      JsonObject *provider;
      path = s->gpu_devices->pdata[i];
      driver = s->gpu_devices->pdata[i + 1];
      label = s->gpu_devices->pdata[i + 2];
      provider = g_hash_table_lookup (providers, driver);
      if (package && g_strcmp0 (active_driver, driver) == 0)
        {
          const char *pkg_id = cs_json_str (package, "extension_id", "");
          const char *name = provider && g_str_equal (cs_json_str (provider, "id", ""), pkg_id)
                             ? cs_json_str (provider, "name", "")
                             : cs_json_str (package, "package_name", pkg_id);
          g_autofree char *text = g_strdup_printf ("%s · %s", label, name);
          gpu_add (s->gpu_store, seen, pkg_id, text, FALSE);
        }
      else if (provider)
        {
          g_autofree char *text = g_strdup_printf ("%s · %s", label, cs_json_str (provider, "name", ""));
          gpu_add (s->gpu_store, seen, cs_json_str (provider, "id", ""), text, FALSE);
          provider_option = TRUE;
        }
      else
        gpu_add (s->gpu_store, seen, path, label, TRUE);
    }
  value = g_strdup (cs_model_get (s->model, "drm_device"));
  if (package)
    {
      g_free (value);
      value = g_strdup (cs_json_str (package, "extension_id", ""));
      gpu_add (s->gpu_store, seen, value, S_("GPU unavailable"), FALSE);
      subtitle = S_("Select a native GPU to uninstall the graphics extension.");
    }
  else if (provider_option)
    subtitle = S_("Selecting a GPU with an extension opens the installation dialog.");
  else
    subtitle = S_("Choose which GPU should be used by Cocoon");
  adw_action_row_set_subtitle (ADW_ACTION_ROW (s->gpu), subtitle);
  for (guint i = 0; i < g_list_model_get_n_items (G_LIST_MODEL (s->gpu_store)); i++)
    {
      g_autoptr(CsOption) o = g_list_model_get_item (G_LIST_MODEL (s->gpu_store), i);
      if (g_str_equal (o->value, value))
        selected = i;
    }
  adw_combo_row_set_selected (ADW_COMBO_ROW (s->gpu), selected);
  s->updating_gpu = FALSE;
}

static void
on_gpu_selected (AdwComboRow *row, G_GNUC_UNUSED GParamSpec *pspec, gpointer data)
{
  System *s = data;
  g_autoptr(CsOption) option = NULL;
  JsonObject *package = s->graphics_package;
  const char *current;
  JsonObject *extension;
  guint selected = adw_combo_row_get_selected (row);

  if (s->updating_gpu || cs_model_props_state (s->model, CS_CAT_CONFIG) != CS_PROPS_READY ||
      selected == GTK_INVALID_LIST_POSITION)
    return;
  option = g_list_model_get_item (G_LIST_MODEL (s->gpu_store), selected);
  current = package ? cs_json_str (package, "extension_id", "") : cs_model_get (s->model, "drm_device");
  if (!option || g_str_equal (option->value, current))
    return;
  extension = cs_ext_manager_extension (s->manager, option->value);
  if (extension || package)
    {
      g_autofree char *label = g_strdup (option->label);
      g_autofree char *value = g_strdup (option->value);
      sync_gpu (s);
      if (cs_ext_manager_is_busy (s->manager))
        return;
      if (extension)
        {
          JsonObject *release = cs_ext_manager_recommend_release (s->manager, extension, NULL);
          if (release)
            {
              GtkWidget *page = cs_extensions_page_open_detail (s->extensions_page, value);
              cs_extension_detail_prompt_install (page, cs_json_str (release, "id", ""));
            }
        }
      else
        {
          g_autoptr(GHashTable) changes = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
          g_autofree char *message = cs_fmt (S_("Cocoon will switch to {0}. Open Android apps will close."),
                                             "0", label, NULL);
          g_hash_table_insert (changes, g_strdup ("drm_device"), g_strdup (value));
          cs_ext_confirm_and_uninstall (s->root, s->manager, cs_json_str (package, "extension_id", ""),
                                        message, changes);
        }
      return;
    }
  cs_model_set (s->model, "drm_device", option->value);
  reveal (s, s->bar_config_upgrade);
}

static void
on_gpu_info (CsResult *result, gpointer data)
{
  Ctx *c = data;
  System *s = c->s;
  g_auto(GStrv) lines = NULL;

  if (!ctx_done (c))
    return;
  s->gpu_devices = g_ptr_array_new_with_free_func (g_free);
  if (result->status != 0)
    g_warning ("Could not enumerate host GPUs: %s", result->err);
  lines = g_strsplit (result->out, "\n", -1);
  for (int i = 0; lines[i]; i++)
    {
      g_auto(GStrv) fields = g_strsplit (lines[i], ":", 3);
      if (g_strv_length (fields) == 3 && g_str_has_prefix (fields[0], "/dev/dri/"))
        {
          g_ptr_array_add (s->gpu_devices, g_strdup (fields[0]));
          g_ptr_array_add (s->gpu_devices, g_strdup (fields[1]));
          g_ptr_array_add (s->gpu_devices, g_strdup (fields[2]));
        }
    }
  s->gpu_ready = TRUE;
  sync_gpu (s);
}

static void
on_manager_changed (G_GNUC_UNUSED CsExtManager *manager, gpointer data)
{
  sync_gpu (data);
}

/* Graphics details */
typedef struct {
  Ctx *ctx;
  char *vendor;
  GHashTable *props;
  GPtrArray *units;
  GHashTable *unit_states;
  int pending;
} GraphicsInfo;

static void
graphics_finish (GraphicsInfo *g)
{
  System *s = g->ctx->s;
  GString *text;
  static const struct { const char *key, *label; } fields[] = {
    { "ro.hardware.egl", "EGL" }, { "ro.hardware.vulkan", "Vulkan" }, { "gralloc.gbm.device", NULL },
  };

  if (--g->pending > 0)
    return;
  if (ctx_done (g->ctx))
    {
      g_autofree char *vendor = cs_fmt (S_("Vendor build: {0}"), "0",
                                        g->vendor && *g->vendor ? g->vendor : S_("Unknown"), NULL);
      text = g_string_new (vendor);
      for (guint i = 0; i < G_N_ELEMENTS (fields); i++)
        {
          const char *v = g_hash_table_lookup (g->props, fields[i].key);
          if (v && *v)
            g_string_append_printf (text, "\n%s: %s", fields[i].label ? fields[i].label : S_("Render node"), v);
        }
      for (guint i = 0; i < g->units->len; i++)
        {
          const char *state = g_hash_table_lookup (g->unit_states, g->units->pdata[i]);
          if (state && *state)
            g_string_append_printf (text, "\n%s: %s", (char *) g->units->pdata[i], state);
        }
      if (!g_hash_table_lookup (g->props, "ro.hardware.egl"))
        g_string_append_printf (text, "\n%s", S_("Start Android to see the graphics settings it is using."));
      cs_message (s->root, S_("Graphics details"), text->str);
      g_string_free (text, TRUE);
    }
  g_free (g->vendor);
  g_hash_table_unref (g->props);
  g_ptr_array_unref (g->units);
  g_hash_table_unref (g->unit_states);
  g_free (g);
}

static void
on_vendor_build (CsResult *result, gpointer data)
{
  GraphicsInfo *g = data;
  g_auto(GStrv) lines = g_strsplit (result->out, "\n", -1);

  for (int i = 0; lines[i]; i++)
    if (g_str_has_prefix (lines[i], "ro.vendor.build.version.incremental="))
      g->vendor = g_strstrip (g_strdup (strchr (lines[i], '=') + 1));
  graphics_finish (g);
}

static void
on_graphics_prop (CsResult *result, gpointer data)
{
  GraphicsInfo *g = ((gpointer *) data)[0];
  char *key = ((gpointer *) data)[1];

  if (result->status == 0)
    {
      g_autofree char *v = last_line (result->out);
      if (*v && !strstr (v, "[gbinder]"))
        g_hash_table_insert (g->props, key, g_steal_pointer (&v));
      else
        g_free (key);
    }
  else
    {
      g_warning ("Could not read %s: %s", key, result->err);
      g_free (key);
    }
  g_free (data);
  graphics_finish (g);
}

static void
on_unit_states (CsResult *result, gpointer data)
{
  GraphicsInfo *g = data;
  g_auto(GStrv) blocks = NULL;
  g_autofree char *out = g_strstrip (g_strdup (result->out));

  blocks = g_strsplit (out, "\n\n", -1);
  for (int i = 0; blocks[i]; i++)
    {
      g_auto(GStrv) lines = g_strsplit (blocks[i], "\n", -1);
      const char *id = NULL, *sub = NULL;
      for (int j = 0; lines[j]; j++)
        {
          if (g_str_has_prefix (lines[j], "Id="))
            id = lines[j] + 3;
          else if (g_str_has_prefix (lines[j], "SubState="))
            sub = lines[j] + 9;
        }
      if (id && sub)
        g_hash_table_insert (g->unit_states, g_strdup (id), g_strdup (sub));
    }
  graphics_finish (g);
}

static void
on_graphics_details (G_GNUC_UNUSED GtkButton *button, gpointer data)
{
  System *s = data;
  GraphicsInfo *g = g_new0 (GraphicsInfo, 1);
  g_autofree char *vendor_img = g_build_filename (cs_model_get (s->model, "images_path"), "vendor.img", NULL);
  const char *script =
    "for d in /usr/sbin /sbin /usr/local/sbin /usr/local/bin /usr/bin /bin; do PATH=\"$PATH:$d\"; done; "
    "export PATH; command -v debugfs >/dev/null 2>&1 && exec debugfs -R \"cat $2\" -- \"$1\"; exit 127";
  const char *vendor_argv[] = { "/bin/sh", "-c", script, "cocoon-debugfs", vendor_img, "/build.prop", NULL };
  static const char *keys[] = { "ro.hardware.egl", "ro.hardware.vulkan", "gralloc.gbm.device" };
  const char *env[] = { "LC_ALL=C", NULL };

  g->ctx = ctx_new (s);
  g->props = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
  g->unit_states = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
  g->units = g_ptr_array_new_with_free_func (g_free);
  if (s->graphics_package)
    {
      JsonObject *hooks = cs_json_object (s->graphics_package, "hooks");
      JsonObject *units = cs_json_object (hooks, "systemd_user");
      for (const char *const *kind = (const char *const[]) { "link", "enable", NULL }; *kind; kind++)
        {
          g_auto(GStrv) paths = cs_json_strv (units, *kind);
          for (int i = 0; paths[i]; i++)
            g_ptr_array_add (g->units, g_path_get_basename (paths[i]));
        }
    }
  g->pending = 1;
  g->pending++; /* vendor */
  cs_run (vendor_argv, NULL, 10, on_vendor_build, g);
  if (cs_model_session (s->model) == CS_SESSION_RUNNING)
    for (guint i = 0; i < G_N_ELEMENTS (keys); i++)
      {
        gpointer *pair = g_new (gpointer, 2);
        const char *argv[] = { CS_ENGINE, "prop", "get", keys[i], NULL };
        pair[0] = g;
        pair[1] = g_strdup (keys[i]);
        g->pending++;
        cs_run (argv, env, 20, on_graphics_prop, pair);
      }
  if (g->units->len)
    {
      g_autoptr(GStrvBuilder) b = g_strv_builder_new ();
      g_auto(GStrv) argv = NULL;
      g_strv_builder_add_many (b, "systemctl", "--user", "show", "-p", "Id,SubState", NULL);
      for (guint i = 0; i < g->units->len; i++)
        g_strv_builder_add (b, g->units->pdata[i]);
      argv = g_strv_builder_end (b);
      g->pending++;
      cs_run ((const char *const *) argv, NULL, 5, on_unit_states, g);
    }
  graphics_finish (g); /* the initial count */
}

/* ---- Building ------------------------------------------------------------------- */

static GtkWidget *
reset_button (GCallback cb, System *s)
{
  GtkWidget *button = gtk_button_new_with_label (S_("Reset"));

  gtk_widget_set_valign (button, GTK_ALIGN_CENTER);
  g_signal_connect (button, "clicked", cb, s);
  return button;
}

static GtkWidget *
switch_row (const char *title, const char *subtitle, const char *tooltip, GtkWidget **sw)
{
  GtkWidget *row = adw_action_row_new ();

  adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), title);
  adw_action_row_set_subtitle (ADW_ACTION_ROW (row), subtitle);
  gtk_widget_set_tooltip_text (row, tooltip);
  *sw = gtk_switch_new ();
  gtk_widget_set_valign (*sw, GTK_ALIGN_CENTER);
  adw_action_row_add_suffix (ADW_ACTION_ROW (row), *sw);
  adw_action_row_set_activatable_widget (ADW_ACTION_ROW (row), *sw);
  return row;
}

static GtkWidget *
entry_row (System *s, guint index, const char *title, const char *subtitle, const char *tooltip,
           const char *placeholder)
{
  GtkWidget *row = adw_action_row_new ();
  GtkWidget *entry = gtk_entry_new ();

  adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), title);
  adw_action_row_set_subtitle (ADW_ACTION_ROW (row), subtitle);
  gtk_widget_set_tooltip_text (row, tooltip);
  gtk_entry_set_placeholder_text (GTK_ENTRY (entry), placeholder);
  gtk_editable_set_width_chars (GTK_EDITABLE (entry), 10);
  gtk_widget_set_valign (entry, GTK_ALIGN_CENTER);
  g_object_set_data (G_OBJECT (entry), "cs-index", GUINT_TO_POINTER (index));
  g_signal_connect (entry, "changed", G_CALLBACK (on_entry_changed), s);
  adw_action_row_add_suffix (ADW_ACTION_ROW (row), entry);
  s->entries[index] = entry;
  return row;
}

GtkWidget *
cs_system_tab_new (GtkWidget *extensions_page)
{
  System *s = g_new0 (System, 1);
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  GtkWidget *page = adw_preferences_page_new ();
  GtkWidget *persist = adw_preferences_group_new ();
  GtkWidget *privileged = adw_preferences_group_new ();
  GtkWidget *config = adw_preferences_group_new ();
  GtkWidget *details;
  g_autoptr(GtkStringList) names = gtk_string_list_new (NULL);
  g_autoptr(GtkListItemFactory) list_factory = cs_choice_factory (TRUE, FALSE);
  g_autoptr(GtkListItemFactory) gpu_factory = cs_choice_factory (FALSE, TRUE);
  g_autoptr(GtkListItemFactory) gpu_list = cs_choice_factory (TRUE, TRUE);
  const char *gpu_argv[] = { "/bin/bash", CS_HELPER_CLI, "get_gpu_info", NULL };
  const char *env[] = { "LC_ALL=C", NULL };

  s->model = cs_model_get_default ();
  s->extensions_page = extensions_page;
  s->manager = cs_extensions_page_manager (extensions_page);
  s->root = box;
  s->alive = cs_alive_new (box);
  g_object_set_data_full (G_OBJECT (box), "cs-system", s, system_free);

  /* Cocoon Properties */
  adw_preferences_group_set_title (ADW_PREFERENCES_GROUP (persist), S_("Cocoon Properties"));
  adw_preferences_group_set_description (ADW_PREFERENCES_GROUP (persist),
    S_("Effective only while Cocoon session is running. Some settings require restarting the Cocoon session to apply"));
  s->reset_persist = reset_button (G_CALLBACK (on_reset_persist), s);
  adw_preferences_group_set_header_suffix (ADW_PREFERENCES_GROUP (persist), s->reset_persist);
  adw_preferences_group_add (ADW_PREFERENCES_GROUP (persist),
    switch_row (S_("USB devices in Android"), S_("Allow android direct access to hotplugged devices"),
                "persist.waydroid.uevent", &s->uevent));
  g_signal_connect (s->uevent, "notify::active", G_CALLBACK (on_uevent), s);
  adw_preferences_group_add (ADW_PREFERENCES_GROUP (persist),
    entry_row (s, 0, S_("Mouse as touch screen"),
               S_("Interpret mouse inputs as touch inputs. Enter the package names separated by \",\". Use the wildcard \"*\" to match all Apps"),
               "persist.waydroid.fake_touch", S_("Package names")));
  adw_preferences_group_add (ADW_PREFERENCES_GROUP (persist),
    entry_row (s, 1, S_("Pretend to be on Wi-Fi"),
               S_("Make the Apps appear as if connected to WiFi. Enter the package names separated by \",\". Use the wildcard \"*\" to match all Apps"),
               "persist.waydroid.fake_wifi", S_("Package names")));
  adw_preferences_group_add (ADW_PREFERENCES_GROUP (persist),
    entry_row (s, 2, S_("Android screen width"), S_("In pixels, 1920 when empty. Cocoon scales the screen to the window"),
               "persist.waydroid.width", S_("empty or 0-9999")));
  adw_preferences_group_add (ADW_PREFERENCES_GROUP (persist),
    entry_row (s, 3, S_("Android screen height"), S_("In pixels, 1080 when empty. Cocoon scales the screen to the window"),
               "persist.waydroid.height", S_("empty or 0-9999")));
  adw_preferences_page_add (ADW_PREFERENCES_PAGE (page), ADW_PREFERENCES_GROUP (persist));

  /* Privileged Cocoon Options */
  adw_preferences_group_set_title (ADW_PREFERENCES_GROUP (privileged), S_("Privileged Cocoon Options"));
  s->reset_privileged = reset_button (G_CALLBACK (on_reset_privileged), s);
  adw_preferences_group_set_header_suffix (ADW_PREFERENCES_GROUP (privileged), s->reset_privileged);
  load_devices (s);
  for (guint i = 0; i < s->device_names->len; i++)
    gtk_string_list_append (names, device_label (s->device_names->pdata[i]));
  s->device = adw_combo_row_new ();
  adw_preferences_row_set_title (ADW_PREFERENCES_ROW (s->device), S_("Device to imitate"));
  adw_action_row_set_subtitle (ADW_ACTION_ROW (s->device), S_("spoof device"));
  gtk_widget_set_tooltip_text (s->device, S_("device"));
  adw_combo_row_set_list_factory (ADW_COMBO_ROW (s->device), list_factory);
  adw_combo_row_set_model (ADW_COMBO_ROW (s->device), G_LIST_MODEL (names));
  adw_preferences_group_add (ADW_PREFERENCES_GROUP (privileged), s->device);
  s->wizard = adw_switch_row_new ();
  adw_preferences_row_set_title (ADW_PREFERENCES_ROW (s->wizard), S_("Android TV setup assistant"));
  adw_action_row_set_subtitle (ADW_ACTION_ROW (s->wizard),
                               S_("Turn it off to skip the remote pairing and the first setup"));
  gtk_widget_set_visible (s->wizard, FALSE);
  g_signal_connect (s->wizard, "notify::active", G_CALLBACK (on_wizard_toggled), s);
  adw_preferences_group_add (ADW_PREFERENCES_GROUP (privileged), s->wizard);
  adw_preferences_page_add (ADW_PREFERENCES_PAGE (page), ADW_PREFERENCES_GROUP (privileged));

  /* Cocoon Configuration */
  adw_preferences_group_set_title (ADW_PREFERENCES_GROUP (config), S_("Cocoon Configuration"));
  adw_preferences_group_set_description (ADW_PREFERENCES_GROUP (config),
    S_("Configuration options for Cocoon itself. Changes require restarting Cocoon to take effect"));
  s->reset_config = reset_button (G_CALLBACK (on_reset_config), s);
  adw_preferences_group_set_header_suffix (ADW_PREFERENCES_GROUP (config), s->reset_config);
  adw_preferences_group_add (ADW_PREFERENCES_GROUP (config),
    switch_row (S_("Connect ADB automatically"), S_("When Android starts, this computer's adb connects to it"),
                "auto_adb", &s->auto_adb));
  g_signal_connect (s->auto_adb, "notify::active", G_CALLBACK (on_auto_adb), s);
  s->gpu_store = g_list_store_new (CS_TYPE_OPTION);
  s->gpu = adw_combo_row_new ();
  adw_preferences_row_set_title (ADW_PREFERENCES_ROW (s->gpu), S_("Android rendering GPU"));
  adw_action_row_set_subtitle (ADW_ACTION_ROW (s->gpu), S_("Choose which GPU should be used by Cocoon"));
  adw_combo_row_set_factory (ADW_COMBO_ROW (s->gpu), gpu_factory);
  adw_combo_row_set_list_factory (ADW_COMBO_ROW (s->gpu), gpu_list);
  adw_combo_row_set_model (ADW_COMBO_ROW (s->gpu), G_LIST_MODEL (s->gpu_store));
  {
    g_autoptr(CsOption) def = cs_option_new (S_("Default"), "");
    g_list_store_append (s->gpu_store, def);
  }
  details = gtk_button_new_from_icon_name ("dialog-information-symbolic");
  gtk_widget_set_valign (details, GTK_ALIGN_CENTER);
  gtk_widget_add_css_class (details, "flat");
  gtk_widget_set_tooltip_text (details, S_("Graphics details"));
  g_signal_connect (details, "clicked", G_CALLBACK (on_graphics_details), s);
  adw_action_row_add_suffix (ADW_ACTION_ROW (s->gpu), details);
  adw_preferences_group_add (ADW_PREFERENCES_GROUP (config), s->gpu);
  adw_preferences_page_add (ADW_PREFERENCES_PAGE (page), ADW_PREFERENCES_GROUP (config));

  /* bars */
  s->bar_session = cs_infobar_new (S_("Restart the session to apply the changes"),
                                   NULL, G_CALLBACK (on_restart_session), s);
  s->bar_privileged = cs_infobar_new (S_("Save and restart the container"),
                                      G_CALLBACK (on_restore_privileged), G_CALLBACK (on_apply_privileged), s);
  s->bar_config = cs_infobar_new (S_("Save and restart the container"),
                                  G_CALLBACK (on_restore_config), G_CALLBACK (on_apply_config), s);
  s->bar_config_upgrade = cs_infobar_new (S_("Save and restart the container"),
                                          G_CALLBACK (on_restore_config), G_CALLBACK (on_apply_config_upgrade), s);
  s->overlay = gtk_overlay_new ();
  gtk_widget_set_vexpand (page, TRUE);
  gtk_overlay_set_child (GTK_OVERLAY (s->overlay), page);
  gtk_overlay_add_overlay (GTK_OVERLAY (s->overlay), s->bar_session);
  gtk_overlay_add_overlay (GTK_OVERLAY (s->overlay), s->bar_privileged);
  gtk_overlay_add_overlay (GTK_OVERLAY (s->overlay), s->bar_config);
  gtk_overlay_add_overlay (GTK_OVERLAY (s->overlay), s->bar_config_upgrade);
  gtk_widget_set_vexpand (s->overlay, TRUE);
  gtk_box_append (GTK_BOX (box), s->overlay);

  g_signal_connect (s->device, "notify::selected", G_CALLBACK (on_device_selected), s);
  g_signal_connect (s->gpu, "notify::selected", G_CALLBACK (on_gpu_selected), s);
  track (s, s->model, g_signal_connect (s->model, "notify::persist-state", G_CALLBACK (on_state_changed), s));
  track (s, s->model, g_signal_connect (s->model, "notify::privileged-state", G_CALLBACK (on_state_changed), s));
  track (s, s->model, g_signal_connect (s->model, "notify::config-state", G_CALLBACK (on_state_changed), s));
  track (s, s->model, g_signal_connect (s->model, "value-changed", G_CALLBACK (on_value_changed), s));
  track (s, s->model, g_signal_connect (s->model, "notify::session", G_CALLBACK (on_session_changed), s));
  track (s, s->manager, g_signal_connect (s->manager, "installed-changed", G_CALLBACK (on_manager_changed), s));
  track (s, s->manager, g_signal_connect (s->manager, "catalog-updated", G_CALLBACK (on_manager_changed), s));

  sync_values (s);
  sync_states (s);
  sync_device (s);
  wizard_refresh (s);
  cs_run (gpu_argv, env, 20, on_gpu_info, ctx_new (s));
  return box;
}
