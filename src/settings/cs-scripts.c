/* cs-scripts.c: Cocoon Settings, the Scripts tab and its terminal
 *
 * Copyright 2027 aquilescbt
 * Ported to C from Waydroid Helper (https://github.com/ayasa520/waydroid-helper),
 * Copyright 2024 rikka (ayasa520) and contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "cs-private.h"

#include <glib/gstdio.h>
#include <unistd.h>

#include <vte/vte.h>

typedef struct {
  char *dir;
  char *name;
  char *description;
  char *command;
  char *entry_file;
  char *author;
  char *entry_path;
} Script;

static void
script_free (gpointer data)
{
  Script *sc = data;
  g_free (sc->dir);
  g_free (sc->name);
  g_free (sc->description);
  g_free (sc->command);
  g_free (sc->entry_file);
  g_free (sc->author);
  g_free (sc->entry_path);
  g_free (sc);
}

static char *
scripts_dir (void)
{
  return g_build_filename (CS_DATA_DIR, "scripts", NULL);
}

static GPtrArray *
load_scripts (void)
{
  g_autofree char *root = scripts_dir ();
  g_autoptr(GDir) dir = g_dir_open (root, 0, NULL);
  GPtrArray *scripts = g_ptr_array_new_with_free_func (script_free);
  g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func (g_free);
  const char *name;

  if (!dir)
    {
      g_info ("Script directory does not exist: %s", root);
      return scripts;
    }
  while ((name = g_dir_read_name (dir)))
    g_ptr_array_add (names, g_strdup (name));
  g_ptr_array_sort_values (names, (GCompareFunc) g_strcmp0);
  for (guint i = 0; i < names->len; i++)
    {
      g_autofree char *folder = g_build_filename (root, names->pdata[i], NULL);
      g_autofree char *config = g_build_filename (folder, "script.json", NULL);
      g_autoptr(GError) error = NULL;
      g_autoptr(JsonNode) node = NULL;
      JsonObject *obj;
      Script *sc;

      if (!g_file_test (folder, G_FILE_TEST_IS_DIR))
        continue;
      if (!g_file_test (config, G_FILE_TEST_EXISTS))
        {
          g_warning ("Script %s missing script.json", (char *) names->pdata[i]);
          continue;
        }
      node = cs_json_parse_file (config, &error);
      if (!node || !JSON_NODE_HOLDS_OBJECT (node))
        {
          g_warning ("Invalid JSON in %s: %s", config, error ? error->message : "");
          continue;
        }
      obj = json_node_get_object (node);
      sc = g_new0 (Script, 1);
      sc->dir = g_strdup (folder);
      sc->name = g_strdup (cs_json_str (obj, "name", names->pdata[i]));
      sc->description = g_strdup (cs_json_str (obj, "description", ""));
      sc->command = g_strdup (cs_json_str (obj, "command", ""));
      sc->entry_file = g_strdup (cs_json_str (obj, "entry_file", "run.sh"));
      sc->author = g_strdup (cs_json_str (obj, "author", ""));
      sc->entry_path = g_build_filename (folder, sc->entry_file, NULL);
      if (!g_file_test (sc->entry_path, G_FILE_TEST_IS_REGULAR))
        {
          g_warning ("Invalid script: %s", (char *) names->pdata[i]);
          script_free (sc);
          continue;
        }
      g_ptr_array_add (scripts, sc);
    }
  return scripts;
}

/* ---- Terminal -------------------------------------------------------------- */

typedef struct {
  AdwDialog *dialog;
  VteTerminal *terminal;
  char *name;
  gboolean running;
  gulong dark_handler;
} Term;

static void
term_free (gpointer data)
{
  Term *t = data;
  g_clear_signal_handler (&t->dark_handler, adw_style_manager_get_default ());
  g_free (t->name);
  g_free (t);
}

static void
term_colors (Term *t)
{
  gboolean dark = adw_style_manager_get_dark (adw_style_manager_get_default ());
  GdkRGBA fg = { dark, dark, dark, 1 }, bg = { !dark, !dark, !dark, 1 };

  vte_terminal_set_colors (t->terminal, &fg, &bg, NULL, 0);
}

