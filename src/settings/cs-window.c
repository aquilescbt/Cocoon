/* cs-window.c: Cocoon Settings, the dialog, the Home page and the
 * instance details page with its tabs
 *
 * Copyright 2027 aquilescbt
 * Ported to C from Waydroid Helper (https://github.com/ayasa520/waydroid-helper),
 * Copyright 2024 rikka (ayasa520) and contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "cocoon-config.h"
#include "cs-private.h"

#include <stdlib.h>

#include <glib/gstdio.h>
#include <unistd.h>

/* A view switcher in the header, or at the bottom when narrow */
static GtkWidget *
stack_toolbar (AdwViewStack **stack_out, GtkWidget **header_out)
{
  GtkWidget *toolbar = adw_toolbar_view_new ();
  GtkWidget *stack = adw_view_stack_new ();
  GtkWidget *header = adw_header_bar_new ();
  GtkWidget *switcher = adw_view_switcher_new ();
  GtkWidget *bottom = adw_view_switcher_bar_new ();

  adw_view_switcher_set_stack (ADW_VIEW_SWITCHER (switcher), ADW_VIEW_STACK (stack));
  adw_view_switcher_set_policy (ADW_VIEW_SWITCHER (switcher), ADW_VIEW_SWITCHER_POLICY_WIDE);
  adw_view_switcher_bar_set_stack (ADW_VIEW_SWITCHER_BAR (bottom), ADW_VIEW_STACK (stack));
  adw_header_bar_set_title_widget (ADW_HEADER_BAR (header), switcher);
  adw_toolbar_view_add_top_bar (ADW_TOOLBAR_VIEW (toolbar), header);
  adw_toolbar_view_add_bottom_bar (ADW_TOOLBAR_VIEW (toolbar), bottom);
  adw_toolbar_view_set_content (ADW_TOOLBAR_VIEW (toolbar), stack);
  g_object_set_data (G_OBJECT (toolbar), "cs-bottom", bottom);
  g_object_set_data (G_OBJECT (toolbar), "cs-header", header);
  *stack_out = ADW_VIEW_STACK (stack);
  if (header_out)
    *header_out = header;
  return toolbar;
}

/* ---- Home ------------------------------------------------------------------ */

typedef struct {
  CsModel *model;
  AdwNavigationView *nav;
  GtkWidget *status;
  GtkWidget *status_image;
  GtkWidget *menu_stack;
  GtkWidget *start, *stop, *upgrade, *install;
  gulong handler;
} Home;

static void
home_free (gpointer data)
{
  Home *home = data;
  g_clear_signal_handler (&home->handler, home->model);
  g_free (home);
}

static void
home_disable (Home *home)
{
  gtk_widget_set_sensitive (home->start, FALSE);
  gtk_widget_set_sensitive (home->stop, FALSE);
  gtk_widget_set_sensitive (home->install, FALSE);
  gtk_widget_set_sensitive (home->upgrade, FALSE);
}

static void
home_update (Home *home)
{
  AdwActionRow *row = ADW_ACTION_ROW (home->status);

  switch (cs_model_session (home->model))
    {
    case CS_SESSION_RUNNING:
      adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), S_("Connected"));
      adw_action_row_set_subtitle (row, S_("Cocoon session is running"));
      gtk_image_set_from_icon_name (GTK_IMAGE (home->status_image), "normal");
      gtk_widget_set_sensitive (home->start, FALSE);
      gtk_widget_set_sensitive (home->stop, TRUE);
      gtk_stack_set_visible_child_name (GTK_STACK (home->menu_stack), "initialized_menu");
      gtk_widget_set_sensitive (home->upgrade, TRUE);
      break;
    case CS_SESSION_STOPPED:
      adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), S_("Stopped"));
      adw_action_row_set_subtitle (row, S_("Cocoon session is stopped"));
      gtk_image_set_from_icon_name (GTK_IMAGE (home->status_image), "conflicting");
      gtk_widget_set_sensitive (home->start, TRUE);
      gtk_widget_set_sensitive (home->stop, FALSE);
      gtk_stack_set_visible_child_name (GTK_STACK (home->menu_stack), "initialized_menu");
      gtk_widget_set_sensitive (home->upgrade, TRUE);
      break;
    case CS_SESSION_UNINITIALIZED:
      adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), S_("Uninitialized"));
      adw_action_row_set_subtitle (row, S_("Cocoon is not initialized"));
      gtk_image_set_from_icon_name (GTK_IMAGE (home->status_image), "conflicting");
      gtk_stack_set_visible_child_name (GTK_STACK (home->menu_stack), "uninitialized_menu");
      gtk_widget_set_sensitive (home->install, TRUE);
      gtk_widget_set_sensitive (home->upgrade, FALSE);
      break;
    case CS_SESSION_LOADING:
    default:
      adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), S_("Loading"));
      adw_action_row_set_subtitle (row, "");
      gtk_image_set_from_icon_name (GTK_IMAGE (home->status_image), NULL);
      home_disable (home);
      break;
    }
}

