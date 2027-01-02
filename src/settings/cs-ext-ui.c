/* cs-ext-ui.c: Cocoon Settings, the Extensions tab: Installed and Browse
 * lists, rows, confirmations and the settings of an installed extension
 *
 * Copyright 2027 aquilescbt
 * Ported to C from Waydroid Helper (https://github.com/ayasa520/waydroid-helper),
 * Copyright 2024 rikka (ayasa520) and contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "cs-ext.h"

#include <glib/gstdio.h>
#include <unistd.h>

#include <string.h>

/* ---- Confirmations ------------------------------------------------------------- */

typedef struct {
  GPtrArray *candidates;
  void (*done) (gboolean confirmed, GPtrArray *restore, gpointer data);
  gpointer data;
} Confirm;

static void
on_confirm_response (AdwAlertDialog *dialog, GAsyncResult *res, gpointer user_data)
{
  Confirm *c = user_data;
  const char *response = adw_alert_dialog_choose_finish (dialog, res);

  if (g_str_equal (response, "ok"))
    c->done (TRUE, NULL, c->data);
  else if (g_str_equal (response, "apply"))
    c->done (TRUE, c->candidates, c->data);
  else
    c->done (FALSE, NULL, c->data);
  if (c->candidates)
    g_ptr_array_unref (c->candidates);
  g_free (c);
}

void
cs_ext_confirm_operation (GtkWidget *parent, const char *heading, const char *body, const char *confirm_label,
                          gboolean destructive, GPtrArray *candidates,
                          void (*done) (gboolean confirmed, GPtrArray *restore, gpointer data), gpointer data)
{
  GString *text = g_string_new (body);
  Confirm *c = g_new0 (Confirm, 1);
  AdwAlertDialog *dialog;

  c->done = done;
  c->data = data;
  if (candidates && candidates->len)
    {
      g_ptr_array_add (candidates, NULL);
      g_autofree char *list = g_strjoinv (", ", (char **) candidates->pdata);
      g_ptr_array_remove_index (candidates, candidates->len - 1);
      g_string_append_printf (text, "\n\n%s\n%s",
        S_("After this operation, no installed extension will need these system calls. "
           "Keep allowing them in Cocoon or restore their previous seccomp restrictions?"), list);
      c->candidates = g_ptr_array_ref (candidates);
    }
  dialog = cs_alert_new (heading, text->str);
  g_string_free (text, TRUE);
  adw_alert_dialog_add_response (dialog, "cancel", S_("Cancel"));
  adw_alert_dialog_set_close_response (dialog, "cancel");
  if (c->candidates)
    {
      adw_alert_dialog_add_response (dialog, "ok", S_("Keep Allowed"));
      adw_alert_dialog_add_response (dialog, "apply", S_("Restore Restrictions"));
      adw_alert_dialog_set_default_response (dialog, "cancel");
    }
  else
    {
      adw_alert_dialog_add_response (dialog, "ok", confirm_label);
      adw_alert_dialog_set_response_appearance (dialog, "ok",
                                                destructive ? ADW_RESPONSE_DESTRUCTIVE : ADW_RESPONSE_SUGGESTED);
      adw_alert_dialog_set_default_response (dialog, destructive ? "cancel" : "ok");
    }
  adw_alert_dialog_choose (dialog, parent, NULL, (GAsyncReadyCallback) on_confirm_response, c);
}

typedef struct {
  GtkWidget *parent;
  CsExtManager *manager;
  char *ext_id;
  GHashTable *config_changes;
} UninstallAsk;

static void
uninstall_ask_free (UninstallAsk *u)
{
  g_object_unref (u->parent);
  g_object_unref (u->manager);
  g_free (u->ext_id);
  if (u->config_changes)
    g_hash_table_unref (u->config_changes);
  g_free (u);
}

static void
on_uninstalled (gboolean ok, const char *message, gpointer data)
{
  UninstallAsk *u = data;

  if (!ok && message && !g_str_equal (message, "busy"))
    {
      g_warning ("Uninstall failed for %s: %s", u->ext_id, message);
      if (gtk_widget_get_root (u->parent))
        cs_message (u->parent, S_("Uninstallation Failed"), message);
    }
  uninstall_ask_free (u);
}

static void
on_uninstall_confirmed (gboolean confirmed, GPtrArray *restore, gpointer data)
{
  UninstallAsk *u = data;

  if (!confirmed)
    {
      uninstall_ask_free (u);
      return;
    }
  cs_ext_manager_uninstall (u->manager, u->ext_id, restore, u->config_changes, on_uninstalled, u);
}

void
cs_ext_confirm_and_uninstall (GtkWidget *parent, CsExtManager *manager, const char *ext_id, const char *message,
                              GHashTable *config_changes)
{
  g_autoptr(CsPlan) plan = NULL;
  g_autoptr(GPtrArray) candidates = NULL;
  g_auto(GStrv) link = NULL, enable = NULL;
  const char *name;
  g_autofree char *body = NULL, *heading = NULL;
  GString *text;
  UninstallAsk *u;

  if (cs_ext_manager_is_busy (manager) || !cs_ext_manager_installed (manager, ext_id))
    return;
  plan = cs_ext_manager_plan_uninstall (manager, ext_id);
  name = cs_ext_name (plan->extension);
  body = cs_fmt (S_("Do you want to uninstall {0} ({1})?"), "0", name,
                 "1", cs_json_str (plan->existing, "version", ""), NULL);
  text = g_string_new (body);
  if (message && *message)
    g_string_append_printf (text, "\n\n%s", message);
  {
    JsonObject *su = cs_json_object (cs_rel_hooks (plan->existing), "systemd_user");
    link = cs_json_strv (su, "link");
    enable = cs_json_strv (su, "enable");
    if (link[0] || enable[0])
      {
        g_string_append_printf (text, "\n\n%s", S_("Uninstallation stops and unregisters the systemd user units below."));
        for (int i = 0; link[i]; i++)
          g_string_append_printf (text, "\n%s", link[i]);
        for (int i = 0; enable[i]; i++)
          g_string_append_printf (text, "\n%s", enable[i]);
      }
  }
  u = g_new0 (UninstallAsk, 1);
  u->parent = g_object_ref (parent);
  u->manager = g_object_ref (manager);
  u->ext_id = g_strdup (ext_id);
  u->config_changes = config_changes ? g_hash_table_ref (config_changes) : NULL;
  heading = cs_fmt (S_("Uninstall {0}"), "0", name, NULL);
  candidates = cs_ext_manager_seccomp_candidates (manager, plan);
  cs_ext_confirm_operation (parent, heading, text->str, S_("Uninstall"), TRUE, candidates,
                            on_uninstall_confirmed, u);
  g_string_free (text, TRUE);
}

/* ---- Settings of an installed extension ---------------------------------------------- */

typedef struct {
  AdwDialog *dialog;
  CsAlive *alive;
  CsExtManager *manager;
  JsonObject *record;
  GHashTable *original;
  GHashTable *changes;
  GPtrArray *rows; /* AdwComboRow per setting */
  GtkWidget *save;
  GtkWidget *content;
  gboolean saving;
} SettingsDialog;