static void
on_dark (G_GNUC_UNUSED GObject *o, G_GNUC_UNUSED GParamSpec *p, gpointer data)
{
  term_colors (data);
}

static void
on_child_exited (G_GNUC_UNUSED VteTerminal *terminal, int status, gpointer data)
{
  Term *t = data;
  t->running = FALSE;
  g_debug ("Child process exited with status: %d", status);
}

static gboolean
on_copy (GtkWidget *widget, G_GNUC_UNUSED GVariant *args, G_GNUC_UNUSED gpointer data)
{
  VteTerminal *terminal = VTE_TERMINAL (widget);
  if (!vte_terminal_get_has_selection (terminal))
    return FALSE;
  vte_terminal_copy_clipboard_format (terminal, VTE_FORMAT_TEXT);
  return TRUE;
}

static gboolean
on_paste (GtkWidget *widget, G_GNUC_UNUSED GVariant *args, G_GNUC_UNUSED gpointer data)
{
  vte_terminal_paste_clipboard (VTE_TERMINAL (widget));
  return TRUE;
}

static gboolean
force_close_later (gpointer data)
{
  adw_dialog_force_close (data);
  g_object_unref (data);
  return G_SOURCE_REMOVE;
}

static void
on_confirm_close (AdwAlertDialog *alert, GAsyncResult *res, gpointer data)
{
  Term *t = data;
  const char *response = adw_alert_dialog_choose_finish (alert, res);

  if (g_str_equal (response, "ok"))
    {
      g_info ("User confirmed to close terminal with running script: %s", t->name);
      if (t->running)
        vte_terminal_feed_child (t->terminal, "\x03", 1);
      g_timeout_add (100, force_close_later, g_object_ref (t->dialog));
    }
  g_object_unref (t->dialog);
}

static void
on_close_attempt (AdwDialog *dialog, gpointer data)
{
  Term *t = data;
  g_autofree char *body = NULL;
  AdwAlertDialog *alert;

  if (!t->running)
    {
      adw_dialog_force_close (dialog);
      return;
    }
  body = cs_fmt (S_("Script '{script_name}' is still running.\nForce closing will terminate the running script.\n\nAre you sure you want to close?"),
                 "script_name", t->name, NULL);
  alert = cs_alert_new (S_("Confirm Close"), body);
  adw_alert_dialog_add_response (alert, "cancel", S_("Cancel"));
  adw_alert_dialog_add_response (alert, "ok", S_("OK"));
  adw_alert_dialog_set_response_appearance (alert, "ok", ADW_RESPONSE_DESTRUCTIVE);
  adw_alert_dialog_set_default_response (alert, "cancel");
  adw_alert_dialog_set_close_response (alert, "cancel");
  g_object_ref (dialog);
  adw_alert_dialog_choose (alert, GTK_WIDGET (dialog), NULL, (GAsyncReadyCallback) on_confirm_close, t);
}

static void
on_spawned (G_GNUC_UNUSED VteTerminal *terminal, GPid pid, GError *error, gpointer data)
{
  Term *t = data;

  if (error)
    {
      g_warning ("Failed to spawn process: %s", error->message);
      t->running = FALSE;
    }
  else
    g_debug ("Process spawned with PID: %d", pid);
}