static void
home_session_changed (G_GNUC_UNUSED GObject *model, G_GNUC_UNUSED GParamSpec *pspec, gpointer data)
{
  home_update (data);
}

static void
open_details (Home *home)
{
  AdwNavigationPage *page = adw_navigation_view_find_page (home->nav, "instance_detail");
  AdwNavigationPage *visible = adw_navigation_view_get_visible_page (home->nav);

  if (!page)
    {
      page = ADW_NAVIGATION_PAGE (cs_details_page_new (home->nav));
      adw_navigation_view_add (home->nav, page);
    }
  else if (visible == page)
    return;
  else
    cs_details_page_refresh_extensions (GTK_WIDGET (page));
  adw_navigation_view_push_by_tag (home->nav, "instance_detail");
}

static void
on_status_activated (G_GNUC_UNUSED AdwActionRow *row, gpointer data)
{
  open_details (data);
}

static void
on_details_clicked (G_GNUC_UNUSED GtkButton *button, gpointer data)
{
  open_details (data);
}

static void
popdown (GtkWidget *button)
{
  GtkWidget *popover = gtk_widget_get_ancestor (button, GTK_TYPE_POPOVER);
  if (popover)
    gtk_popover_popdown (GTK_POPOVER (popover));
}

static void
on_start (GtkButton *button, gpointer data)
{
  Home *home = data;

  popdown (GTK_WIDGET (button));
  g_info ("cocoonctl session start");
  home_disable (home);
  cs_model_start_session (home->model);
}

typedef struct {
  CsAlive *alive;
  Home *home;
} HomeCall;

static void
home_call_done (G_GNUC_UNUSED gboolean ok, G_GNUC_UNUSED const char *message, gpointer data)
{
  HomeCall *call = data;

  if (!call->alive->dead)
    home_update (call->home);
  cs_alive_unref (call->alive);
  g_free (call);
}

static HomeCall *
home_call (Home *home, GtkWidget *owner)
{
  HomeCall *call = g_new0 (HomeCall, 1);
  call->alive = cs_alive_ref (g_object_get_data (G_OBJECT (owner), "cs-alive"));
  call->home = home;
  return call;
}

static void
on_stop (GtkButton *button, gpointer data)
{
  Home *home = data;
  GtkWidget *page = g_object_get_data (G_OBJECT (button), "cs-page");

  popdown (GTK_WIDGET (button));
  g_info ("cocoonctl session stop");
  home_disable (home);
  cs_model_stop_session (home->model, FALSE, home_call_done, home_call (home, page));
}

static void
on_upgrade (GtkButton *button, gpointer data)
{
  Home *home = data;
  GtkWidget *page = g_object_get_data (G_OBJECT (button), "cs-page");

  popdown (GTK_WIDGET (button));
  g_info ("pkexec waydroid-cli upgrade -o");
  home_disable (home);
  cs_model_upgrade (home->model, home_call_done, home_call (home, page));
}

static void
on_install (GtkButton *button, G_GNUC_UNUSED gpointer data)
{
  GtkWidget *dialog = gtk_widget_get_ancestor (GTK_WIDGET (button), ADW_TYPE_DIALOG);

  /* Android is installed by the Cocoon window, on its first page */
  popdown (GTK_WIDGET (button));
  g_info ("opening Cocoon to install Android");
  if (dialog)
    adw_dialog_close (ADW_DIALOG (dialog));
}

