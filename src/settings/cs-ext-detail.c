/* cs-ext-detail.c: Cocoon Settings, the page of one extension: variants,
 * versions, conflicts, progress and logs, details and hooks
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

typedef struct {
  CsExtManager *manager;
  char *ext_id;
  GtkWidget *page;
  CsAlive *alive;
  GtkWidget *prefs;
  GtkWidget *hero_holder;
  GtkWidget *banners_group, *banners_box;
  GtkWidget *progress_group, *progress_label, *progress_bar, *log_expander, *log_view;
  GtkTextBuffer *log_buffer;
  GtkWidget *variant_group, *variant_row;
  GtkWidget *versions_group, *version_list;
  GtkWidget *meta_group;
  GPtrArray *notices;
  gboolean install_pending;
  char *selected_variant;
  char *selected_release;
  GPtrArray *variants; /* JsonObject* in order */
  GPtrArray *variant_labels;
  GPtrArray *release_ids; /* shown rows */
  GSList *handlers;
  gboolean connected;
} Detail;

static void rebuild_all (Detail *d);
static void rebuild_versions (Detail *d);
static void rebuild_banners (Detail *d);
static void rebuild_meta (Detail *d);

static JsonObject *
extension (Detail *d)
{
  return cs_ext_manager_extension (d->manager, d->ext_id);
}

static void
disconnect_manager (Detail *d)
{
  for (GSList *l = d->handlers; l; l = l->next)
    g_signal_handler_disconnect (d->manager, GPOINTER_TO_SIZE (l->data));
  g_slist_free (d->handlers);
  d->handlers = NULL;
  d->connected = FALSE;
}

static void
detail_free (gpointer data)
{
  Detail *d = data;

  disconnect_manager (d);
  g_object_unref (d->manager);
  cs_alive_unref (d->alive);
  g_free (d->ext_id);
  g_ptr_array_unref (d->notices);
  g_free (d->selected_variant);
  g_free (d->selected_release);
  g_clear_pointer (&d->variants, g_ptr_array_unref);
  g_clear_pointer (&d->variant_labels, g_ptr_array_unref);
  g_clear_pointer (&d->release_ids, g_ptr_array_unref);
  g_free (d);
}

static JsonObject *
selected_release (Detail *d)
{
  JsonObject *ext = extension (d), *rel;
  g_autoptr(GPtrArray) releases = NULL;

  if (!ext)
    return NULL;
  if (d->selected_release && (rel = cs_ext_release (ext, d->selected_release)))
    return rel;
  if ((rel = cs_ext_manager_recommend_release (d->manager, ext, d->selected_variant)))
    return rel;
  releases = cs_ext_releases_for_variant (ext, d->selected_variant);
  return releases->len ? releases->pdata[0] : NULL;
}

static void
init_default_selection (Detail *d)
{
  JsonObject *ext = extension (d), *record, *rel;
  JsonArray *variants;

  if (!ext)
    return;
  record = cs_ext_manager_installed (d->manager, d->ext_id);
  variants = cs_ext_variants (ext);
  g_clear_pointer (&d->selected_variant, g_free);
  if (variants && json_array_get_length (variants))
    {
      const char *inst = record ? cs_json_str (record, "variant", NULL) : NULL;
      if (inst && cs_ext_variant (ext, inst))
        d->selected_variant = g_strdup (inst);
      else
        {
          JsonObject *v = cs_ext_manager_recommend_variant (d->manager, ext);
          d->selected_variant = g_strdup (cs_json_str (v ? v : json_array_get_object_element (variants, 0), "id", ""));
        }
    }
  rel = cs_ext_manager_recommend_release (d->manager, ext, d->selected_variant);
  g_free (d->selected_release);
  d->selected_release = rel ? g_strdup (cs_json_str (rel, "id", "")) : NULL;
}

static void
clear_box (GtkWidget *box)
{
  GtkWidget *child;
  while ((child = gtk_widget_get_first_child (box)))
    gtk_box_remove (GTK_BOX (box), child);
}

/* ---- Hero -------------------------------------------------------------------------- */

static void
on_refreshed_catalog (G_GNUC_UNUSED CsExtManager *m, G_GNUC_UNUSED gboolean ok, gpointer data)
{
  (void) data;
}

static void
on_refresh_catalog (GtkButton *button, gpointer data)
{
  Detail *d = data;
  gtk_widget_set_sensitive (GTK_WIDGET (button), FALSE);
  cs_ext_manager_refresh (d->manager);
}