static void
settings_dialog_free (gpointer data)
{
  SettingsDialog *d = data;
  cs_alive_unref (d->alive);
  g_object_unref (d->manager);
  json_object_unref (d->record);
  g_hash_table_unref (d->original);
  g_hash_table_unref (d->changes);
  g_ptr_array_unref (d->rows);
  g_free (d);
}

static void
on_setting_selected (AdwComboRow *row, G_GNUC_UNUSED GParamSpec *pspec, gpointer data)
{
  SettingsDialog *d = data;
  JsonObject *item = g_object_get_data (G_OBJECT (row), "cs-item");
  JsonArray *choices = cs_json_array (item, "choices");
  guint index = adw_combo_row_get_selected (row);
  const char *id = cs_json_str (item, "id", "");
  const char *value = index < json_array_get_length (choices) ? json_array_get_string_element (choices, index) : NULL;

  if (value && g_strcmp0 (value, g_hash_table_lookup (d->original, id)) != 0)
    g_hash_table_insert (d->changes, g_strdup (id), g_strdup (value));
  else
    g_hash_table_remove (d->changes, id);
  gtk_widget_set_sensitive (d->save, g_hash_table_size (d->changes) > 0);
}

static void
on_restore_defaults (G_GNUC_UNUSED GtkButton *button, gpointer data)
{
  SettingsDialog *d = data;
  JsonObject *props = cs_json_object (cs_rel_hooks (d->record), "props");

  for (guint i = 0; i < d->rows->len; i++)
    {
      JsonObject *item = g_object_get_data (G_OBJECT (d->rows->pdata[i]), "cs-item");
      JsonArray *choices = cs_json_array (item, "choices");
      const char *def = cs_json_str (props, cs_json_str (item, "property", ""), "");
      for (guint j = 0; choices && j < json_array_get_length (choices); j++)
        if (g_strcmp0 (json_array_get_string_element (choices, j), def) == 0)
          adw_combo_row_set_selected (ADW_COMBO_ROW (d->rows->pdata[i]), j);
    }
}

typedef struct {
  void (*answer) (gboolean ok, gpointer data);
  gpointer data;
} RestartAsk;

static void
on_restart_response (AdwAlertDialog *dialog, GAsyncResult *res, gpointer user_data)
{
  RestartAsk *r = user_data;
  const char *response = adw_alert_dialog_choose_finish (dialog, res);

  r->answer (g_str_equal (response, "ok"), r->data);
  g_free (r);
}

static void
confirm_restart (gpointer data, void (*answer) (gboolean ok, gpointer answer_data), gpointer answer_data)
{
  SettingsDialog *d = data;
  AdwAlertDialog *prompt = cs_alert_new (S_("Restart Cocoon?"), S_("Open Android apps will close."));
  RestartAsk *r = g_new0 (RestartAsk, 1);

  r->answer = answer;
  r->data = answer_data;
  adw_alert_dialog_add_response (prompt, "cancel", S_("Cancel"));
  adw_alert_dialog_add_response (prompt, "ok", S_("Save and Restart"));
  adw_alert_dialog_set_default_response (prompt, "cancel");
  adw_alert_dialog_set_close_response (prompt, "cancel");
  adw_alert_dialog_choose (prompt, GTK_WIDGET (d->dialog), NULL, (GAsyncReadyCallback) on_restart_response, r);
}

static void
on_settings_saved (gboolean ok, const char *message, gpointer data)
{
  CsAlive *alive = ((gpointer *) data)[0];
  SettingsDialog *d = ((gpointer *) data)[1];

  g_free (data);
  if (!alive->dead)
    {
      d->saving = FALSE;
      gtk_widget_set_sensitive (d->content, TRUE);
      adw_dialog_set_can_close (d->dialog, TRUE);
      if (ok)
        adw_dialog_force_close (d->dialog);
      else if (message)
        cs_message (GTK_WIDGET (d->dialog), S_("Could not save extension settings"), message);
    }
  cs_alive_unref (alive);
}

static void
on_settings_save (G_GNUC_UNUSED GtkButton *button, gpointer data)
{
  SettingsDialog *d = data;
  gpointer *pair;

  if (d->saving || !g_hash_table_size (d->changes))
    return;
  d->saving = TRUE;
  gtk_widget_set_sensitive (d->content, FALSE);
  adw_dialog_set_can_close (d->dialog, FALSE);
  pair = g_new (gpointer, 2);
  pair[0] = cs_alive_ref (d->alive);
  pair[1] = d;
  cs_ext_manager_save_settings (d->manager, d->record, d->original, d->changes, confirm_restart, d,
                                on_settings_saved, pair);
}