static GtkWidget *
menu_item (const char *label, GCallback cb, Home *home, GtkWidget *page)
{
  GtkWidget *button = gtk_button_new ();
  GtkWidget *text = gtk_label_new (label);

  gtk_label_set_xalign (GTK_LABEL (text), 0);
  gtk_button_set_child (GTK_BUTTON (button), text);
  gtk_widget_add_css_class (button, "flat");
  gtk_widget_add_css_class (button, "cs-menu-item");
  gtk_widget_set_sensitive (button, FALSE);
  g_object_set_data (G_OBJECT (button), "cs-page", page);
  g_signal_connect (button, "clicked", cb, home);
  return button;
}

GtkWidget *
cs_home_page_new (AdwNavigationView *nav)
{
  Home *home = g_new0 (Home, 1);
  GtkWidget *page = adw_preferences_page_new ();
  GtkWidget *group = adw_preferences_group_new ();
  GtkWidget *suffix = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *power = gtk_menu_button_new ();
  GtkWidget *details = gtk_button_new_from_icon_name ("go-next-symbolic");
  GtkWidget *popover = gtk_popover_new ();
  GtkWidget *initialized = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  GtkWidget *uninitialized = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);

  home->model = cs_model_get_default ();
  home->nav = nav;
  g_object_set_data_full (G_OBJECT (page), "cs-home", home, home_free);
  g_object_set_data (G_OBJECT (page), "cs-alive", cs_alive_new (page));

  adw_preferences_group_set_title (ADW_PREFERENCES_GROUP (group), "Cocoon");
  home->status = adw_action_row_new ();
  gtk_list_box_row_set_activatable (GTK_LIST_BOX_ROW (home->status), TRUE);
  g_signal_connect (home->status, "activated", G_CALLBACK (on_status_activated), home);
  home->status_image = gtk_image_new ();
  adw_action_row_add_prefix (ADW_ACTION_ROW (home->status), home->status_image);

  gtk_widget_set_halign (power, GTK_ALIGN_END);
  gtk_widget_set_valign (power, GTK_ALIGN_CENTER);
  gtk_menu_button_set_always_show_arrow (GTK_MENU_BUTTON (power), TRUE);
  gtk_menu_button_set_icon_name (GTK_MENU_BUTTON (power), "system-shutdown-symbolic");
  gtk_widget_add_css_class (power, "flat");
  gtk_widget_add_css_class (popover, "menu");
  gtk_menu_button_set_popover (GTK_MENU_BUTTON (power), popover);
  gtk_box_append (GTK_BOX (suffix), power);

  gtk_widget_set_halign (details, GTK_ALIGN_END);
  gtk_widget_set_valign (details, GTK_ALIGN_CENTER);
  gtk_widget_set_tooltip_text (details, S_("Details"));
  gtk_widget_add_css_class (details, "flat");
  g_signal_connect (details, "clicked", G_CALLBACK (on_details_clicked), home);
  gtk_box_append (GTK_BOX (suffix), details);
  adw_action_row_add_suffix (ADW_ACTION_ROW (home->status), suffix);

  home->start = menu_item (S_("Start"), G_CALLBACK (on_start), home, page);
  home->stop = menu_item (S_("Stop"), G_CALLBACK (on_stop), home, page);
  home->upgrade = menu_item (S_("Restart(Update configs)"), G_CALLBACK (on_upgrade), home, page);
  home->install = menu_item (S_("Install Cocoon"), G_CALLBACK (on_install), home, page);
  gtk_box_append (GTK_BOX (initialized), home->start);
  gtk_box_append (GTK_BOX (initialized), home->stop);
  gtk_box_append (GTK_BOX (initialized), home->upgrade);
  gtk_box_append (GTK_BOX (uninitialized), home->install);
  home->menu_stack = gtk_stack_new ();
  gtk_stack_set_vhomogeneous (GTK_STACK (home->menu_stack), FALSE);
  gtk_stack_add_named (GTK_STACK (home->menu_stack), initialized, "initialized_menu");
  gtk_stack_add_named (GTK_STACK (home->menu_stack), uninitialized, "uninitialized_menu");
  gtk_popover_set_child (GTK_POPOVER (popover), home->menu_stack);

  adw_preferences_group_add (ADW_PREFERENCES_GROUP (group), home->status);
  adw_preferences_page_add (ADW_PREFERENCES_PAGE (page), ADW_PREFERENCES_GROUP (group));

  home->handler = g_signal_connect (home->model, "notify::session", G_CALLBACK (home_session_changed), home);
  home_update (home);
  return page;
}