static void
rebuild_hero (Detail *d)
{
  JsonObject *ext = extension (d), *record, *category;
  GtkWidget *card, *top, *name;
  g_autoptr(GPtrArray) texts = g_ptr_array_new_with_free_func (g_free);
  g_autoptr(GPtrArray) styles = g_ptr_array_new ();
  JsonArray *tags;

  clear_box (d->hero_holder);
  if (!ext)
    {
      CsExtState state = cs_ext_manager_state (d->manager);
      if (state == CS_EXT_UNINITIALIZED || state == CS_EXT_LOADING)
        gtk_box_append (GTK_BOX (d->hero_holder), cs_wrapped_label (S_("Loading Extensions...")));
      else
        {
          const char *error = cs_ext_manager_error (d->manager);
          GtkWidget *retry = gtk_button_new_with_label (S_("Refresh catalog"));
          gtk_box_append (GTK_BOX (d->hero_holder),
                          cs_wrapped_label (*error ? error : S_("This extension is unavailable in the current catalog.")));
          gtk_widget_set_halign (retry, GTK_ALIGN_CENTER);
          g_signal_connect (retry, "clicked", G_CALLBACK (on_refresh_catalog), d);
          gtk_box_append (GTK_BOX (d->hero_holder), retry);
        }
      return;
    }
  adw_navigation_page_set_title (ADW_NAVIGATION_PAGE (d->page), cs_ext_name (ext));
  record = cs_ext_manager_installed (d->manager, d->ext_id);
  card = gtk_box_new (GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_add_css_class (card, "card");
  gtk_widget_add_css_class (card, "ext-hero-card");
  gtk_box_append (GTK_BOX (d->hero_holder), card);
  top = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  name = cs_wrapped_label (cs_ext_name (ext));
  gtk_widget_set_hexpand (name, TRUE);
  gtk_widget_add_css_class (name, "title-2");
  gtk_box_append (GTK_BOX (top), name);
  if (*cs_json_str (ext, "homepage", ""))
    {
      GtkWidget *home = gtk_link_button_new_with_label (cs_json_str (ext, "homepage", ""), S_("Homepage"));
      gtk_widget_add_css_class (home, "ext-hero-link");
      gtk_widget_set_tooltip_text (home, cs_json_str (ext, "homepage", ""));
      gtk_widget_set_valign (home, GTK_ALIGN_CENTER);
      gtk_box_append (GTK_BOX (top), home);
    }
  gtk_box_append (GTK_BOX (card), top);
  if (*cs_json_str (ext, "summary", ""))
    {
      GtkWidget *summary = cs_wrapped_label (cs_json_str (ext, "summary", ""));
      gtk_widget_add_css_class (summary, "dim-label");
      gtk_box_append (GTK_BOX (card), summary);
    }
  category = cs_ext_manager_category (d->manager, cs_json_str (ext, "category", ""));
  if (category)
    {
      g_ptr_array_add (texts, g_strdup (cs_json_str (category, "name", "")));
      g_ptr_array_add (styles, (gpointer) "ext-pill-muted");
    }
  tags = cs_json_array (ext, "tags");
  for (guint i = 0; tags && i < json_array_get_length (tags); i++)
    {
      const char *tag = json_array_get_string_element (tags, i);
      g_autofree char *a = category ? g_utf8_casefold (tag, -1) : NULL;
      g_autofree char *b = category ? g_utf8_casefold (cs_json_str (category, "name", ""), -1) : NULL;
      if (category && g_str_equal (a, b))
        continue;
      g_ptr_array_add (texts, g_strdup_printf ("#%s", tag));
      g_ptr_array_add (styles, (gpointer) "ext-pill-muted");
    }
  if (texts->len)
    {
      g_ptr_array_add (texts, NULL);
      g_ptr_array_add (styles, NULL);
      gtk_box_append (GTK_BOX (card), cs_badge_strip ((const char *const *) texts->pdata,
                                                      (const char *const *) styles->pdata));
    }
  if (record)
    {
      GtkWidget *line = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 10);
      GtkWidget *sep = gtk_separator_new (GTK_ORIENTATION_HORIZONTAL);
      const char *variant_id = cs_json_str (record, "variant", NULL);
      JsonObject *variant = variant_id ? cs_ext_variant (ext, variant_id) : NULL;
      g_autofree char *version = variant ? g_strdup_printf ("%s · %s", cs_json_str (record, "version", ""),
                                                            cs_json_str (variant, "name", ""))
                                         : g_strdup (cs_json_str (record, "version", ""));
      GtkWidget *label = gtk_label_new (version);
      JsonArray *settings = cs_json_array (record, "settings");

      gtk_widget_add_css_class (card, "has-installed-row");
      gtk_widget_set_margin_top (sep, 6);
      gtk_box_append (GTK_BOX (card), sep);
      gtk_widget_set_size_request (line, -1, 34);
      gtk_box_append (GTK_BOX (line), cs_badge (S_("Installed"), "ext-pill-installed"));
      gtk_label_set_xalign (GTK_LABEL (label), 0);
      gtk_widget_set_hexpand (label, TRUE);
      gtk_widget_set_valign (label, GTK_ALIGN_CENTER);
      gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_MIDDLE);
      gtk_widget_set_tooltip_text (label, version);
      gtk_box_append (GTK_BOX (line), label);
      if (settings && json_array_get_length (settings))
        gtk_box_append (GTK_BOX (line), cs_ext_settings_button (d->manager, record));
      gtk_box_append (GTK_BOX (card), line);
    }
}

/* ---- Banners ----------------------------------------------------------------------------- */

static void
rebuild_banners (Detail *d)
{
  JsonObject *ext = extension (d), *rel;
  gboolean any = FALSE;
  g_autoptr(GPtrArray) conflicts = NULL;

  clear_box (d->banners_box);
  if (!ext)
    {
      gtk_widget_set_visible (d->banners_group, FALSE);
      return;
    }
  for (guint i = 0; i < d->notices->len; i++)
    {
      gtk_box_append (GTK_BOX (d->banners_box),
                      cs_banner ("dialog-information-symbolic", S_("Post-Operation Notice"),
                                 d->notices->pdata[i], "ext-banner-info"));
      any = TRUE;
    }
  conflicts = cs_ext_manager_conflicts (d->manager, ext);
  if (conflicts->len)
    {
      GString *body = g_string_new (NULL);
      for (guint i = 0; i < conflicts->len; i++)
        {
          CsConflict *c = conflicts->pdata[i];
          g_autofree char *reasons = NULL, *line = NULL;
          g_ptr_array_add (c->reasons, NULL);
          reasons = g_strjoinv (", ", (char **) c->reasons->pdata);
          g_ptr_array_remove_index (c->reasons, c->reasons->len - 1);
          line = cs_fmt (S_("{0} ({1}) — conflicts on: {2}"), "0", c->display_name, "1", c->installed_version,
                         "2", reasons, NULL);
          g_string_append_printf (body, "%s\n", line);
        }
      g_string_append (body, S_("Installing this extension will uninstall the conflicting extension(s) first."));
      gtk_box_append (GTK_BOX (d->banners_box),
                      cs_banner ("dialog-error-symbolic", S_("Conflicts with Installed Extension"), body->str,
                                 "ext-banner-error"));
      g_string_free (body, TRUE);
      any = TRUE;
    }
  rel = selected_release (d);
  if (rel)
    {
      g_autoptr(CsCompat) c = cs_ext_manager_check (d->manager, rel);
      if (!cs_compat_ok (c))
        {
          g_autofree char *title = *c->helper_error ? g_strdup (S_("Incompatible Helper version"))
                                   : cs_fmt (S_("Compatibility Warning ({0})"), "0", cs_json_str (rel, "version", ""), NULL);
          g_autofree char *body = NULL;
          g_ptr_array_add (c->messages, NULL);
          body = g_strjoinv ("\n", (char **) c->messages->pdata);
          g_ptr_array_remove_index (c->messages, c->messages->len - 1);
          gtk_box_append (GTK_BOX (d->banners_box),
                          cs_banner ("dialog-warning-symbolic", title, body, "ext-banner-warning"));
          any = TRUE;
        }
    }
  gtk_widget_set_visible (d->banners_group, any);
}

/* ---- Variants ------------------------------------------------------------------------------- */

static void
on_variant_selected (AdwComboRow *row, G_GNUC_UNUSED GParamSpec *pspec, gpointer data)
{
  Detail *d = data;
  guint index = adw_combo_row_get_selected (row);
  JsonObject *variant, *ext, *rel;
  g_autofree char *title = NULL, *subtitle = NULL;

  if (!d->variants || index >= d->variants->len)
    return;
  variant = d->variants->pdata[index];
  title = cs_markup (d->variant_labels->pdata[index]);
  subtitle = cs_markup (cs_json_str (variant, "description", ""));
  adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), title);
  adw_action_row_set_subtitle (ADW_ACTION_ROW (row), subtitle);
  if (g_strcmp0 (cs_json_str (variant, "id", ""), d->selected_variant) == 0)
    return;
  g_free (d->selected_variant);
  d->selected_variant = g_strdup (cs_json_str (variant, "id", ""));
  ext = extension (d);
  if (ext)
    {
      rel = cs_ext_manager_recommend_release (d->manager, ext, d->selected_variant);
      g_free (d->selected_release);
      d->selected_release = rel ? g_strdup (cs_json_str (rel, "id", "")) : NULL;
    }
  rebuild_banners (d);
  rebuild_versions (d);
  rebuild_meta (d);
}