static void
settings_dialog_present (GtkWidget *parent, CsExtManager *manager, JsonObject *record)
{
  JsonArray *settings = cs_json_array (record, "settings");
  guint n = settings ? json_array_get_length (settings) : 0;
  SettingsDialog *d = g_new0 (SettingsDialog, 1);
  AdwDialog *dialog = adw_dialog_new ();
  GtkWidget *toolbar = adw_toolbar_view_new ();
  GtkWidget *header = adw_header_bar_new ();
  GtkWidget *page = adw_preferences_page_new ();
  GtkWidget *group = adw_preferences_group_new ();
  GtkWidget *reset = gtk_button_new_with_label (S_("Restore Defaults"));
  JsonObject *ext = cs_ext_manager_extension (manager, cs_json_str (record, "extension_id", ""));
  const char *variant_id = cs_json_str (record, "variant", NULL);
  JsonObject *variant = ext && variant_id ? cs_ext_variant (ext, variant_id) : NULL;
  const char *name = variant ? cs_json_str (variant, "name", "") : ext ? cs_ext_name (ext)
                     : cs_json_str (record, "package_name", "");
  g_autofree char *title = g_strdup_printf ("%s · %s", name, cs_json_str (record, "version", ""));
  g_autofree char *title_markup = cs_markup (title);
  g_autoptr(GtkListItemFactory) selected_factory = cs_choice_factory (FALSE, FALSE);
  g_autoptr(GtkListItemFactory) menu_factory = cs_choice_factory (TRUE, FALSE);

  d->dialog = dialog;
  d->alive = cs_alive_new (GTK_WIDGET (dialog));
  d->manager = g_object_ref (manager);
  d->record = json_object_ref (record);
  d->original = cs_ext_manager_read_settings (manager, record);
  d->changes = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
  d->rows = g_ptr_array_new ();
  d->content = toolbar;
  g_object_set_data_full (G_OBJECT (dialog), "cs-settings", d, settings_dialog_free);

  adw_dialog_set_title (dialog, S_("Extension Settings"));
  adw_dialog_set_content_width (dialog, 520);
  adw_dialog_set_content_height (dialog, MIN (520, 165 + 70 * (int) n));
  d->save = gtk_button_new_with_label (S_("Save"));
  gtk_widget_set_sensitive (d->save, FALSE);
  gtk_widget_add_css_class (d->save, "suggested-action");
  g_signal_connect (d->save, "clicked", G_CALLBACK (on_settings_save), d);
  adw_header_bar_pack_end (ADW_HEADER_BAR (header), d->save);
  adw_toolbar_view_add_top_bar (ADW_TOOLBAR_VIEW (toolbar), header);
  adw_preferences_group_set_title (ADW_PREFERENCES_GROUP (group), title_markup);
  for (guint i = 0; i < n; i++)
    {
      JsonObject *item = json_array_get_object_element (settings, i);
      JsonArray *choices = cs_json_array (item, "choices");
      const char *id = cs_json_str (item, "id", "");
      const char *current = g_hash_table_lookup (d->original, id);
      g_autoptr(GtkStringList) options = gtk_string_list_new (NULL);
      GtkWidget *row = adw_combo_row_new ();
      g_autofree char *prop = cs_markup (cs_json_str (item, "property", ""));
      guint selected = G_MAXUINT;

      adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), prop);
      adw_combo_row_set_factory (ADW_COMBO_ROW (row), selected_factory);
      adw_combo_row_set_list_factory (ADW_COMBO_ROW (row), menu_factory);
      if (cs_json_str (item, "subtitle", NULL))
        {
          g_autofree char *sub = cs_markup (cs_json_str (item, "subtitle", ""));
          adw_action_row_set_subtitle (ADW_ACTION_ROW (row), sub);
        }
      for (guint j = 0; choices && j < json_array_get_length (choices); j++)
        {
          const char *choice = json_array_get_string_element (choices, j);
          gtk_string_list_append (options, choice);
          if (g_strcmp0 (choice, current) == 0)
            selected = j;
        }
      if (selected == G_MAXUINT)
        {
          g_autofree char *custom = current ? cs_fmt (S_("Custom ({0})"), "0", current, NULL) : g_strdup (S_("Not set"));
          selected = g_list_model_get_n_items (G_LIST_MODEL (options));
          gtk_string_list_append (options, custom);
        }
      adw_combo_row_set_model (ADW_COMBO_ROW (row), G_LIST_MODEL (options));
      adw_combo_row_set_selected (ADW_COMBO_ROW (row), selected);
      g_object_set_data_full (G_OBJECT (row), "cs-item", json_object_ref (item), (GDestroyNotify) json_object_unref);
      g_signal_connect (row, "notify::selected", G_CALLBACK (on_setting_selected), d);
      g_ptr_array_add (d->rows, row);
      adw_preferences_group_add (ADW_PREFERENCES_GROUP (group), row);
    }
  gtk_widget_set_halign (reset, GTK_ALIGN_END);
  gtk_widget_set_margin_top (reset, 12);
  gtk_widget_add_css_class (reset, "flat");
  g_signal_connect (reset, "clicked", G_CALLBACK (on_restore_defaults), d);
  adw_preferences_group_add (ADW_PREFERENCES_GROUP (group), reset);
  adw_preferences_page_add (ADW_PREFERENCES_PAGE (page), ADW_PREFERENCES_GROUP (group));
  adw_toolbar_view_set_content (ADW_TOOLBAR_VIEW (toolbar), page);
  adw_dialog_set_child (dialog, toolbar);
  adw_dialog_present (dialog, parent);
}

static void
on_settings_button (GtkButton *button, gpointer data)
{
  CsExtManager *manager = data;
  JsonObject *record = g_object_get_data (G_OBJECT (button), "cs-record");

  settings_dialog_present (GTK_WIDGET (button), manager, record);
}

GtkWidget *
cs_ext_settings_button (CsExtManager *manager, JsonObject *record)
{
  GtkWidget *button = gtk_button_new_from_icon_name ("preferences-system-symbolic");

  gtk_widget_set_valign (button, GTK_ALIGN_CENTER);
  gtk_widget_set_tooltip_text (button, S_("Extension Settings"));
  gtk_widget_add_css_class (button, "flat");
  g_object_set_data_full (G_OBJECT (button), "cs-record", json_object_ref (record), (GDestroyNotify) json_object_unref);
  g_signal_connect_object (button, "clicked", G_CALLBACK (on_settings_button), manager, 0);
  return button;
}

/* ---- Rows --------------------------------------------------------------------------- */

typedef struct _Page Page;

static void open_detail_cb (AdwActionRow *row, gpointer data);

static GtkWidget *
extension_row (Page *page, JsonObject *ext, JsonObject *category, JsonObject *record, JsonObject *update,
               const char *helper_error, GtkWidget *settings, gboolean conflict, gboolean compatible,
               gboolean show_category, gboolean browse, gboolean activatable,
               GCallback on_update, GCallback on_uninstall)
{
  GtkWidget *row = adw_action_row_new ();
  const char *name = ext ? cs_ext_name (ext) : record ? cs_json_str (record, "package_name", "") : S_("Unknown Extension");
  g_autofree char *title = cs_markup (name);
  g_autoptr(GPtrArray) parts = g_ptr_array_new_with_free_func (g_free);
  g_autoptr(GPtrArray) texts = g_ptr_array_new ();
  g_autoptr(GPtrArray) styles = g_ptr_array_new ();
  g_autofree char *subtitle = NULL, *subtitle_markup = NULL;

  gtk_list_box_row_set_activatable (GTK_LIST_BOX_ROW (row), activatable);
  adw_action_row_set_title_lines (ADW_ACTION_ROW (row), 1);
  adw_action_row_set_subtitle_lines (ADW_ACTION_ROW (row), 2);
  adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), title);
  if (!browse && record)
    {
      const char *version = cs_json_str (record, "version", "");
      const char *variant_id = cs_json_str (record, "variant", NULL);
      if (update)
        g_ptr_array_add (parts, g_strdup_printf ("%s → %s", version, cs_json_str (update, "version", "")));
      else
        g_ptr_array_add (parts, g_strdup (version));
      if (ext && variant_id)
        {
          JsonObject *variant = cs_ext_variant (ext, variant_id);
          g_ptr_array_add (parts, g_strdup (variant ? cs_json_str (variant, "name", "") : variant_id));
        }
      if (!ext)
        g_ptr_array_add (parts, g_strdup (S_("Unavailable in catalog")));
      if (conflict)
        {
          g_ptr_array_add (texts, (gpointer) S_("Conflict"));
          g_ptr_array_add (styles, (gpointer) "ext-pill-conflict");
        }
      if (!compatible)
        {
          g_ptr_array_add (texts, (gpointer) S_("Incompatible"));
          g_ptr_array_add (styles, (gpointer) "ext-pill-warning");
        }
    }
  else if (ext)
    {
      if (show_category && category)
        g_ptr_array_add (parts, g_strdup (cs_json_str (category, "name", "")));
      if (*cs_json_str (ext, "summary", ""))
        g_ptr_array_add (parts, g_strdup (cs_json_str (ext, "summary", "")));
    }
  if (helper_error && *helper_error)
    {
      g_ptr_array_add (parts, g_strdup (helper_error));
      adw_action_row_set_subtitle_lines (ADW_ACTION_ROW (row), 0);
    }
  g_ptr_array_add (parts, NULL);
  subtitle = g_strjoinv (" · ", (char **) parts->pdata);
  subtitle_markup = cs_markup (subtitle);
  adw_action_row_set_subtitle (ADW_ACTION_ROW (row), subtitle_markup);

  if (texts->len)
    {
      GtkWidget *strip;
      g_ptr_array_add (texts, NULL);
      g_ptr_array_add (styles, NULL);
      strip = cs_badge_strip ((const char *const *) texts->pdata, (const char *const *) styles->pdata);
      gtk_widget_set_valign (strip, GTK_ALIGN_CENTER);
      adw_action_row_add_suffix (ADW_ACTION_ROW (row), strip);
    }
  if (on_update)
    {
      GtkWidget *button = gtk_button_new_with_label (S_("Update"));
      gtk_widget_set_valign (button, GTK_ALIGN_CENTER);
      g_signal_connect (button, "clicked", on_update, page);
      g_object_set_data_full (G_OBJECT (button), "cs-ext", g_strdup (cs_json_str (record, "extension_id", "")), g_free);
      g_object_set_data_full (G_OBJECT (button), "cs-release", g_strdup (cs_json_str (update, "id", "")), g_free);
      adw_action_row_add_suffix (ADW_ACTION_ROW (row), button);
    }
  if (settings)
    adw_action_row_add_suffix (ADW_ACTION_ROW (row), settings);
  if (on_uninstall)
    {
      g_autoptr(GSimpleActionGroup) actions = g_simple_action_group_new ();
      g_autoptr(GSimpleAction) uninstall = g_simple_action_new ("uninstall", NULL);
      g_autoptr(GMenu) menu = g_menu_new ();
      GtkWidget *more = gtk_menu_button_new ();
      g_object_set_data_full (G_OBJECT (uninstall), "cs-ext", g_strdup (cs_json_str (record, "extension_id", "")), g_free);
      g_signal_connect (uninstall, "activate", on_uninstall, page);
      g_action_map_add_action (G_ACTION_MAP (actions), G_ACTION (uninstall));
      gtk_widget_insert_action_group (row, "extension", G_ACTION_GROUP (actions));
      g_menu_append (menu, S_("Uninstall"), "extension.uninstall");
      gtk_menu_button_set_icon_name (GTK_MENU_BUTTON (more), "view-more-symbolic");
      gtk_menu_button_set_menu_model (GTK_MENU_BUTTON (more), G_MENU_MODEL (menu));
      gtk_widget_set_tooltip_text (more, S_("More actions"));
      gtk_widget_set_valign (more, GTK_ALIGN_CENTER);
      gtk_widget_add_css_class (more, "flat");
      adw_action_row_add_suffix (ADW_ACTION_ROW (row), more);
    }
  if (activatable)
    {
      if (browse)
        adw_action_row_add_suffix (ADW_ACTION_ROW (row), gtk_image_new_from_icon_name ("go-next-symbolic"));
      g_object_set_data_full (G_OBJECT (row), "cs-ext", g_strdup (ext ? cs_ext_id (ext) : ""), g_free);
      g_signal_connect (row, "activated", G_CALLBACK (open_detail_cb), page);
    }
  return row;
}