static void
run_in_terminal (GtkWidget *parent, Script *sc)
{
  Term *t = g_new0 (Term, 1);
  AdwDialog *dialog = adw_dialog_new ();
  GtkWidget *toolbar = adw_toolbar_view_new ();
  GtkWidget *header = adw_header_bar_new ();
  g_autofree char *title = g_strdup_printf ("Terminal - %s", sc->name);
  g_autofree char *script = NULL;
  g_autofree char *full = NULL;
  g_autofree char *done_msg = g_shell_quote (S_("Script execution completed. You can close this window."));
  const char *shell = g_getenv ("SHELL");
  g_auto(GStrv) env = g_get_environ ();
  GtkEventController *shortcuts = gtk_shortcut_controller_new ();
  PangoFontDescription *font = pango_font_description_from_string ("Monospace 12");

  if (!shell || !*shell)
    shell = "/bin/bash";
  t->dialog = dialog;
  t->name = g_strdup (sc->name);
  g_object_set_data_full (G_OBJECT (dialog), "cs-term", t, term_free);
  adw_dialog_set_title (dialog, title);
  adw_dialog_set_content_width (dialog, 800);
  adw_dialog_set_content_height (dialog, 600);
  adw_dialog_set_can_close (dialog, FALSE);
  g_signal_connect (dialog, "close-attempt", G_CALLBACK (on_close_attempt), t);
  adw_header_bar_set_title_widget (ADW_HEADER_BAR (header), gtk_label_new (title));
  adw_toolbar_view_add_top_bar (ADW_TOOLBAR_VIEW (toolbar), header);

  t->terminal = VTE_TERMINAL (vte_terminal_new ());
  vte_terminal_set_font (t->terminal, font);
  pango_font_description_free (font);
  vte_terminal_set_scroll_on_output (t->terminal, TRUE);
  vte_terminal_set_scroll_on_keystroke (t->terminal, TRUE);
  gtk_widget_set_vexpand (GTK_WIDGET (t->terminal), TRUE);
  gtk_shortcut_controller_add_shortcut (GTK_SHORTCUT_CONTROLLER (shortcuts),
    gtk_shortcut_new (gtk_shortcut_trigger_parse_string ("<Ctrl><Shift>c"),
                      gtk_callback_action_new (on_copy, NULL, NULL)));
  gtk_shortcut_controller_add_shortcut (GTK_SHORTCUT_CONTROLLER (shortcuts),
    gtk_shortcut_new (gtk_shortcut_trigger_parse_string ("<Ctrl><Shift>v"),
                      gtk_callback_action_new (on_paste, NULL, NULL)));
  gtk_widget_add_controller (GTK_WIDGET (t->terminal), shortcuts);
  term_colors (t);
  t->dark_handler = g_signal_connect (adw_style_manager_get_default (), "notify::dark", G_CALLBACK (on_dark), t);
  g_signal_connect (t->terminal, "child-exited", G_CALLBACK (on_child_exited), t);
  adw_toolbar_view_set_content (ADW_TOOLBAR_VIEW (toolbar), GTK_WIDGET (t->terminal));
  adw_dialog_set_child (dialog, toolbar);
  adw_dialog_present (dialog, parent);

  if (sc->command && *sc->command)
    script = g_strdup (sc->command);
  else
    {
      g_autofree char *q = g_shell_quote (sc->entry_path);
      script = g_strdup_printf ("/bin/bash %s", q);
    }
  full = g_strdup_printf ("clear; %s; echo %s; exit", script, done_msg);
  env = g_environ_setenv (env, "SHELL", shell, TRUE);
  {
    const char *argv[] = { shell, "-c", full, NULL };
    t->running = TRUE;
    g_debug ("Running script: %s", full);
    vte_terminal_spawn_async (t->terminal, VTE_PTY_DEFAULT, g_get_home_dir (), (char **) argv, env,
                              G_SPAWN_DEFAULT, NULL, NULL, NULL, -1, NULL, on_spawned, t);
  }
}

/* ---- The tab ------------------------------------------------------------------ */

static void
on_run (GtkButton *button, gpointer data)
{
  Script *sc = data;

  if (!g_file_test (sc->entry_path, G_FILE_TEST_IS_REGULAR))
    {
      g_autofree char *message = cs_fmt (S_("Script executable not found: {}"), "0", sc->entry_path, NULL);
      cs_message (GTK_WIDGET (button), S_("Script Error"), message);
      return;
    }
  run_in_terminal (GTK_WIDGET (button), sc);
}

static void
on_info (GtkButton *button, gpointer data)
{
  Script *sc = data;
  GString *text = g_string_new (NULL);

  g_string_append_printf (text, "%s: %s\n", S_("Script"), sc->name);
  g_string_append_printf (text, "%s: %s\n", S_("Description"), sc->description);
  g_string_append_printf (text, "%s: %s\n", S_("Author"), sc->author);
  g_string_append_printf (text, "%s: %s\n", S_("Entry File"), sc->entry_file);
  g_string_append_printf (text, "%s: %s\n", S_("Script Directory"), sc->dir);
  if (*sc->command)
    g_string_append_printf (text, "%s: %s\n", S_("Command"), sc->command);
  cs_message (GTK_WIDGET (button), S_("Script Information"), text->str);
  g_string_free (text, TRUE);
}