static void
rebuild_variant (Detail *d)
{
  JsonObject *ext = extension (d), *record;
  JsonArray *variants = ext ? cs_ext_variants (ext) : NULL;
  g_autoptr(GtkStringList) labels = NULL;
  g_autoptr(GtkListItemFactory) factory = NULL;
  guint selected = 0;

  if (d->variant_row)
    adw_preferences_group_remove (ADW_PREFERENCES_GROUP (d->variant_group), d->variant_row);
  d->variant_row = NULL;
  g_clear_pointer (&d->variants, g_ptr_array_unref);
  g_clear_pointer (&d->variant_labels, g_ptr_array_unref);
  gtk_widget_set_visible (d->variant_group, variants && json_array_get_length (variants));
  if (!variants || !json_array_get_length (variants))
    return;
  record = cs_ext_manager_installed (d->manager, d->ext_id);
  d->variants = g_ptr_array_new ();
  d->variant_labels = g_ptr_array_new_with_free_func (g_free);
  labels = gtk_string_list_new (NULL);
  for (guint i = 0; i < json_array_get_length (variants); i++)
    {
      JsonObject *v = json_array_get_object_element (variants, i);
      const char *id = cs_json_str (v, "id", "");
      g_autoptr(GPtrArray) marks = g_ptr_array_new ();
      char *label;
      if (record && g_strcmp0 (cs_json_str (record, "variant", NULL), id) == 0)
        g_ptr_array_add (marks, (gpointer) S_("Installed"));
      if (!cs_ext_manager_has_compatible (d->manager, ext, id))
        g_ptr_array_add (marks, (gpointer) S_("Incompatible"));
      else if (json_object_get_boolean_member_with_default (v, "recommended", FALSE))
        g_ptr_array_add (marks, (gpointer) S_("Recommended"));
      if (marks->len)
        {
          g_autofree char *joined = NULL;
          g_ptr_array_add (marks, NULL);
          joined = g_strjoinv (", ", (char **) marks->pdata);
          label = g_strdup_printf ("%s (%s)", cs_json_str (v, "name", ""), joined);
        }
      else
        label = g_strdup (cs_json_str (v, "name", ""));
      g_ptr_array_add (d->variants, v);
      g_ptr_array_add (d->variant_labels, label);
      gtk_string_list_append (labels, label);
      if (g_strcmp0 (id, d->selected_variant) == 0)
        selected = i;
    }
  factory = cs_choice_factory (TRUE, FALSE);
  d->variant_row = adw_combo_row_new ();
  {
    g_autofree char *title = cs_markup (d->variant_labels->pdata[selected]);
    g_autofree char *subtitle = cs_markup (cs_json_str (d->variants->pdata[selected], "description", ""));
    adw_preferences_row_set_title (ADW_PREFERENCES_ROW (d->variant_row), title);
    adw_combo_row_set_model (ADW_COMBO_ROW (d->variant_row), G_LIST_MODEL (labels));
    adw_combo_row_set_list_factory (ADW_COMBO_ROW (d->variant_row), factory);
    adw_combo_row_set_use_subtitle (ADW_COMBO_ROW (d->variant_row), TRUE);
    adw_combo_row_set_selected (ADW_COMBO_ROW (d->variant_row), selected);
    adw_action_row_set_subtitle (ADW_ACTION_ROW (d->variant_row), subtitle);
  }
  g_signal_connect (d->variant_row, "notify::selected-item", G_CALLBACK (on_variant_selected), d);
  adw_preferences_group_add (ADW_PREFERENCES_GROUP (d->variant_group), d->variant_row);
}

/* ---- Versions -------------------------------------------------------------------------------- */

static void confirm_and_install (Detail *d, const char *release_id);

static void
on_install_clicked (GtkButton *button, gpointer data)
{
  cs_extension_detail_prompt_install (((Detail *) data)->page, g_object_get_data (G_OBJECT (button), "cs-release"));
}

static void
on_uninstall_clicked (GtkButton *button, gpointer data)
{
  Detail *d = data;
  cs_ext_confirm_and_uninstall (GTK_WIDGET (button), d->manager, d->ext_id, NULL, NULL);
}

static void
on_release_activated (G_GNUC_UNUSED GtkListBox *list, GtkListBoxRow *row, gpointer data)
{
  Detail *d = data;
  int index = gtk_list_box_row_get_index (row);
  const char *id;

  if (!d->release_ids || index < 0 || (guint) index >= d->release_ids->len)
    return;
  id = d->release_ids->pdata[index];
  if (g_strcmp0 (id, d->selected_release) != 0)
    {
      g_free (d->selected_release);
      d->selected_release = g_strdup (id);
      rebuild_banners (d);
      rebuild_versions (d);
      rebuild_meta (d);
    }
}

static char *
format_timestamp (gint64 ts)
{
  g_autoptr(GDateTime) dt = NULL;

  if (ts <= 0)
    return g_strdup ("");
  dt = g_date_time_new_from_unix_utc (ts);
  return dt ? g_date_time_format (dt, "%Y-%m-%d") : g_strdup ("");
}