/* ---- The page ---------------------------------------------------------------------------- */

struct _Page {
  AdwNavigationView *nav;
  CsExtManager *manager;
  GtkWidget *root;
  GtkWidget *overlay;
  GtkWidget *outer;
  GtkWidget *installed_toggle, *browse_toggle;
  GtkWidget *inner;
  gboolean updating_switcher;
  gboolean initial_tab_chosen;
  int pending_result; /* -1 none, 0 failed, 1 ok */
  AdwToast *toast;
  /* installed */
  GtkWidget *installed_stack, *installed_holder;
  /* browse */
  GtkWidget *controls, *search, *filters, *category, *compat, *environment;
  GtkWidget *browse_stack, *results, *error_status, *retry;
  GPtrArray *category_ids; /* char*, NULL = All */
  char *selected_category;
  char *query;
  gboolean compatible_only;
  gboolean updating_filters;
  GSList *handlers;
};

typedef struct {
  gpointer instance;
  gulong id;
} Handler;

static void
page_free (gpointer data)
{
  Page *p = data;

  for (GSList *l = p->handlers; l; l = l->next)
    {
      Handler *h = l->data;
      g_signal_handler_disconnect (h->instance, h->id);
      g_free (h);
    }
  g_slist_free (p->handlers);
  g_object_unref (p->manager);
  g_clear_pointer (&p->category_ids, g_ptr_array_unref);
  g_free (p->selected_category);
  g_free (p->query);
  g_free (p);
}

static void
track (Page *p, gpointer instance, gulong id)
{
  Handler *h = g_new0 (Handler, 1);
  h->instance = instance;
  h->id = id;
  p->handlers = g_slist_prepend (p->handlers, h);
}

static void
clear_box (GtkWidget *box)
{
  GtkWidget *child;
  while ((child = gtk_widget_get_first_child (box)))
    gtk_box_remove (GTK_BOX (box), child);
}

GtkWidget *
cs_extensions_page_open_detail (GtkWidget *root, const char *ext_id)
{
  Page *p = g_object_get_data (G_OBJECT (root), "cs-extensions");
  g_autofree char *tag = g_strdup_printf ("ext-detail-%s", ext_id);
  GListModel *stack = adw_navigation_view_get_navigation_stack (p->nav);
  GtkWidget *page;

  for (guint i = 0; i < g_list_model_get_n_items (stack); i++)
    {
      g_autoptr(AdwNavigationPage) item = g_list_model_get_item (stack, i);
      if (g_strcmp0 (adw_navigation_page_get_tag (item), tag) == 0)
        {
          g_object_unref (stack);
          return GTK_WIDGET (item);
        }
    }
  g_object_unref (stack);
  page = cs_ext_detail_page_new (p->manager, ext_id);
  adw_navigation_page_set_tag (ADW_NAVIGATION_PAGE (page), tag);
  adw_navigation_view_push (p->nav, ADW_NAVIGATION_PAGE (page));
  return page;
}

static void
open_detail_cb (AdwActionRow *row, gpointer data)
{
  Page *p = data;
  cs_extensions_page_open_detail (p->root, g_object_get_data (G_OBJECT (row), "cs-ext"));
}

static void
on_quick_update (GtkButton *button, gpointer data)
{
  Page *p = data;
  GtkWidget *detail = cs_extensions_page_open_detail (p->root, g_object_get_data (G_OBJECT (button), "cs-ext"));
  cs_extension_detail_prompt_install (detail, g_object_get_data (G_OBJECT (button), "cs-release"));
}

static void
on_quick_uninstall (GSimpleAction *action, G_GNUC_UNUSED GVariant *param, gpointer data)
{
  Page *p = data;
  cs_ext_confirm_and_uninstall (p->root, p->manager, g_object_get_data (G_OBJECT (action), "cs-ext"), NULL, NULL);
}

static void select_tab (Page *p, const char *name);

static void
on_browse_extensions (G_GNUC_UNUSED GtkButton *b, gpointer data)
{
  select_tab (data, "browse");
}

typedef struct {
  JsonObject *record;
  gboolean has_update;
  char *name;
} Sortable;

static gint
sortable_cmp (gconstpointer a, gconstpointer b)
{
  const Sortable *x = *(Sortable **) a, *y = *(Sortable **) b;

  if (x->has_update != y->has_update)
    return x->has_update ? -1 : 1;
  return g_strcmp0 (x->name, y->name);
}