/* ---- Instance details -------------------------------------------------------- */

typedef struct {
  AdwNavigationView *nav;
  AdwViewStack *stack;
  GtkWidget *tabs[3]; /* System, Extensions, Scripts holders */
  GtkWidget *extensions;
  GtkWidget *refresh, *refresh_stack;
  gboolean created;
  gulong refreshing_handler;
  guint preload_id;
} Details;

static void
details_free (gpointer data)
{
  Details *d = data;
  g_clear_handle_id (&d->preload_id, g_source_remove);
  if (d->extensions)
    {
      GObject *manager = G_OBJECT (cs_extensions_page_manager (d->extensions));
      if (manager)
        g_clear_signal_handler (&d->refreshing_handler, manager);
      g_object_unref (d->extensions);
    }
  g_free (d);
}

static void
sync_refresh_button (GObject *manager, G_GNUC_UNUSED GParamSpec *pspec, gpointer data)
{
  Details *d = data;
  gboolean refreshing = FALSE;

  g_object_get (manager, "refreshing", &refreshing, NULL);
  gtk_widget_set_sensitive (d->refresh, !refreshing);
  gtk_stack_set_visible_child_name (GTK_STACK (d->refresh_stack), refreshing ? "spin" : "icon");
}

static void
details_create_pages (Details *d)
{
  GObject *manager;

  if (d->created)
    return;
  d->created = TRUE;
  d->extensions = g_object_ref_sink (cs_extensions_page_new (d->nav));
  manager = G_OBJECT (cs_extensions_page_manager (d->extensions));
  d->refreshing_handler = g_signal_connect (manager, "notify::refreshing",
                                            G_CALLBACK (sync_refresh_button), d);
  sync_refresh_button (manager, NULL, d);
  adw_bin_set_child (ADW_BIN (d->tabs[0]), cs_system_tab_new (d->extensions));
  adw_bin_set_child (ADW_BIN (d->tabs[1]), d->extensions);
  adw_bin_set_child (ADW_BIN (d->tabs[2]), cs_scripts_tab_new ());
}

static gboolean
details_preload (gpointer data)
{
  Details *d = data;
  d->preload_id = 0;
  details_create_pages (d);
  return G_SOURCE_REMOVE;
}

static void
details_tab_changed (AdwViewStack *stack, G_GNUC_UNUSED GParamSpec *pspec, gpointer data)
{
  Details *d = data;
  const char *name = adw_view_stack_get_visible_child_name (stack);

  if (name && !g_str_equal (name, "details"))
    details_create_pages (d);
  gtk_widget_set_visible (d->refresh, g_strcmp0 (name, "extensions") == 0);
}

static void
on_refresh_extensions (G_GNUC_UNUSED GtkButton *button, gpointer data)
{
  Details *d = data;
  if (d->extensions)
    cs_extensions_page_refresh (d->extensions);
}

void
cs_details_page_refresh_extensions (GtkWidget *page)
{
  Details *d = g_object_get_data (G_OBJECT (page), "cs-details");
  if (d && d->extensions)
    cs_extensions_page_refresh (d->extensions);
}

static void
details_mapped (G_GNUC_UNUSED GtkWidget *widget, gpointer data)
{
  Details *d = data;
  if (!d->created && !d->preload_id)
    d->preload_id = g_timeout_add (200, details_preload, d);
}