static void
rebuild_versions (Detail *d)
{
  JsonObject *ext = extension (d), *selected, *record;
  g_autoptr(GPtrArray) releases = NULL;
  gboolean busy;
  GtkWidget *list;
  g_autofree char *n = NULL, *title = NULL, *title_markup = NULL;

  if (d->version_list)
    adw_preferences_group_remove (ADW_PREFERENCES_GROUP (d->versions_group), d->version_list);
  d->version_list = NULL;
  g_clear_pointer (&d->release_ids, g_ptr_array_unref);
  releases = ext ? cs_ext_releases_for_variant (ext, d->selected_variant) : g_ptr_array_new ();
  gtk_widget_set_visible (d->versions_group, releases->len > 0);
  if (!releases->len)
    return;
  n = g_strdup_printf ("%u", releases->len);
  title = cs_fmt (S_("Available Versions ({0})"), "0", n, NULL);
  title_markup = cs_markup (title);
  adw_preferences_group_set_title (ADW_PREFERENCES_GROUP (d->versions_group), title_markup);
  list = gtk_list_box_new ();
  gtk_list_box_set_selection_mode (GTK_LIST_BOX (list), GTK_SELECTION_NONE);
  gtk_widget_add_css_class (list, "boxed-list");
  selected = selected_release (d);
  record = cs_ext_manager_installed (d->manager, d->ext_id);
  busy = cs_ext_manager_is_busy (d->manager) || d->install_pending;
  d->release_ids = g_ptr_array_new_with_free_func (g_free);
  for (guint i = 0; i < releases->len; i++)
    {
      JsonObject *rel = releases->pdata[i];
      const char *rel_id = cs_json_str (rel, "id", "");
      GtkWidget *row = gtk_list_box_row_new ();
      GtkWidget *content = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 10);
      GtkWidget *info = gtk_box_new (GTK_ORIENTATION_VERTICAL, 3);
      GtkWidget *title_box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
      g_autoptr(GPtrArray) parts = g_ptr_array_new_with_free_func (g_free);
      g_autoptr(GPtrArray) texts = g_ptr_array_new ();
      g_autoptr(GPtrArray) styles = g_ptr_array_new ();
      g_autoptr(CsCompat) compat = cs_ext_manager_check (d->manager, rel);
      g_autoptr(CsPlan) plan = cs_ext_manager_plan_install (d->manager, d->ext_id, rel_id);
      gboolean is_installed = record && g_strcmp0 (cs_json_str (record, "release_id", ""), rel_id) == 0;
      gboolean compatible = cs_compat_ok (compat);
      g_auto(GStrv) versions = cs_json_strv (rel, "android_versions");
      g_auto(GStrv) archs = cs_json_strv (rel, "arch");
      g_autofree char *subtitle_text = NULL;
      GtkWidget *subtitle, *button;
      const char *label;

      gtk_list_box_row_set_activatable (GTK_LIST_BOX_ROW (row), TRUE);
      gtk_widget_set_margin_start (content, 12);
      gtk_widget_set_margin_end (content, 12);
      gtk_widget_set_margin_top (content, 8);
      gtk_widget_set_margin_bottom (content, 8);
      gtk_widget_set_hexpand (info, TRUE);
      if (selected && g_strcmp0 (cs_json_str (selected, "id", ""), rel_id) == 0)
        {
          GtkWidget *tick = gtk_image_new_from_icon_name ("object-select-symbolic");
          gtk_widget_add_css_class (tick, "accent");
          gtk_box_append (GTK_BOX (title_box), tick);
        }
      gtk_box_append (GTK_BOX (title_box), cs_wrapped_label (cs_json_str (rel, "version", "")));
      gtk_box_append (GTK_BOX (info), title_box);
      if (versions[0])
        {
          g_autofree char *joined = g_strjoinv (", ", versions);
          g_ptr_array_add (parts, cs_fmt (S_("Android {0}"), "0", joined, NULL));
        }
      else
        g_ptr_array_add (parts, g_strdup (S_("Any Android")));
      g_ptr_array_add (parts, archs[0] ? g_strjoinv (", ", archs) : g_strdup (S_("Any Arch")));
      {
        char *date = format_timestamp (json_object_get_int_member_with_default (rel, "created_at", 0));
        if (*date)
          g_ptr_array_add (parts, date);
        else
          g_free (date);
      }
      if (*cs_json_str (rel, "release_notes", ""))
        g_ptr_array_add (parts, g_strdup (cs_json_str (rel, "release_notes", "")));
      g_ptr_array_add (parts, NULL);
      subtitle_text = g_strjoinv (" · ", (char **) parts->pdata);
      subtitle = cs_wrapped_label (subtitle_text);
      gtk_widget_add_css_class (subtitle, "caption");
      gtk_widget_add_css_class (subtitle, "dim-label");
      gtk_box_append (GTK_BOX (info), subtitle);
      if (i == 0)
        {
          g_ptr_array_add (texts, (gpointer) S_("Latest"));
          g_ptr_array_add (styles, (gpointer) "ext-pill-update");
        }
      if (is_installed)
        {
          g_ptr_array_add (texts, (gpointer) S_("Installed"));
          g_ptr_array_add (styles, (gpointer) "ext-pill-installed");
        }
      if (*compat->helper_error && rel != selected)
        {
          GtkWidget *warning = cs_wrapped_label (compat->helper_error);
          gtk_widget_add_css_class (warning, "warning");
          gtk_box_append (GTK_BOX (info), warning);
        }
      if (!compatible)
        {
          g_ptr_array_add (texts, (gpointer) S_("Incompatible"));
          g_ptr_array_add (styles, (gpointer) "ext-pill-warning");
        }
      if (texts->len)
        {
          g_ptr_array_add (texts, NULL);
          g_ptr_array_add (styles, NULL);
          gtk_box_append (GTK_BOX (info), cs_badge_strip ((const char *const *) texts->pdata,
                                                          (const char *const *) styles->pdata));
        }
      gtk_box_append (GTK_BOX (content), info);
      switch (plan ? plan->kind : CS_OP_INSTALL)
        {
        case CS_OP_UPGRADE: label = S_("Update"); break;
        case CS_OP_DOWNGRADE: label = S_("Downgrade"); break;
        case CS_OP_SWITCH_VARIANT: label = S_("Switch"); break;
        case CS_OP_REINSTALL: label = S_("Reinstall"); break;
        case CS_OP_INSTALL:
        case CS_OP_UNINSTALL:
        default: label = S_("Install"); break;
        }
      button = gtk_button_new_with_label (label);
      if (i == 0 && compatible && !is_installed)
        gtk_widget_add_css_class (button, "suggested-action");
      g_object_set_data_full (G_OBJECT (button), "cs-release", g_strdup (rel_id), g_free);
      g_signal_connect (button, "clicked", G_CALLBACK (on_install_clicked), d);
      gtk_widget_set_sensitive (button, !busy && !*compat->helper_error);
      gtk_widget_set_valign (button, GTK_ALIGN_CENTER);
      gtk_box_append (GTK_BOX (content), button);
      if (is_installed)
        {
          GtkWidget *uninstall = gtk_button_new_with_label (S_("Uninstall"));
          gtk_widget_set_valign (uninstall, GTK_ALIGN_CENTER);
          gtk_widget_add_css_class (uninstall, "destructive-action");
          gtk_widget_set_sensitive (uninstall, !busy);
          g_signal_connect (uninstall, "clicked", G_CALLBACK (on_uninstall_clicked), d);
          gtk_box_append (GTK_BOX (content), uninstall);
        }
      gtk_list_box_row_set_child (GTK_LIST_BOX_ROW (row), content);
      gtk_list_box_append (GTK_LIST_BOX (list), row);
      g_ptr_array_add (d->release_ids, g_strdup (rel_id));
    }
  g_signal_connect (list, "row-activated", G_CALLBACK (on_release_activated), d);
  adw_preferences_group_add (ADW_PREFERENCES_GROUP (d->versions_group), list);
  d->version_list = list;
}

/* ---- Details & Hooks --------------------------------------------------------------------------- */