static void
sortable_free (gpointer data)
{
  Sortable *s = data;
  g_free (s->name);
  g_free (s);
}

static void
rebuild_installed (Page *p)
{
  g_autoptr(GPtrArray) installed = cs_ext_manager_installed_list (p->manager);
  g_autoptr(GPtrArray) items = g_ptr_array_new_with_free_func (sortable_free);
  GtkWidget *page, *group;

  if (!installed->len)
    {
      gtk_stack_set_visible_child_name (GTK_STACK (p->installed_stack), "empty");
      return;
    }
  clear_box (p->installed_holder);
  page = adw_preferences_page_new ();
  gtk_widget_set_vexpand (page, TRUE);
  group = adw_preferences_group_new ();
  for (guint i = 0; i < installed->len; i++)
    {
      JsonObject *record = installed->pdata[i];
      const char *id = cs_json_str (record, "extension_id", "");
      JsonObject *ext = cs_ext_manager_extension (p->manager, id);
      Sortable *s = g_new0 (Sortable, 1);
      s->record = record;
      s->has_update = cs_ext_manager_find_update (p->manager, id, TRUE) != NULL;
      s->name = g_utf8_casefold (ext ? cs_ext_name (ext) : cs_json_str (record, "package_name", ""), -1);
      g_ptr_array_add (items, s);
    }
  g_ptr_array_sort (items, sortable_cmp);
  for (guint i = 0; i < items->len; i++)
    {
      JsonObject *record = ((Sortable *) items->pdata[i])->record;
      const char *id = cs_json_str (record, "extension_id", "");
      JsonObject *ext = cs_ext_manager_extension (p->manager, id);
      JsonObject *update = cs_ext_manager_find_update (p->manager, id, TRUE);
      g_autoptr(CsCompat) update_compat = update ? cs_ext_manager_check (p->manager, update) : NULL;
      const char *update_error = update_compat ? update_compat->helper_error : "";
      JsonObject *installed_rel = ext ? cs_ext_release (ext, cs_json_str (record, "release_id", "")) : NULL;
      g_autoptr(CsCompat) compat = installed_rel ? cs_ext_manager_check (p->manager, installed_rel) : NULL;
      g_autoptr(GPtrArray) conflicts = ext ? cs_ext_manager_conflicts (p->manager, ext) : NULL;
      JsonArray *settings = cs_json_array (record, "settings");
      GtkWidget *row = extension_row (p, ext, NULL, record, update, update_error,
                                      settings && json_array_get_length (settings)
                                        ? cs_ext_settings_button (p->manager, record) : NULL,
                                      conflicts && conflicts->len > 0, !compat || cs_compat_ok (compat),
                                      FALSE, FALSE, ext != NULL,
                                      update && !*update_error ? G_CALLBACK (on_quick_update) : NULL,
                                      G_CALLBACK (on_quick_uninstall));
      adw_preferences_group_add (ADW_PREFERENCES_GROUP (group), row);
    }
  adw_preferences_page_add (ADW_PREFERENCES_PAGE (page), ADW_PREFERENCES_GROUP (group));
  gtk_box_append (GTK_BOX (p->installed_holder), page);
  gtk_stack_set_visible_child_name (GTK_STACK (p->installed_stack), "list");
}

static GtkWidget *
browse_row (Page *p, JsonObject *ext, JsonObject *category, gboolean show_category)
{
  g_autofree char *error = NULL;
  JsonArray *releases = cs_ext_releases (ext);

  if (releases && json_array_get_length (releases) && !cs_ext_manager_recommend_release (p->manager, ext, NULL))
    {
      JsonObject *variant = cs_ext_manager_recommend_variant (p->manager, ext);
      g_autoptr(GPtrArray) list = cs_ext_releases_for_variant (ext, variant ? cs_json_str (variant, "id", NULL) : NULL);
      if (list->len)
        {
          g_autoptr(CsCompat) c = cs_ext_manager_check (p->manager, list->pdata[0]);
          error = g_strdup (c->helper_error);
        }
    }
  return extension_row (p, ext, category, NULL, NULL, error, NULL, FALSE, TRUE, show_category, TRUE, TRUE,
                        NULL, NULL);
}

static void
rebuild_list (Page *p)
{
  int count = (p->selected_category != NULL) + p->compatible_only;
  g_autoptr(GPtrArray) extensions = NULL;
  GtkWidget *page;

  if (count)
    {
      g_autofree char *n = g_strdup_printf ("%d", count);
      g_autofree char *label = cs_fmt (S_("Filters ({0})"), "0", n, NULL);
      gtk_menu_button_set_label (GTK_MENU_BUTTON (p->filters), label);
    }
  else
    gtk_menu_button_set_label (GTK_MENU_BUTTON (p->filters), S_("Filters"));
  extensions = cs_ext_manager_extensions (p->manager, p->selected_category, p->query, p->compatible_only);
  if (!extensions->len)
    {
      gtk_stack_set_visible_child_name (GTK_STACK (p->browse_stack), "empty");
      return;
    }
  clear_box (p->results);
  page = adw_preferences_page_new ();
  gtk_widget_set_vexpand (page, TRUE);
  if (!p->selected_category && (!p->query || !*p->query))
    {
      g_autoptr(GPtrArray) categories = cs_ext_manager_categories (p->manager);
      for (guint c = 0; c < categories->len; c++)
        {
          JsonObject *cat = categories->pdata[c];
          GtkWidget *group = NULL;
          for (guint i = 0; i < extensions->len; i++)
            {
              JsonObject *ext = extensions->pdata[i];
              if (g_strcmp0 (cs_json_str (ext, "category", ""), cs_json_str (cat, "id", "")) != 0)
                continue;
              if (!group)
                {
                  g_autofree char *title = cs_markup (cs_json_str (cat, "name", ""));
                  group = adw_preferences_group_new ();
                  adw_preferences_group_set_title (ADW_PREFERENCES_GROUP (group), title);
                }
              adw_preferences_group_add (ADW_PREFERENCES_GROUP (group), browse_row (p, ext, cat, FALSE));
            }
          if (group)
            adw_preferences_page_add (ADW_PREFERENCES_PAGE (page), ADW_PREFERENCES_GROUP (group));
        }
    }
  else
    {
      GtkWidget *group = adw_preferences_group_new ();
      if (p->selected_category)
        {
          JsonObject *cat = cs_ext_manager_category (p->manager, p->selected_category);
          if (cat)
            {
              g_autofree char *title = cs_markup (cs_json_str (cat, "name", ""));
              adw_preferences_group_set_title (ADW_PREFERENCES_GROUP (group), title);
            }
        }
      else
        {
          g_autofree char *n = g_strdup_printf ("%u", extensions->len);
          g_autofree char *title = cs_fmt (S_("Search Results ({0})"), "0", n, NULL);
          g_autofree char *markup = cs_markup (title);
          adw_preferences_group_set_title (ADW_PREFERENCES_GROUP (group), markup);
        }
      for (guint i = 0; i < extensions->len; i++)
        {
          JsonObject *ext = extensions->pdata[i];
          adw_preferences_group_add (ADW_PREFERENCES_GROUP (group),
            browse_row (p, ext, cs_ext_manager_category (p->manager, cs_json_str (ext, "category", "")),
                        p->selected_category == NULL));
        }
      adw_preferences_page_add (ADW_PREFERENCES_PAGE (page), ADW_PREFERENCES_GROUP (group));
    }
  gtk_box_append (GTK_BOX (p->results), page);
  gtk_stack_set_visible_child_name (GTK_STACK (p->browse_stack), "results");
}