static GtkWidget *
icon_button (const char *icon, const char *tooltip)
{
  GtkWidget *button = gtk_button_new_from_icon_name (icon);

  gtk_widget_add_css_class (button, "flat");
  gtk_widget_set_size_request (button, 40, 40);
  gtk_widget_set_valign (button, GTK_ALIGN_CENTER);
  gtk_widget_set_tooltip_text (button, tooltip);
  return button;
}

static void fill_page (GtkWidget *page);

static void
on_refresh (GtkButton *button, G_GNUC_UNUSED gpointer data)
{
  fill_page (gtk_widget_get_ancestor (GTK_WIDGET (button), ADW_TYPE_PREFERENCES_PAGE));
}

static void
fill_page (GtkWidget *page)
{
  GtkWidget *old = g_object_get_data (G_OBJECT (page), "cs-group");
  GPtrArray *scripts = load_scripts ();
  GtkWidget *group = adw_preferences_group_new ();

  if (old)
    adw_preferences_page_remove (ADW_PREFERENCES_PAGE (page), ADW_PREFERENCES_GROUP (old));
  g_object_set_data_full (G_OBJECT (page), "cs-scripts", scripts, (GDestroyNotify) g_ptr_array_unref);
  if (scripts->len == 0)
    {
      GtkWidget *row = adw_action_row_new ();
      GtkWidget *refresh = icon_button ("view-refresh-symbolic", S_("Refresh Scripts"));
      g_autofree char *dir = scripts_dir ();
      g_autofree char *subtitle = cs_fmt (S_("Create script folders in: {script_dir}"), "script_dir", dir, NULL);
      adw_preferences_group_set_title (ADW_PREFERENCES_GROUP (group), S_("No Scripts Found"));
      adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), S_("No scripts found in the scripts directory"));
      adw_action_row_set_subtitle (ADW_ACTION_ROW (row), subtitle);
      g_signal_connect (refresh, "clicked", G_CALLBACK (on_refresh), NULL);
      adw_action_row_add_suffix (ADW_ACTION_ROW (row), refresh);
      adw_preferences_group_add (ADW_PREFERENCES_GROUP (group), row);
    }
  else
    {
      adw_preferences_group_set_title (ADW_PREFERENCES_GROUP (group), S_("Available Scripts"));
      for (guint i = 0; i < scripts->len; i++)
        {
          Script *sc = scripts->pdata[i];
          GtkWidget *row = adw_action_row_new ();
          GtkWidget *box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
          GtkWidget *info = icon_button ("info-symbolic", S_("View Script Info"));
          GtkWidget *run = icon_button ("media-playback-start-symbolic", S_("Run Script"));
          g_autofree char *title = cs_markup (sc->name);
          g_autofree char *subtitle = cs_markup (sc->description);

          adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), title);
          if (*sc->description)
            adw_action_row_set_subtitle (ADW_ACTION_ROW (row), subtitle);
          g_signal_connect (info, "clicked", G_CALLBACK (on_info), sc);
          g_signal_connect (run, "clicked", G_CALLBACK (on_run), sc);
          gtk_box_append (GTK_BOX (box), info);
          gtk_box_append (GTK_BOX (box), run);
          adw_action_row_add_suffix (ADW_ACTION_ROW (row), box);
          adw_preferences_group_add (ADW_PREFERENCES_GROUP (group), row);
        }
    }
  g_object_set_data (G_OBJECT (page), "cs-group", group);
  adw_preferences_page_add (ADW_PREFERENCES_PAGE (page), ADW_PREFERENCES_GROUP (group));
}

GtkWidget *
cs_scripts_tab_new (void)
{
  GtkWidget *page = adw_preferences_page_new ();

  fill_page (page);
  return page;
}