static char *
describe_step (JsonObject *step)
{
  g_autoptr(GPtrArray) parts = g_ptr_array_new_with_free_func (g_free);
  JsonObjectIter iter;
  const char *action;
  JsonNode *args;

  json_object_iter_init (&iter, step);
  while (json_object_iter_next (&iter, &action, &args))
    {
      if (g_str_equal (action, "cp_to_data") && JSON_NODE_HOLDS_OBJECT (args))
        {
          JsonObject *a = json_node_get_object (args);
          g_ptr_array_add (parts, g_strdup_printf ("%s: %s -> %s", action, cs_json_str (a, "src", ""),
                                                   cs_json_str (a, "dest", "")));
        }
      else if (JSON_NODE_HOLDS_ARRAY (args))
        {
          JsonArray *list = json_node_get_array (args);
          guint n = json_array_get_length (list);
          GString *preview = g_string_new (NULL);
          for (guint i = 0; i < MIN (n, 3); i++)
            {
              JsonNode *item = json_array_get_element (list, i);
              g_autofree char *s = JSON_NODE_HOLDS_VALUE (item) && json_node_get_value_type (item) == G_TYPE_STRING
                                   ? g_strdup (json_node_get_string (item)) : cs_json_to_string (item, FALSE);
              g_string_append_printf (preview, "%s%s", i ? ", " : "", s);
            }
          if (n > 3)
            g_string_append_printf (preview, " (+%u)", n - 3);
          g_ptr_array_add (parts, g_strdup_printf ("%s: %s", action, preview->str));
          g_string_free (preview, TRUE);
        }
      else
        {
          g_autofree char *s = JSON_NODE_HOLDS_VALUE (args) && json_node_get_value_type (args) == G_TYPE_STRING
                               ? g_strdup (json_node_get_string (args)) : cs_json_to_string (args, FALSE);
          g_ptr_array_add (parts, g_strdup_printf ("%s: %s", action, s));
        }
    }
  g_ptr_array_add (parts, NULL);
  return g_strjoinv ("; ", (char **) parts->pdata);
}

static GtkWidget *
text_row (const char *title, const char *subtitle, gboolean unlimited)
{
  GtkWidget *row = adw_action_row_new ();
  g_autofree char *t = cs_markup (title);
  g_autofree char *s = cs_markup (subtitle);

  adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), t);
  adw_action_row_set_subtitle (ADW_ACTION_ROW (row), s);
  if (unlimited)
    adw_action_row_set_subtitle_lines (ADW_ACTION_ROW (row), 0);
  return row;
}

static void
rebuild_meta (Detail *d)
{
  JsonObject *ext = extension (d), *rel;
  GtkWidget *group;
  g_autofree char *group_title = NULL;
  g_autofree char *desc = NULL;
  JsonArray *provides, *conflicts;

  if (d->meta_group)
    adw_preferences_page_remove (ADW_PREFERENCES_PAGE (d->prefs), ADW_PREFERENCES_GROUP (d->meta_group));
  d->meta_group = NULL;
  if (!ext)
    return;
  rel = selected_release (d);
  group = adw_preferences_group_new ();
  group_title = cs_markup (S_("Details & Hooks"));
  adw_preferences_group_set_title (ADW_PREFERENCES_GROUP (group), group_title);
  desc = g_strdup (*cs_json_str (ext, "description", "") ? cs_json_str (ext, "description", "")
                                                          : cs_json_str (ext, "summary", ""));
  if (rel && *cs_json_str (rel, "description", "") && !g_str_equal (cs_json_str (rel, "description", ""), desc))
    {
      char *combined = *desc ? g_strdup_printf ("%s\n\n%s", desc, cs_json_str (rel, "description", ""))
                             : g_strdup (cs_json_str (rel, "description", ""));
      g_free (desc);
      desc = combined;
    }
  if (*desc)
    adw_preferences_group_add (ADW_PREFERENCES_GROUP (group), text_row (S_("Description"), desc, TRUE));
  if (rel)
    {
      g_auto(GStrv) versions = cs_json_strv (rel, "android_versions");
      g_auto(GStrv) archs = cs_json_strv (rel, "arch");
      g_autofree char *a = versions[0] ? g_strjoinv (", ", versions) : g_strdup (S_("All"));
      g_autofree char *b = archs[0] ? g_strjoinv (", ", archs) : g_strdup (S_("All"));
      g_autofree char *s = cs_fmt (S_("Android: {0}  ·  Architecture: {1}"), "0", a, "1", b, NULL);
      adw_preferences_group_add (ADW_PREFERENCES_GROUP (group), text_row (S_("Compatibility"), s, FALSE));
    }
  provides = cs_json_array (ext, "provides");
  conflicts = cs_json_array (ext, "conflicts");
  if ((provides && json_array_get_length (provides)) || (conflicts && json_array_get_length (conflicts)))
    {
      g_autoptr(GPtrArray) pieces = g_ptr_array_new_with_free_func (g_free);
      g_autofree char *joined = NULL;
      if (provides && json_array_get_length (provides))
        {
          g_auto(GStrv) list = cs_json_strv (ext, "provides");
          g_autofree char *l = g_strjoinv (", ", list);
          g_ptr_array_add (pieces, cs_fmt (S_("Provides: {0}"), "0", l, NULL));
        }
      if (conflicts && json_array_get_length (conflicts))
        {
          g_auto(GStrv) list = cs_json_strv (ext, "conflicts");
          g_autofree char *l = g_strjoinv (", ", list);
          g_ptr_array_add (pieces, cs_fmt (S_("Conflicts: {0}"), "0", l, NULL));
        }
      g_ptr_array_add (pieces, NULL);
      joined = g_strjoinv ("  ·  ", (char **) pieces->pdata);
      adw_preferences_group_add (ADW_PREFERENCES_GROUP (group), text_row (S_("Package Relations"), joined, FALSE));
    }
  if (rel)
    {
      JsonObject *hooks = cs_rel_hooks (rel);
      JsonObject *props = cs_json_object (hooks, "props");
      g_autoptr(GPtrArray) phases = cs_hooks_active_phases (hooks);
      if (props && json_object_get_size (props))
        {
          GtkWidget *exp = adw_expander_row_new ();
          g_autofree char *n = g_strdup_printf ("%u", json_object_get_size (props));
          g_autofree char *title = cs_fmt (S_("Cocoon Properties ({0})"), "0", n, NULL);
          g_autofree char *tm = cs_markup (title);
          g_autofree char *sm = cs_markup (S_("System properties applied automatically during installation"));
          JsonObjectIter iter;
          const char *key;
          JsonNode *value;
          adw_preferences_row_set_title (ADW_PREFERENCES_ROW (exp), tm);
          adw_expander_row_set_subtitle (ADW_EXPANDER_ROW (exp), sm);
          json_object_iter_init (&iter, props);
          while (json_object_iter_next (&iter, &key, &value))
            adw_expander_row_add_row (ADW_EXPANDER_ROW (exp), text_row (key, json_node_get_string (value), FALSE));
          adw_preferences_group_add (ADW_PREFERENCES_GROUP (group), exp);
        }
      if (phases->len)
        {
          GtkWidget *exp = adw_expander_row_new ();
          g_autofree char *list = NULL, *title = NULL, *tm = NULL, *sm = NULL;
          g_ptr_array_add (phases, NULL);
          list = g_strjoinv (", ", (char **) phases->pdata);
          title = cs_fmt (S_("Lifecycle Hooks ({0})"), "0", list, NULL);
          tm = cs_markup (title);
          sm = cs_markup (S_("Declarative pre/post operations executed with scoped privileges"));
          adw_preferences_row_set_title (ADW_PREFERENCES_ROW (exp), tm);
          adw_expander_row_set_subtitle (ADW_EXPANDER_ROW (exp), sm);
          for (int i = 0; cs_hook_phases[i]; i++)
            {
              JsonArray *steps = cs_json_array (hooks, cs_hook_phases[i]);
              GString *summary;
              if (!steps || !json_array_get_length (steps))
                continue;
              summary = g_string_new (NULL);
              for (guint j = 0; j < json_array_get_length (steps); j++)
                {
                  JsonNode *step = json_array_get_element (steps, j);
                  g_autofree char *line = JSON_NODE_HOLDS_OBJECT (step) ? describe_step (json_node_get_object (step))
                                                                        : cs_json_to_string (step, FALSE);
                  g_string_append_printf (summary, "%s%s", j ? "\n" : "", line);
                }
              adw_expander_row_add_row (ADW_EXPANDER_ROW (exp), text_row (cs_hook_phases[i], summary->str, TRUE));
              g_string_free (summary, TRUE);
            }
          adw_preferences_group_add (ADW_PREFERENCES_GROUP (group), exp);
        }
    }
  adw_preferences_page_add (ADW_PREFERENCES_PAGE (d->prefs), ADW_PREFERENCES_GROUP (group));
  d->meta_group = group;
}