static void
rebuild_browse (Page *p)
{
  g_autoptr(GPtrArray) categories = NULL;
  g_autoptr(GtkStringList) names = NULL;
  const char *android = cs_ext_manager_android_version (p->manager);
  g_autofree char *environment = NULL;
  guint selected = 0;

  if (cs_ext_manager_state (p->manager) == CS_EXT_ERROR)
    {
      g_autoptr(GPtrArray) all = cs_ext_manager_extensions (p->manager, NULL, NULL, FALSE);
      if (!all->len)
        {
          const char *error = cs_ext_manager_error (p->manager);
          gtk_widget_set_visible (p->controls, FALSE);
          adw_status_page_set_description (ADW_STATUS_PAGE (p->error_status),
                                           *error ? error : S_("Could not fetch the extension catalog."));
          gtk_stack_set_visible_child_name (GTK_STACK (p->browse_stack), "error");
          return;
        }
    }
  gtk_widget_set_visible (p->controls, TRUE);
  if (android && *android)
    environment = g_strdup_printf ("Android %s · %s", android, cs_host_arch ());
  else
    environment = g_strdup (cs_host_arch ());
  gtk_label_set_text (GTK_LABEL (p->environment), environment);
  gtk_widget_set_visible (p->environment, *environment != '\0');
  categories = cs_ext_manager_categories (p->manager);
  g_clear_pointer (&p->category_ids, g_ptr_array_unref);
  p->category_ids = g_ptr_array_new_with_free_func (g_free);
  g_ptr_array_add (p->category_ids, NULL);
  names = gtk_string_list_new (NULL);
  gtk_string_list_append (names, S_("All"));
  for (guint i = 0; i < categories->len; i++)
    {
      const char *id = cs_json_str (categories->pdata[i], "id", "");
      g_ptr_array_add (p->category_ids, g_strdup (id));
      gtk_string_list_append (names, cs_json_str (categories->pdata[i], "name", ""));
      if (g_strcmp0 (id, p->selected_category) == 0)
        selected = i + 1;
    }
  if (p->selected_category && !selected)
    g_clear_pointer (&p->selected_category, g_free);
  p->updating_filters = TRUE;
  gtk_drop_down_set_model (GTK_DROP_DOWN (p->category), G_LIST_MODEL (names));
  gtk_drop_down_set_selected (GTK_DROP_DOWN (p->category), selected);
  p->updating_filters = FALSE;
  rebuild_list (p);
}

static void
update_tab_labels (Page *p)
{
  g_autoptr(GPtrArray) installed = cs_ext_manager_installed_list (p->manager);

  if (installed->len)
    {
      g_autofree char *n = g_strdup_printf ("%u", installed->len);
      g_autofree char *label = cs_fmt (S_("Installed ({0})"), "0", n, NULL);
      gtk_button_set_label (GTK_BUTTON (p->installed_toggle), label);
    }
  else
    gtk_button_set_label (GTK_BUTTON (p->installed_toggle), S_("Installed"));
}

static void
select_tab (Page *p, const char *name)
{
  p->updating_switcher = TRUE;
  gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (p->installed_toggle), g_str_equal (name, "installed"));
  gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (p->browse_toggle), g_str_equal (name, "browse"));
  gtk_stack_set_visible_child_name (GTK_STACK (p->inner), name);
  p->updating_switcher = FALSE;
}

static void
on_tab_toggled (GtkToggleButton *button, gpointer data)
{
  Page *p = data;
  const char *name = g_object_get_data (G_OBJECT (button), "cs-tab");

  if (p->updating_switcher)
    return;
  if (!gtk_toggle_button_get_active (button))
    {
      if (g_strcmp0 (gtk_stack_get_visible_child_name (GTK_STACK (p->inner)), name) == 0)
        {
          p->updating_switcher = TRUE;
          gtk_toggle_button_set_active (button, TRUE);
          p->updating_switcher = FALSE;
        }
      return;
    }
  select_tab (p, name);
}

static void
sync_state (Page *p)
{
  CsExtState state = cs_ext_manager_state (p->manager);
  g_autoptr(GPtrArray) installed = NULL;

  if (state == CS_EXT_UNINITIALIZED || state == CS_EXT_LOADING)
    {
      gtk_stack_set_visible_child_name (GTK_STACK (p->outer), "loading");
      return;
    }
  update_tab_labels (p);
  rebuild_installed (p);
  rebuild_browse (p);
  if (!p->initial_tab_chosen)
    {
      p->initial_tab_chosen = TRUE;
      installed = cs_ext_manager_installed_list (p->manager);
      select_tab (p, installed->len ? "installed" : "browse");
    }
  gtk_stack_set_visible_child_name (GTK_STACK (p->outer), "ready");
}

static void
on_manager_state (G_GNUC_UNUSED GObject *m, G_GNUC_UNUSED GParamSpec *pspec, gpointer data)
{
  sync_state (data);
}

static void
on_data_changed (CsExtManager *manager, gpointer data)
{
  Page *p = data;
  CsExtState state = cs_ext_manager_state (manager);

  if (state == CS_EXT_READY || state == CS_EXT_ERROR)
    {
      update_tab_labels (p);
      rebuild_installed (p);
      rebuild_browse (p);
    }
}

static void
on_retry_toast (G_GNUC_UNUSED AdwToast *toast, gpointer data)
{
  Page *p = data;
  cs_ext_manager_refresh (p->manager);
}

static void
on_toast_dismissed (AdwToast *toast, gpointer data)
{
  Page *p = data;
  if (p->toast == toast)
    p->toast = NULL;
}

static void
show_refresh_result (Page *p)
{
  AdwToast *toast;
  const char *title;
  gboolean success;

  if (p->pending_result < 0)
    return;
  success = p->pending_result == 1;
  p->pending_result = -1;
  if (success)
    title = S_("Extension list is up to date");
  else if (cs_ext_manager_state (p->manager) == CS_EXT_READY)
    title = S_("Update failed. Showing the saved list.");
  else
    title = S_("Could not update the extension list");
  toast = adw_toast_new (title);
  adw_toast_set_timeout (toast, success ? 3 : 7);
  if (!success)
    {
      adw_toast_set_button_label (toast, S_("Retry"));
      g_signal_connect (toast, "button-clicked", G_CALLBACK (on_retry_toast), p);
    }
  g_signal_connect (toast, "dismissed", G_CALLBACK (on_toast_dismissed), p);
  p->toast = toast;
  adw_toast_overlay_add_toast (ADW_TOAST_OVERLAY (p->overlay), toast);
}