GtkWidget *
cs_details_page_new (AdwNavigationView *nav)
{
  Details *d = g_new0 (Details, 1);
  GtkWidget *header;
  GtkWidget *toolbar = stack_toolbar (&d->stack, &header);
  AdwNavigationPage *page = adw_navigation_page_new (toolbar, S_("Instance Details"));
  static const struct { const char *name, *title, *icon, *loading; } tabs[] = {
    { "settings", NS_("System"), "system-symbolic", NS_("Loading Settings...") },
    { "extensions", NS_("Extensions"), "addon-symbolic", NS_("Loading Extensions...") },
    { "scripts", NS_("Scripts"), "utilities-terminal-symbolic", NS_("Loading Scripts...") },
  };

  d->nav = nav;
  adw_navigation_page_set_tag (page, "instance_detail");
  g_object_set_data_full (G_OBJECT (page), "cs-details", d, details_free);

  adw_view_stack_page_set_icon_name (
    adw_view_stack_add_titled (d->stack, cs_details_tab_new (), "details", S_("Details")),
    "info-symbolic");
  for (guint i = 0; i < G_N_ELEMENTS (tabs); i++)
    {
      GtkWidget *placeholder = gtk_box_new (GTK_ORIENTATION_VERTICAL, 12);
      gtk_widget_set_valign (placeholder, GTK_ALIGN_CENTER);
      gtk_widget_set_halign (placeholder, GTK_ALIGN_CENTER);
      gtk_box_append (GTK_BOX (placeholder), cs_spinner (0));
      gtk_box_append (GTK_BOX (placeholder), gtk_label_new (S_(tabs[i].loading)));
      d->tabs[i] = adw_bin_new ();
      adw_bin_set_child (ADW_BIN (d->tabs[i]), placeholder);
      adw_view_stack_page_set_icon_name (
        adw_view_stack_add_titled (d->stack, d->tabs[i], tabs[i].name, S_(tabs[i].title)),
        tabs[i].icon);
    }

  d->refresh_stack = gtk_stack_new ();
  gtk_stack_set_transition_type (GTK_STACK (d->refresh_stack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
  gtk_stack_add_named (GTK_STACK (d->refresh_stack), gtk_image_new_from_icon_name ("view-refresh-symbolic"), "icon");
  gtk_stack_add_named (GTK_STACK (d->refresh_stack), cs_spinner (16), "spin");
  d->refresh = gtk_button_new ();
  gtk_button_set_child (GTK_BUTTON (d->refresh), d->refresh_stack);
  gtk_widget_set_visible (d->refresh, FALSE);
  gtk_widget_set_tooltip_text (d->refresh, S_("Click to refresh extension list"));
  gtk_widget_add_css_class (d->refresh, "image-button");
  g_signal_connect (d->refresh, "clicked", G_CALLBACK (on_refresh_extensions), d);
  adw_header_bar_pack_start (ADW_HEADER_BAR (header), d->refresh);

  g_signal_connect (d->stack, "notify::visible-child", G_CALLBACK (details_tab_changed), d);
  g_signal_connect (page, "map", G_CALLBACK (details_mapped), d);
  return GTK_WIDGET (page);
}

GtkWidget *
cs_extensions_page_for_details (GtkWidget *page)
{
  Details *d = g_object_get_data (G_OBJECT (page), "cs-details");
  if (!d)
    return NULL;
  details_create_pages (d);
  adw_view_stack_set_visible_child_name (d->stack, "extensions");
  return d->extensions;
}

/* ---- The dialog ------------------------------------------------------------- */

static void
install_breakpoint (AdwDialog *dialog, GtkWidget *toolbar)
{
  AdwBreakpoint *bp = adw_breakpoint_new (
    adw_breakpoint_condition_new_length (ADW_BREAKPOINT_CONDITION_MAX_WIDTH, 550, ADW_LENGTH_UNIT_PX));
  GValue empty = G_VALUE_INIT;
  GValue yes = G_VALUE_INIT;

  g_value_init (&empty, G_TYPE_OBJECT);
  g_value_init (&yes, G_TYPE_BOOLEAN);
  g_value_set_boolean (&yes, TRUE);
  adw_breakpoint_add_setter (bp, g_object_get_data (G_OBJECT (toolbar), "cs-bottom"), "reveal", &yes);
  adw_breakpoint_add_setter (bp, g_object_get_data (G_OBJECT (toolbar), "cs-header"), "title-widget", &empty);
  adw_dialog_add_breakpoint (dialog, bp);
}

static void
on_nav_pushed (AdwNavigationView *nav, G_GNUC_UNUSED gpointer data)
{
  AdwNavigationPage *page = adw_navigation_view_get_visible_page (nav);
  AdwDialog *dialog = ADW_DIALOG (gtk_widget_get_ancestor (GTK_WIDGET (nav), ADW_TYPE_DIALOG));
  GtkWidget *toolbar = page ? adw_navigation_page_get_child (page) : NULL;

  /* every page with a view switcher folds it to the bottom when narrow */
  if (dialog && toolbar && g_object_get_data (G_OBJECT (toolbar), "cs-bottom") &&
      !g_object_get_data (G_OBJECT (toolbar), "cs-breakpoint"))
    {
      g_object_set_data (G_OBJECT (toolbar), "cs-breakpoint", GINT_TO_POINTER (1));
      install_breakpoint (dialog, toolbar);
    }
}

#ifdef CS_TEST_HOOKS
/* Test hooks, only in debug builds.
 * COCOON_SETTINGS_OPEN=details[/settings|/extensions[/<id>]|/scripts] opens
 * that page. COCOON_SETTINGS_CLICK="a|b|..." then presses, 1.5 s apart, the
 * button, menu button or activatable row whose label, tooltip, icon name or
 * title is each text; "row title>text" looks only inside that row, "~" just
 * waits and "=placeholder=text" types text into the entry with that
 * placeholder. */
typedef struct {
  AdwNavigationView *nav;
  char *path;
  char **clicks;
  guint next;
} OpenPath;

static gboolean
text_is (const char *a, const char *b)
{
  return a && b && g_str_equal (a, b);
}

static gboolean
has_label (GtkWidget *w, const char *text, int depth)
{
  for (GtkWidget *c = gtk_widget_get_first_child (w); c; c = gtk_widget_get_next_sibling (c))
    if ((GTK_IS_LABEL (c) && text_is (gtk_label_get_text (GTK_LABEL (c)), text))
        || (depth > 0 && !GTK_IS_BUTTON (c) && has_label (c, text, depth - 1)))
      return TRUE;
  return FALSE;
}

static gboolean
widget_has_text (GtkWidget *w, const char *text)
{
  if (GTK_IS_LIST_BOX_ROW (w) && !ADW_IS_PREFERENCES_ROW (w) && has_label (w, text, 4))
    return TRUE;
  if (text_is (gtk_widget_get_tooltip_text (w), text))
    return TRUE;
  if (GTK_IS_BUTTON (w) && text_is (gtk_button_get_label (GTK_BUTTON (w)), text))
    return TRUE;
  if (GTK_IS_MENU_BUTTON (w) && text_is (gtk_menu_button_get_label (GTK_MENU_BUTTON (w)), text))
    return TRUE;
  if (ADW_IS_PREFERENCES_ROW (w) && text_is (adw_preferences_row_get_title (ADW_PREFERENCES_ROW (w)), text))
    return TRUE;
  if (GTK_IS_BUTTON (w) && text_is (gtk_button_get_icon_name (GTK_BUTTON (w)), text))
    return TRUE;
  if (GTK_IS_MENU_BUTTON (w) && text_is (gtk_menu_button_get_icon_name (GTK_MENU_BUTTON (w)), text))
    return TRUE;
  if (GTK_IS_BUTTON (w) || GTK_IS_MENU_BUTTON (w))
    for (GtkWidget *c = gtk_widget_get_first_child (w); c; c = gtk_widget_get_next_sibling (c))
      {
        if (GTK_IS_LABEL (c) && text_is (gtk_label_get_text (GTK_LABEL (c)), text))
          return TRUE;
        if (ADW_IS_BUTTON_CONTENT (c) && text_is (adw_button_content_get_label (ADW_BUTTON_CONTENT (c)), text))
          return TRUE;
        for (GtkWidget *g = gtk_widget_get_first_child (c); g; g = gtk_widget_get_next_sibling (g))
          if (GTK_IS_LABEL (g) && text_is (gtk_label_get_text (GTK_LABEL (g)), text))
            return TRUE;
      }
  return FALSE;
}

static gboolean in_closed_popovers;

static GtkWidget *
find_widget (GtkWidget *w, const char *text, gboolean rows)
{
  if (GTK_IS_POPOVER (w) && !gtk_widget_get_mapped (w))
    {
      if (!in_closed_popovers)
        return NULL;
    }
  else if (!gtk_widget_get_visible (w) || !gtk_widget_get_child_visible (w))
    return NULL;
  if ((GTK_IS_BUTTON (w) || GTK_IS_MENU_BUTTON (w)
       || (rows && GTK_IS_LIST_BOX_ROW (w) && gtk_list_box_row_get_activatable (GTK_LIST_BOX_ROW (w))))
      && gtk_widget_is_sensitive (w) && widget_has_text (w, text))
    return w;
  if (rows && ADW_IS_PREFERENCES_ROW (w) && widget_has_text (w, text))
    return w;
  for (GtkWidget *c = gtk_widget_get_last_child (w); c; c = gtk_widget_get_prev_sibling (c))
    {
      GtkWidget *found = find_widget (c, text, rows);
      if (found)
        return found;
    }
  return NULL;
}

static GtkWidget *
find_entry (GtkWidget *w, const char *placeholder)
{
  if (!gtk_widget_get_visible (w))
    return NULL;
  if (GTK_IS_ENTRY (w) && text_is (gtk_entry_get_placeholder_text (GTK_ENTRY (w)), placeholder))
    return w;
  for (GtkWidget *c = gtk_widget_get_last_child (w); c; c = gtk_widget_get_prev_sibling (c))
    {
      GtkWidget *found = find_entry (c, placeholder);
      if (found)
        return found;
    }
  return NULL;
}

static gboolean
press_next (gpointer data)
{
  OpenPath *o = data;
  const char *target = o->clicks[o->next++];
  g_auto(GStrv) parts = g_strsplit (target, ">", 2);
  GtkWidget *root = GTK_WIDGET (gtk_widget_get_root (GTK_WIDGET (o->nav)));
  GtkWidget *w = NULL;

  if (g_str_equal (target, "~"))
    root = NULL; /* "~" only waits */
  else if (target[0] == '=' && root)
    {
      /* "=placeholder=text" types text into that entry */
      g_auto(GStrv) e = g_strsplit (target + 1, "=", 2);
      w = e[1] ? find_entry (root, e[0]) : NULL;
      if (w)
        gtk_editable_set_text (GTK_EDITABLE (w), e[1]);
      else
        g_warning ("test click: no entry matches \"%s\"", target);
      root = NULL;
      w = NULL;
    }
  else if (root && parts[1])
    {
      GtkWidget *row = find_widget (root, parts[0], TRUE);
      w = row ? find_widget (row, parts[1], FALSE) : NULL;
    }
  else if (root)
    {
      w = find_widget (root, parts[0], FALSE);
      if (!w)
        w = find_widget (root, parts[0], TRUE);
      /* A headless compositor may refuse to show a popover with no input
       * behind it, so its items are looked for even when it is closed */
      in_closed_popovers = TRUE;
      if (!w)
        w = find_widget (root, parts[0], FALSE);
      in_closed_popovers = FALSE;
    }

  if (!w)
    {
      if (root)
        g_warning ("test click: nothing matches \"%s\"", target);
    }
  else if (GTK_IS_MENU_BUTTON (w))
    gtk_menu_button_popup (GTK_MENU_BUTTON (w));
  else if (GTK_IS_LIST_BOX_ROW (w))
    g_signal_emit_by_name (w, "activate");
  else if (GTK_IS_BUTTON (w))
    g_signal_emit_by_name (w, "clicked");
  else
    gtk_widget_activate (w);
  if (w)
    g_message ("test click: %s", target);

  if (o->clicks[o->next])
    return G_SOURCE_CONTINUE;
  g_object_unref (o->nav);
  g_free (o->path);
  g_strfreev (o->clicks);
  g_free (o);
  return G_SOURCE_REMOVE;
}

static gboolean
open_path (gpointer data)
{
  OpenPath *o = data;
  g_auto(GStrv) parts = g_strsplit (o->path ? o->path : "", "/", 3);

  if (parts[0] && g_str_equal (parts[0], "details"))
    {
      AdwNavigationPage *page = adw_navigation_view_find_page (o->nav, "instance_detail");
      if (!page)
        {
          page = ADW_NAVIGATION_PAGE (cs_details_page_new (o->nav));
          adw_navigation_view_add (o->nav, page);
        }
      adw_navigation_view_push_by_tag (o->nav, "instance_detail");
      if (parts[1])
        {
          Details *d = g_object_get_data (G_OBJECT (page), "cs-details");
          details_create_pages (d);
          adw_view_stack_set_visible_child_name (d->stack, parts[1]);
          if (parts[2] && g_str_equal (parts[1], "extensions"))
            cs_extensions_page_open_detail (d->extensions, parts[2]);
        }
    }
  if (o->clicks && o->clicks[0])
    {
      g_timeout_add (1500, press_next, o);
      return G_SOURCE_REMOVE;
    }
  g_object_unref (o->nav);
  g_free (o->path);
  g_strfreev (o->clicks);
  g_free (o);
  return G_SOURCE_REMOVE;
}

static void
on_test_map (GtkWidget *dialog, gpointer data)
{
  gint64 created = GPOINTER_TO_SIZE (g_object_get_data (G_OBJECT (dialog), "cs-created"));
  g_message ("test timing: settings shown %.1f ms after the dialog was created",
             (g_get_monotonic_time () - created) / 1000.0);
}

static void
setup_test_hooks (AdwDialog *dialog, AdwNavigationView *nav)
{
  const char *path = g_getenv ("COCOON_SETTINGS_OPEN");
  const char *clicks = g_getenv ("COCOON_SETTINGS_CLICK");
  const char *delay = g_getenv ("COCOON_SETTINGS_DELAY");
  OpenPath *o;

  g_object_set_data (G_OBJECT (dialog), "cs-created", GSIZE_TO_POINTER (g_get_monotonic_time ()));
  g_signal_connect (dialog, "map", G_CALLBACK (on_test_map), NULL);
  if (clicks && !*clicks)
    clicks = NULL;
  if (!path && !clicks)
    return;
  o = g_new0 (OpenPath, 1);
  o->nav = g_object_ref (nav);
  o->path = g_strdup (path);
  o->clicks = clicks ? g_strsplit (clicks, "|", -1) : NULL;
  g_timeout_add (delay ? atoi (delay) : 500, open_path, o);
}
#endif

GtkWidget *
cs_settings_dialog_new (void)
{
  AdwDialog *dialog = adw_dialog_new ();
  AdwNavigationView *nav = ADW_NAVIGATION_VIEW (adw_navigation_view_new ());
  GtkWidget *overlay = adw_toast_overlay_new ();
  AdwViewStack *stack;
  GtkWidget *toolbar = stack_toolbar (&stack, NULL);
  AdwNavigationPage *first = adw_navigation_page_new (toolbar, S_("Cocoon Settings"));

  cs_load_css ();
  cs_model_get_default ();
  adw_dialog_set_title (dialog, S_("Cocoon Settings"));
  adw_dialog_set_content_width (dialog, 980);
  adw_dialog_set_content_height (dialog, 640);
  gtk_widget_set_size_request (GTK_WIDGET (dialog), 360, 400);

  adw_view_stack_page_set_icon_name (
    adw_view_stack_add_titled (stack, cs_home_page_new (nav), "page01", S_("Home")),
    "home-symbolic");
  adw_navigation_view_add (nav, first);
  adw_toast_overlay_set_child (ADW_TOAST_OVERLAY (overlay), GTK_WIDGET (nav));
  adw_dialog_set_child (dialog, overlay);
  install_breakpoint (dialog, toolbar);
  g_object_set_data (G_OBJECT (toolbar), "cs-breakpoint", GINT_TO_POINTER (1));
  g_signal_connect (nav, "pushed", G_CALLBACK (on_nav_pushed), NULL);
#ifdef CS_TEST_HOOKS
  setup_test_hooks (dialog, nav);
#endif
  return GTK_WIDGET (dialog);
}