static void
rebuild_all (Detail *d)
{
  rebuild_hero (d);
  rebuild_banners (d);
  rebuild_variant (d);
  rebuild_versions (d);
  rebuild_meta (d);
}

/* ---- Progress and logs ------------------------------------------------------------------------- */

static void
restore_operation_state (Detail *d)
{
  GPtrArray *logs = cs_ext_manager_logs (d->manager, d->ext_id);
  const char *active = cs_ext_manager_active (d->manager);
  const char *stage, *message;
  double fraction;

  if (logs && logs->len)
    {
      GString *text = g_string_new (NULL);
      for (guint i = 0; i < logs->len; i++)
        g_string_append_printf (text, "%s\n", (char *) logs->pdata[i]);
      gtk_text_buffer_set_text (d->log_buffer, text->str, -1);
      g_string_free (text, TRUE);
    }
  gtk_widget_set_visible (d->progress_group, (logs && logs->len) || g_strcmp0 (active, d->ext_id) == 0);
  if (cs_ext_manager_last_progress (d->manager, d->ext_id, &stage, &message, &fraction))
    {
      gtk_label_set_text (GTK_LABEL (d->progress_label), message);
      gtk_progress_bar_set_fraction (GTK_PROGRESS_BAR (d->progress_bar), fraction);
      gtk_expander_set_expanded (GTK_EXPANDER (d->log_expander), g_str_equal (stage, "failed"));
    }
}

static void
on_changed (G_GNUC_UNUSED CsExtManager *m, gpointer data)
{
  Detail *d = data;

  if (!d->selected_release)
    init_default_selection (d);
  rebuild_all (d);
}

static void
on_op_started (G_GNUC_UNUSED CsExtManager *m, const char *ext_id, G_GNUC_UNUSED const char *rel,
               G_GNUC_UNUSED const char *kind, gpointer data)
{
  Detail *d = data;

  if (g_strcmp0 (ext_id, d->ext_id) == 0)
    {
      g_ptr_array_set_size (d->notices, 0);
      gtk_text_buffer_set_text (d->log_buffer, "", -1);
      gtk_progress_bar_set_fraction (GTK_PROGRESS_BAR (d->progress_bar), 0);
      gtk_label_set_text (GTK_LABEL (d->progress_label), S_("Preparing..."));
      gtk_widget_set_visible (d->progress_group, TRUE);
    }
  rebuild_versions (d);
}

static void
on_op_progress (G_GNUC_UNUSED CsExtManager *m, const char *ext_id, G_GNUC_UNUSED const char *rel,
                G_GNUC_UNUSED const char *stage, const char *message, double fraction, gpointer data)
{
  Detail *d = data;

  if (g_strcmp0 (ext_id, d->ext_id) != 0)
    return;
  gtk_widget_set_visible (d->progress_group, TRUE);
  gtk_label_set_text (GTK_LABEL (d->progress_label), message);
  gtk_progress_bar_set_fraction (GTK_PROGRESS_BAR (d->progress_bar), fraction);
}

static void
on_op_log (G_GNUC_UNUSED CsExtManager *m, const char *ext_id, const char *line, gpointer data)
{
  Detail *d = data;
  GtkTextIter end;

  if (g_strcmp0 (ext_id, d->ext_id) != 0)
    return;
  gtk_text_buffer_get_end_iter (d->log_buffer, &end);
  gtk_text_buffer_insert (d->log_buffer, &end, line, -1);
  gtk_text_buffer_get_end_iter (d->log_buffer, &end);
  gtk_text_buffer_insert (d->log_buffer, &end, "\n", -1);
  gtk_text_view_scroll_mark_onscreen (GTK_TEXT_VIEW (d->log_view), gtk_text_buffer_get_insert (d->log_buffer));
}

static void
on_op_completed (G_GNUC_UNUSED CsExtManager *m, const char *ext_id, G_GNUC_UNUSED const char *rel,
                 const char *kind, const char *notices_json, gpointer data)
{
  Detail *d = data;

  if (g_strcmp0 (ext_id, d->ext_id) == 0)
    {
      g_autoptr(JsonParser) parser = json_parser_new ();
      gtk_progress_bar_set_fraction (GTK_PROGRESS_BAR (d->progress_bar), 1.0);
      gtk_label_set_text (GTK_LABEL (d->progress_label),
                          g_str_equal (kind, "uninstall") ? S_("Uninstallation completed") : S_("Installation completed"));
      g_ptr_array_set_size (d->notices, 0);
      if (json_parser_load_from_data (parser, notices_json, -1, NULL) &&
          JSON_NODE_HOLDS_ARRAY (json_parser_get_root (parser)))
        {
          JsonArray *a = json_node_get_array (json_parser_get_root (parser));
          for (guint i = 0; i < json_array_get_length (a); i++)
            g_ptr_array_add (d->notices, g_strdup (json_array_get_string_element (a, i)));
        }
    }
  rebuild_all (d);
}

static void
on_op_failed (G_GNUC_UNUSED CsExtManager *m, const char *ext_id, G_GNUC_UNUSED const char *rel,
              const char *error, gpointer data)
{
  Detail *d = data;

  if (g_strcmp0 (ext_id, d->ext_id) == 0)
    {
      g_autofree char *message = cs_fmt (S_("Operation failed: {0}"), "0", error, NULL);
      gtk_label_set_text (GTK_LABEL (d->progress_label), message);
      gtk_expander_set_expanded (GTK_EXPANDER (d->log_expander), TRUE);
    }
  rebuild_all (d);
}