static void
on_refresh_finished (G_GNUC_UNUSED CsExtManager *manager, gboolean success, gpointer data)
{
  Page *p = data;

  p->pending_result = success ? 1 : 0;
  if (gtk_widget_get_mapped (p->root))
    show_refresh_result (p);
}

static void
on_refreshing (GObject *manager, G_GNUC_UNUSED GParamSpec *pspec, gpointer data)
{
  Page *p = data;
  gboolean refreshing = cs_ext_manager_refreshing (CS_EXT_MANAGER (manager));

  gtk_widget_set_sensitive (p->retry, !refreshing);
  if (refreshing)
    {
      p->pending_result = -1;
      if (p->toast)
        adw_toast_dismiss (p->toast);
      p->toast = NULL;
    }
}

static void
on_page_mapped (G_GNUC_UNUSED GtkWidget *widget, gpointer data)
{
  show_refresh_result (data);
}

static void
on_category (GtkDropDown *dropdown, G_GNUC_UNUSED GParamSpec *pspec, gpointer data)
{
  Page *p = data;
  guint selected = gtk_drop_down_get_selected (dropdown);

  if (p->updating_filters || !p->category_ids || selected >= p->category_ids->len)
    return;
  g_free (p->selected_category);
  p->selected_category = g_strdup (p->category_ids->pdata[selected]);
  rebuild_list (p);
}

static void
on_search (GtkSearchEntry *entry, gpointer data)
{
  Page *p = data;
  g_free (p->query);
  p->query = g_strstrip (g_strdup (gtk_editable_get_text (GTK_EDITABLE (entry))));
  rebuild_list (p);
}

static void
on_compat (GtkCheckButton *check, gpointer data)
{
  Page *p = data;
  p->compatible_only = gtk_check_button_get_active (check);
  rebuild_list (p);
}

static void
on_clear_filters (G_GNUC_UNUSED GtkButton *b, gpointer data)
{
  Page *p = data;

  gtk_editable_set_text (GTK_EDITABLE (p->search), "");
  g_clear_pointer (&p->query, g_free);
  gtk_check_button_set_active (GTK_CHECK_BUTTON (p->compat), FALSE);
  p->compatible_only = FALSE;
  g_clear_pointer (&p->selected_category, g_free);
  p->updating_filters = TRUE;
  gtk_drop_down_set_selected (GTK_DROP_DOWN (p->category), 0);
  p->updating_filters = FALSE;
  rebuild_list (p);
}

static void
on_retry (G_GNUC_UNUSED GtkButton *b, gpointer data)
{
  Page *p = data;
  cs_ext_manager_refresh (p->manager);
}

static GtkWidget *
build_browse (Page *p)
{
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  GtkWidget *controls = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *filters = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);
  GtkWidget *category_label = gtk_label_new (S_("Category"));
  GtkWidget *popover = gtk_popover_new ();
  GtkWidget *empty = adw_status_page_new ();
  GtkWidget *clear = gtk_button_new_with_label (S_("Clear Filters"));
  g_autoptr(GtkListItemFactory) factory = cs_choice_factory (TRUE, FALSE);

  gtk_widget_set_vexpand (box, TRUE);
  p->controls = adw_clamp_new ();
  adw_clamp_set_maximum_size (ADW_CLAMP (p->controls), 640);
  adw_clamp_set_tightening_threshold (ADW_CLAMP (p->controls), 400);
  gtk_widget_set_margin_start (p->controls, 12);
  gtk_widget_set_margin_end (p->controls, 12);
  gtk_widget_set_margin_top (p->controls, 6);
  p->search = gtk_search_entry_new ();
  gtk_search_entry_set_placeholder_text (GTK_SEARCH_ENTRY (p->search), S_("Search extensions"));
  gtk_widget_set_hexpand (p->search, TRUE);
  g_signal_connect (p->search, "search-changed", G_CALLBACK (on_search), p);
  gtk_box_append (GTK_BOX (controls), p->search);
  gtk_widget_set_margin_start (filters, 8);
  gtk_widget_set_margin_end (filters, 8);
  gtk_widget_set_margin_top (filters, 8);
  gtk_widget_set_margin_bottom (filters, 8);
  gtk_label_set_xalign (GTK_LABEL (category_label), 0);
  gtk_box_append (GTK_BOX (filters), category_label);
  p->category = gtk_drop_down_new (NULL, NULL);
  gtk_drop_down_set_list_factory (GTK_DROP_DOWN (p->category), factory);
  g_signal_connect (p->category, "notify::selected", G_CALLBACK (on_category), p);
  gtk_box_append (GTK_BOX (filters), p->category);
  p->compat = gtk_check_button_new_with_label (S_("Compatible only"));
  g_signal_connect (p->compat, "toggled", G_CALLBACK (on_compat), p);
  gtk_box_append (GTK_BOX (filters), p->compat);
  p->environment = gtk_label_new (NULL);
  gtk_label_set_xalign (GTK_LABEL (p->environment), 0);
  gtk_widget_add_css_class (p->environment, "dim-label");
  gtk_box_append (GTK_BOX (filters), p->environment);
  gtk_popover_set_child (GTK_POPOVER (popover), filters);
  p->filters = gtk_menu_button_new ();
  gtk_menu_button_set_label (GTK_MENU_BUTTON (p->filters), S_("Filters"));
  gtk_menu_button_set_popover (GTK_MENU_BUTTON (p->filters), popover);
  gtk_box_append (GTK_BOX (controls), p->filters);
  adw_clamp_set_child (ADW_CLAMP (p->controls), controls);
  gtk_box_append (GTK_BOX (box), p->controls);

  p->browse_stack = gtk_stack_new ();
  gtk_widget_set_vexpand (p->browse_stack, TRUE);
  gtk_stack_set_transition_type (GTK_STACK (p->browse_stack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
  gtk_box_append (GTK_BOX (box), p->browse_stack);
  p->results = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_vexpand (p->results, TRUE);
  gtk_stack_add_named (GTK_STACK (p->browse_stack), p->results, "results");
  adw_status_page_set_icon_name (ADW_STATUS_PAGE (empty), "edit-find-symbolic");
  adw_status_page_set_title (ADW_STATUS_PAGE (empty), S_("No Matching Extensions"));
  adw_status_page_set_description (ADW_STATUS_PAGE (empty), S_("Try adjusting your search keywords or filters."));
  gtk_widget_add_css_class (clear, "pill");
  gtk_widget_set_halign (clear, GTK_ALIGN_CENTER);
  g_signal_connect (clear, "clicked", G_CALLBACK (on_clear_filters), p);
  adw_status_page_set_child (ADW_STATUS_PAGE (empty), clear);
  gtk_stack_add_named (GTK_STACK (p->browse_stack), empty, "empty");
  p->error_status = adw_status_page_new ();
  adw_status_page_set_icon_name (ADW_STATUS_PAGE (p->error_status), "network-error-symbolic");
  adw_status_page_set_title (ADW_STATUS_PAGE (p->error_status), S_("Failed to Load Catalog"));
  adw_status_page_set_description (ADW_STATUS_PAGE (p->error_status), S_("Could not fetch the extension catalog."));
  p->retry = gtk_button_new_with_label (S_("Retry"));
  gtk_widget_add_css_class (p->retry, "suggested-action");
  gtk_widget_add_css_class (p->retry, "pill");
  gtk_widget_set_halign (p->retry, GTK_ALIGN_CENTER);
  g_signal_connect (p->retry, "clicked", G_CALLBACK (on_retry), p);
  adw_status_page_set_child (ADW_STATUS_PAGE (p->error_status), p->retry);
  gtk_stack_add_named (GTK_STACK (p->browse_stack), p->error_status, "error");
  return box;
}

static GtkWidget *
build_installed (Page *p)
{
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  GtkWidget *empty = adw_status_page_new ();
  GtkWidget *browse = gtk_button_new_with_label (S_("Browse Extensions"));

  gtk_widget_set_vexpand (box, TRUE);
  p->installed_stack = gtk_stack_new ();
  gtk_widget_set_vexpand (p->installed_stack, TRUE);
  gtk_stack_set_transition_type (GTK_STACK (p->installed_stack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
  gtk_box_append (GTK_BOX (box), p->installed_stack);
  adw_status_page_set_icon_name (ADW_STATUS_PAGE (empty), "addon-symbolic");
  adw_status_page_set_title (ADW_STATUS_PAGE (empty), S_("No Extensions Installed"));
  adw_status_page_set_description (ADW_STATUS_PAGE (empty),
    S_("Browse available extensions to install ARM translation, Google Apps, MicroG, root managers, launchers, and more."));
  gtk_widget_add_css_class (browse, "suggested-action");
  gtk_widget_add_css_class (browse, "pill");
  gtk_widget_set_halign (browse, GTK_ALIGN_CENTER);
  g_signal_connect (browse, "clicked", G_CALLBACK (on_browse_extensions), p);
  adw_status_page_set_child (ADW_STATUS_PAGE (empty), browse);
  gtk_stack_add_named (GTK_STACK (p->installed_stack), empty, "empty");
  p->installed_holder = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_vexpand (p->installed_holder, TRUE);
  gtk_stack_add_named (GTK_STACK (p->installed_stack), p->installed_holder, "list");
  return box;
}

GtkWidget *
cs_extensions_page_new (AdwNavigationView *nav)
{
  Page *p = g_new0 (Page, 1);
  GtkWidget *root = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  GtkWidget *loading = gtk_box_new (GTK_ORIENTATION_VERTICAL, 12);
  GtkWidget *loading_label = gtk_label_new (S_("Loading Extensions..."));
  GtkWidget *ready = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  GtkWidget *clamp = adw_clamp_new ();
  GtkWidget *bar = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);

  cs_load_css ();
  p->nav = nav;
  p->manager = cs_ext_manager_new ();
  p->root = root;
  p->pending_result = -1;
  g_object_set_data_full (G_OBJECT (root), "cs-extensions", p, page_free);

  p->outer = gtk_stack_new ();
  gtk_widget_set_vexpand (p->outer, TRUE);
  gtk_stack_set_transition_type (GTK_STACK (p->outer), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
  p->overlay = adw_toast_overlay_new ();
  adw_toast_overlay_set_child (ADW_TOAST_OVERLAY (p->overlay), p->outer);
  gtk_widget_set_vexpand (p->overlay, TRUE);
  gtk_box_append (GTK_BOX (root), p->overlay);

  gtk_widget_set_halign (loading, GTK_ALIGN_CENTER);
  gtk_widget_set_valign (loading, GTK_ALIGN_CENTER);
  gtk_box_append (GTK_BOX (loading), cs_spinner (48));
  gtk_widget_add_css_class (loading_label, "dim-label");
  gtk_box_append (GTK_BOX (loading), loading_label);
  gtk_stack_add_named (GTK_STACK (p->outer), loading, "loading");

  gtk_widget_set_vexpand (ready, TRUE);
  adw_clamp_set_maximum_size (ADW_CLAMP (clamp), 640);
  gtk_widget_set_margin_top (clamp, 6);
  gtk_widget_set_margin_bottom (clamp, 6);
  gtk_widget_set_margin_start (clamp, 12);
  gtk_widget_set_margin_end (clamp, 12);
  gtk_widget_set_halign (bar, GTK_ALIGN_CENTER);
  gtk_widget_add_css_class (bar, "linked");
  p->installed_toggle = gtk_toggle_button_new_with_label (S_("Installed"));
  gtk_widget_set_size_request (p->installed_toggle, 100, -1);
  g_object_set_data (G_OBJECT (p->installed_toggle), "cs-tab", (gpointer) "installed");
  g_signal_connect (p->installed_toggle, "toggled", G_CALLBACK (on_tab_toggled), p);
  p->browse_toggle = gtk_toggle_button_new_with_label (S_("Browse"));
  gtk_widget_set_size_request (p->browse_toggle, 100, -1);
  g_object_set_data (G_OBJECT (p->browse_toggle), "cs-tab", (gpointer) "browse");
  g_signal_connect (p->browse_toggle, "toggled", G_CALLBACK (on_tab_toggled), p);
  gtk_box_append (GTK_BOX (bar), p->installed_toggle);
  gtk_box_append (GTK_BOX (bar), p->browse_toggle);
  adw_clamp_set_child (ADW_CLAMP (clamp), bar);
  gtk_box_append (GTK_BOX (ready), clamp);
  p->inner = gtk_stack_new ();
  gtk_widget_set_vexpand (p->inner, TRUE);
  gtk_stack_set_transition_type (GTK_STACK (p->inner), GTK_STACK_TRANSITION_TYPE_SLIDE_LEFT_RIGHT);
  gtk_box_append (GTK_BOX (ready), p->inner);
  gtk_stack_add_named (GTK_STACK (p->inner), build_installed (p), "installed");
  gtk_stack_add_named (GTK_STACK (p->inner), build_browse (p), "browse");
  gtk_stack_add_named (GTK_STACK (p->outer), ready, "ready");
  gtk_stack_set_visible_child_name (GTK_STACK (p->outer), "loading");
  select_tab (p, "browse");

  g_signal_connect (root, "map", G_CALLBACK (on_page_mapped), p);
  track (p, p->manager, g_signal_connect (p->manager, "refresh-finished", G_CALLBACK (on_refresh_finished), p));
  track (p, p->manager, g_signal_connect (p->manager, "notify::refreshing", G_CALLBACK (on_refreshing), p));
  track (p, p->manager, g_signal_connect (p->manager, "notify::state", G_CALLBACK (on_manager_state), p));
  track (p, p->manager, g_signal_connect (p->manager, "catalog-updated", G_CALLBACK (on_data_changed), p));
  track (p, p->manager, g_signal_connect (p->manager, "installed-changed", G_CALLBACK (on_data_changed), p));
  sync_state (p);
  return root;
}

CsExtManager *
cs_extensions_page_manager (GtkWidget *root)
{
  Page *p = g_object_get_data (G_OBJECT (root), "cs-extensions");
  return p ? p->manager : NULL;
}

void
cs_extensions_page_refresh (GtkWidget *root)
{
  Page *p = g_object_get_data (G_OBJECT (root), "cs-extensions");
  if (p)
    cs_ext_manager_refresh (p->manager);
}