static void
connect_manager (Detail *d)
{
  if (d->connected)
    return;
  d->connected = TRUE;
#define C(sig, cb) d->handlers = g_slist_prepend (d->handlers, GSIZE_TO_POINTER (g_signal_connect (d->manager, sig, G_CALLBACK (cb), d)))
  C ("catalog-updated", on_changed);
  C ("installed-changed", on_changed);
  C ("operation-started", on_op_started);
  C ("operation-progress", on_op_progress);
  C ("operation-log", on_op_log);
  C ("operation-completed", on_op_completed);
  C ("operation-failed", on_op_failed);
  C ("refresh-finished", on_refreshed_catalog);
#undef C
}

static void
on_hidden (G_GNUC_UNUSED AdwNavigationPage *page, gpointer data)
{
  disconnect_manager (data);
}

static void
on_showing (G_GNUC_UNUSED AdwNavigationPage *page, gpointer data)
{
  Detail *d = data;

  if (d->connected)
    return;
  connect_manager (d);
  restore_operation_state (d);
  rebuild_all (d);
}

/* ---- Installing ------------------------------------------------------------------------------- */

typedef struct {
  Detail *d;
  CsAlive *alive;
  CsPlan *plan;
  char *release_id;
} InstallCtx;

static void
install_ctx_free (InstallCtx *c)
{
  cs_alive_unref (c->alive);
  cs_plan_free (c->plan);
  g_free (c->release_id);
  g_free (c);
}

static void
install_finished (gboolean ok, const char *message, gpointer data)
{
  InstallCtx *c = data;

  if (!c->alive->dead)
    {
      c->d->install_pending = FALSE;
      if (!ok && message && !g_str_equal (message, "busy") && gtk_widget_get_mapped (c->d->page))
        {
          g_warning ("Install failed: %s", message);
          cs_message (c->d->page, S_("Installation Failed"), message);
        }
      rebuild_versions (c->d);
    }
  install_ctx_free (c);
}

static void
install_confirmed (gboolean confirmed, GPtrArray *restore, gpointer data)
{
  InstallCtx *c = data;

  if (!confirmed || c->alive->dead)
    {
      install_finished (TRUE, NULL, c);
      return;
    }
  cs_ext_manager_install (c->d->manager, c->plan, restore, install_finished, c);
}

static void
install_prepared (CsPlan *plan, const char *error, gpointer data)
{
  InstallCtx *c = data;
  Detail *d = c->d;
  JsonObject *rel;
  const char *name;
  const char *version;
  GString *body;
  g_autofree char *heading = NULL, *first = NULL;
  const char *confirm_label;
  g_auto(GStrv) units = NULL;
  JsonArray *syscalls;
  g_autoptr(GPtrArray) candidates = NULL;

  if (c->alive->dead || !gtk_widget_get_mapped (d->page))
    {
      cs_plan_free (plan);
      install_finished (TRUE, NULL, c);
      return;
    }
  if (!plan)
    {
      install_finished (FALSE, error, c);
      return;
    }
  c->plan = plan;
  rel = plan->release;
  name = cs_ext_name (plan->extension);
  version = cs_json_str (rel, "version", "");
  switch (plan->kind)
    {
    case CS_OP_INSTALL:
      heading = cs_fmt (S_("Install {0}"), "0", name, NULL);
      confirm_label = S_("Install");
      first = cs_fmt (S_("Install {0} version {1}?"), "0", name, "1", version, NULL);
      break;
    case CS_OP_UPGRADE:
      heading = cs_fmt (S_("Update {0}"), "0", name, NULL);
      confirm_label = S_("Update");
      first = cs_fmt (S_("Update {0} from {1} to {2}?"), "0", name,
                      "1", plan->existing ? cs_json_str (plan->existing, "version", "") : "", "2", version, NULL);
      break;
    case CS_OP_DOWNGRADE:
      heading = cs_fmt (S_("Downgrade {0}"), "0", name, NULL);
      confirm_label = S_("Downgrade");
      first = cs_fmt (S_("Downgrade {0} from {1} to {2}?"), "0", name,
                      "1", plan->existing ? cs_json_str (plan->existing, "version", "") : "", "2", version, NULL);
      break;
    case CS_OP_SWITCH_VARIANT:
      heading = g_strdup (S_("Switch Variant"));
      confirm_label = S_("Switch");
      first = cs_fmt (S_("Switch {0} to {1} ({2})?"), "0", name, "1", cs_rel_variant (rel) ? cs_rel_variant (rel) : "",
                      "2", version, NULL);
      break;
    case CS_OP_REINSTALL:
    case CS_OP_UNINSTALL:
    default:
      heading = cs_fmt (S_("Reinstall {0}"), "0", name, NULL);
      confirm_label = S_("Reinstall");
      first = cs_fmt (S_("Reinstall {0} version {1}?"), "0", name, "1", version, NULL);
      break;
    }
  body = g_string_new (first);
  if (plan->compat && !cs_compat_ok (plan->compat))
    {
      g_autofree char *messages = NULL;
      g_ptr_array_add (plan->compat->messages, NULL);
      messages = g_strjoinv ("\n", (char **) plan->compat->messages->pdata);
      g_ptr_array_remove_index (plan->compat->messages, plan->compat->messages->len - 1);
      g_string_append_printf (body, "\n\n⚠️ %s\n%s", S_("Compatibility warning:"), messages);
    }
  if (plan->conflicts->len)
    {
      g_string_append_printf (body, "\n\n⚠️ %s\n", S_("The following conflicting extension(s) will be uninstalled first:"));
      for (guint i = 0; i < plan->conflicts->len; i++)
        {
          CsConflict *conflict = plan->conflicts->pdata[i];
          g_string_append_printf (body, "%s%s (%s)", i ? ", " : "", conflict->display_name, conflict->installed_version);
        }
    }
  syscalls = cs_json_array (cs_rel_hooks (rel), "seccomp_allow");
  if (syscalls && json_array_get_length (syscalls))
    {
      g_auto(GStrv) list = cs_json_strv (cs_rel_hooks (rel), "seccomp_allow");
      g_autofree char *joined = g_strjoinv (", ", list);
      g_string_append_printf (body, "\n\n⚠️ %s\n%s",
        S_("This extension relaxes Cocoon's seccomp filter to allow additional system calls:"), joined);
    }
  {
    JsonObject *su = cs_json_object (cs_rel_hooks (rel), "systemd_user");
    g_auto(GStrv) link = cs_json_strv (su, "link");
    g_auto(GStrv) enable = cs_json_strv (su, "enable");
    if (link[0] || enable[0])
      {
        g_string_append_printf (body, "\n\n⚠️ %s",
          S_("This extension registers the systemd user units below. They can start automatically and run code on the host as your user."));
        for (int i = 0; link[i]; i++)
          g_string_append_printf (body, "\n%s", link[i]);
        for (int i = 0; enable[i]; i++)
          g_string_append_printf (body, "\n%s", enable[i]);
        units = g_strdupv (link[0] ? link : enable);
      }
  }
  candidates = cs_ext_manager_seccomp_candidates (d->manager, plan);
  cs_ext_confirm_operation (d->page, heading, body->str, confirm_label,
                            plan->conflicts->len > 0 || (units && units[0]), candidates, install_confirmed, c);
  g_string_free (body, TRUE);
}

static void
confirm_and_install (Detail *d, const char *release_id)
{
  InstallCtx *c;

  if (d->install_pending || cs_ext_manager_is_busy (d->manager))
    return;
  d->install_pending = TRUE;
  rebuild_versions (d);
  c = g_new0 (InstallCtx, 1);
  c->d = d;
  c->alive = cs_alive_ref (d->alive);
  c->release_id = g_strdup (release_id);
  cs_ext_manager_prepare_install (d->manager, d->ext_id, release_id, install_prepared, c);
}

void
cs_extension_detail_prompt_install (GtkWidget *page, const char *release_id)
{
  Detail *d = g_object_get_data (G_OBJECT (page), "cs-detail");
  JsonObject *ext, *rel;
  g_autoptr(CsCompat) compat = NULL;

  if (!d || !release_id)
    return;
  ext = extension (d);
  rel = ext ? cs_ext_release (ext, release_id) : NULL;
  if (!rel)
    return;
  g_free (d->selected_variant);
  d->selected_variant = g_strdup (cs_rel_variant (rel));
  g_free (d->selected_release);
  d->selected_release = g_strdup (release_id);
  rebuild_all (d);
  compat = cs_ext_manager_check (d->manager, rel);
  if (!*compat->helper_error)
    confirm_and_install (d, release_id);
}

GtkWidget *
cs_ext_detail_page_new (CsExtManager *manager, const char *extension_id)
{
  Detail *d = g_new0 (Detail, 1);
  JsonObject *ext = cs_ext_manager_extension (manager, extension_id);
  GtkWidget *toolbar = adw_toolbar_view_new ();
  AdwNavigationPage *page = adw_navigation_page_new (toolbar, ext ? cs_ext_name (ext) : extension_id);
  GtkWidget *hero_group = adw_preferences_group_new ();
  GtkWidget *progress_card = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);
  GtkWidget *log_scroll = gtk_scrolled_window_new ();
  g_autofree char *variant_title = cs_markup (S_("Variant"));

  d->manager = g_object_ref (manager);
  d->ext_id = g_strdup (extension_id);
  d->page = GTK_WIDGET (page);
  d->alive = cs_alive_new (GTK_WIDGET (page));
  d->notices = g_ptr_array_new_with_free_func (g_free);
  g_object_set_data_full (G_OBJECT (page), "cs-detail", d, detail_free);
  init_default_selection (d);

  adw_toolbar_view_add_top_bar (ADW_TOOLBAR_VIEW (toolbar), adw_header_bar_new ());
  d->prefs = adw_preferences_page_new ();
  gtk_widget_set_vexpand (d->prefs, TRUE);
  adw_toolbar_view_set_content (ADW_TOOLBAR_VIEW (toolbar), d->prefs);

  d->hero_holder = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  adw_preferences_group_add (ADW_PREFERENCES_GROUP (hero_group), d->hero_holder);
  adw_preferences_page_add (ADW_PREFERENCES_PAGE (d->prefs), ADW_PREFERENCES_GROUP (hero_group));

  d->banners_group = adw_preferences_group_new ();
  d->banners_box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);
  adw_preferences_group_add (ADW_PREFERENCES_GROUP (d->banners_group), d->banners_box);
  adw_preferences_page_add (ADW_PREFERENCES_PAGE (d->prefs), ADW_PREFERENCES_GROUP (d->banners_group));

  d->progress_group = adw_preferences_group_new ();
  gtk_widget_add_css_class (progress_card, "card");
  gtk_widget_add_css_class (progress_card, "ext-hero-card");
  d->progress_label = gtk_label_new ("");
  gtk_label_set_xalign (GTK_LABEL (d->progress_label), 0);
  gtk_label_set_wrap (GTK_LABEL (d->progress_label), TRUE);
  gtk_widget_add_css_class (d->progress_label, "heading");
  gtk_box_append (GTK_BOX (progress_card), d->progress_label);
  d->progress_bar = gtk_progress_bar_new ();
  gtk_box_append (GTK_BOX (progress_card), d->progress_bar);
  d->log_expander = gtk_expander_new (S_("Execution Logs"));
  gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (log_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_overlay_scrolling (GTK_SCROLLED_WINDOW (log_scroll), FALSE);
  gtk_scrolled_window_set_min_content_height (GTK_SCROLLED_WINDOW (log_scroll), 150);
  gtk_scrolled_window_set_max_content_height (GTK_SCROLLED_WINDOW (log_scroll), 260);
  d->log_buffer = gtk_text_buffer_new (NULL);
  d->log_view = gtk_text_view_new_with_buffer (d->log_buffer);
  g_object_unref (d->log_buffer);
  gtk_text_view_set_editable (GTK_TEXT_VIEW (d->log_view), FALSE);
  gtk_text_view_set_cursor_visible (GTK_TEXT_VIEW (d->log_view), FALSE);
  gtk_text_view_set_wrap_mode (GTK_TEXT_VIEW (d->log_view), GTK_WRAP_WORD_CHAR);
  gtk_widget_add_css_class (d->log_view, "ext-log-view");
  gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (log_scroll), d->log_view);
  gtk_expander_set_child (GTK_EXPANDER (d->log_expander), log_scroll);
  gtk_box_append (GTK_BOX (progress_card), d->log_expander);
  adw_preferences_group_add (ADW_PREFERENCES_GROUP (d->progress_group), progress_card);
  gtk_widget_set_visible (d->progress_group, FALSE);
  adw_preferences_page_add (ADW_PREFERENCES_PAGE (d->prefs), ADW_PREFERENCES_GROUP (d->progress_group));

  d->variant_group = adw_preferences_group_new ();
  adw_preferences_group_set_title (ADW_PREFERENCES_GROUP (d->variant_group), variant_title);
  adw_preferences_page_add (ADW_PREFERENCES_PAGE (d->prefs), ADW_PREFERENCES_GROUP (d->variant_group));
  d->versions_group = adw_preferences_group_new ();
  adw_preferences_page_add (ADW_PREFERENCES_PAGE (d->prefs), ADW_PREFERENCES_GROUP (d->versions_group));

  connect_manager (d);
  g_signal_connect (page, "hidden", G_CALLBACK (on_hidden), d);
  g_signal_connect (page, "showing", G_CALLBACK (on_showing), d);
  restore_operation_state (d);
  rebuild_all (d);
  return GTK_WIDGET (page);
}
