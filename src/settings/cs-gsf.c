/* cs-gsf.c: Cocoon Settings, the Google Services Framework ID dialog
 *
 * Copyright 2027 aquilescbt
 * Ported to C from Waydroid Helper (https://github.com/ayasa520/waydroid-helper),
 * Copyright 2024 rikka (ayasa520) and contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "cs-private.h"

#include <glib/gstdio.h>
#include <unistd.h>

typedef struct {
  AdwDialog *dialog;
  CsAlive *alive;
  GtkWidget *stack;
  GtkWidget *id_label;
  GtkWidget *error_label;
  GtkWidget *clear;
  char *gsf_id;
  gboolean busy;
  gboolean cancelled;
  guint generation;
} Gsf;

static void
gsf_free (gpointer data)
{
  Gsf *g = data;
  cs_alive_unref (g->alive);
  g_free (g->gsf_id);
  g_free (g);
}

typedef struct {
  Gsf *g;
  CsAlive *alive;
  guint generation;
} Step;

static Step *
step_new (Gsf *g)
{
  Step *s = g_new0 (Step, 1);
  s->g = g;
  s->alive = cs_alive_ref (g->alive);
  s->generation = g->generation;
  return s;
}

/* FALSE when the dialog closed or the retrieval was cancelled */
static gboolean
step_live (Step *s)
{
  return !s->alive->dead && s->generation == s->g->generation;
}

static void
step_free (Step *s)
{
  cs_alive_unref (s->alive);
  g_free (s);
}

static void
gsf_error (Gsf *g, const char *reason)
{
  g_autofree char *message = g_strdup_printf ("Error retrieving GSF ID: %s", reason);

  gtk_label_set_text (GTK_LABEL (g->error_label), message);
  gtk_stack_set_visible_child_name (GTK_STACK (g->stack), "error");
  g->busy = FALSE;
}

static void
on_android_id (CsResult *result, gpointer data)
{
  Step *s = data;
  Gsf *g = s->g;
  g_autoptr(GRegex) re = g_regex_new ("^android_id\\|([0-9]+)$", G_REGEX_MULTILINE, 0, NULL);
  g_autoptr(GMatchInfo) match = NULL;

  if (step_live (s))
    {
      if (result->status == 0 && g_regex_match (re, result->out, 0, &match))
        {
          g_free (g->gsf_id);
          g->gsf_id = g_match_info_fetch (match, 1);
          gtk_label_set_text (GTK_LABEL (g->id_label), g->gsf_id);
          gtk_stack_set_visible_child_name (GTK_STACK (g->stack), "complete");
          g->busy = FALSE;
        }
      else if (result->status == 126)
        gsf_error (g, S_("Administrator authorization was cancelled."));
      else if (result->status != 0)
        gsf_error (g, *result->err ? result->err : (result->error ? result->error : result->out));
      else
        gsf_error (g, "Cocoon returned no valid GSF Android ID");
    }
  step_free (s);
}

static void
on_booted (gboolean ok, G_GNUC_UNUSED const char *message, gpointer data)
{
  Step *s = data;
  const char *argv[] = { "pkexec", CS_HELPER_CLI, "get_android_id", "30", NULL };
  const char *env[] = { "LC_ALL=C", NULL };

  if (!step_live (s))
    {
      step_free (s);
      return;
    }
  if (!ok)
    {
      gsf_error (s->g, S_("Timeout waiting for Cocoon to boot"));
      step_free (s);
      return;
    }
  cs_run (argv, env, 0, on_android_id, s);
}

static void
on_running (gboolean ok, G_GNUC_UNUSED const char *message, gpointer data)
{
  Step *s = data;

  if (!step_live (s))
    {
      step_free (s);
      return;
    }
  if (!ok)
    {
      gsf_error (s->g, S_("Timeout waiting for Cocoon to start"));
      step_free (s);
      return;
    }
  cs_model_wait_boot (cs_model_get_default (), 60, on_booted, s);
}

static void
on_retrieve (G_GNUC_UNUSED GtkButton *button, gpointer data)
{
  Gsf *g = data;
  CsModel *model = cs_model_get_default ();

  if (g->busy)
    return;
  g->busy = TRUE;
  gtk_stack_set_visible_child_name (GTK_STACK (g->stack), "progress1");
  cs_model_start_session (model);
  cs_model_wait_session (model, CS_SESSION_RUNNING, 30, on_running, step_new (g));
}

static void
on_close (G_GNUC_UNUSED GtkButton *button, gpointer data)
{
  Gsf *g = data;
  g->generation++;
  adw_dialog_close (g->dialog);
}

static void
on_retry (G_GNUC_UNUSED GtkButton *button, gpointer data)
{
  Gsf *g = data;
  gtk_stack_set_visible_child_name (GTK_STACK (g->stack), "start");
}

static void
on_copy (GtkButton *button, gpointer data)
{
  Gsf *g = data;

  if (!g->gsf_id)
    return;
  gdk_clipboard_set_text (gtk_widget_get_clipboard (GTK_WIDGET (button)), g->gsf_id);
  cs_message (GTK_WIDGET (g->dialog), S_("Copied"), S_("GSF ID copied to clipboard!"));
}

static void
on_register (G_GNUC_UNUSED GtkButton *button, gpointer data)
{
  Gsf *g = data;
  g_autoptr(GtkUriLauncher) launcher = gtk_uri_launcher_new ("https://www.google.com/android/uncertified/");
  GtkRoot *root = gtk_widget_get_root (GTK_WIDGET (g->dialog));

  gtk_uri_launcher_launch (launcher, GTK_IS_WINDOW (root) ? GTK_WINDOW (root) : NULL, NULL, NULL, NULL);
}

static void
on_cleared (CsResult *result, gpointer data)
{
  Step *s = data;
  Gsf *g = s->g;

  if (!s->alive->dead)
    {
      gtk_widget_set_sensitive (g->clear, TRUE);
      gtk_button_set_label (GTK_BUTTON (g->clear), S_("Clear Package Data"));
      g->busy = FALSE;
      if (result->status == 0)
        cs_message (GTK_WIDGET (g->dialog), S_("Success"),
                    S_("Package data cleared successfully! Please wait for a while before using Google services."));
      else
        {
          g_autofree char *reason = g_strstrip (g_strdup (result->status == 126
            ? S_("Administrator authorization was cancelled.")
            : (*result->err ? result->err : (result->error ? result->error : result->out))));
          g_autofree char *message = cs_fmt (S_("Failed to clear package data: {error}"), "error", reason, NULL);
          g_warning ("Error clearing package data: %s", reason);
          cs_message (GTK_WIDGET (g->dialog), S_("Error"), message);
        }
    }
  step_free (s);
}

static void
on_clear (GtkButton *button, gpointer data)
{
  Gsf *g = data;
  const char *argv[] = { "pkexec", CS_HELPER_CLI, "clear_package_data",
                         "com.google.android.gms", "com.android.vending", NULL };
  const char *env[] = { "LC_ALL=C", NULL };

  if (g->busy)
    return;
  g->busy = TRUE;
  gtk_widget_set_sensitive (GTK_WIDGET (button), FALSE);
  gtk_button_set_label (button, S_("Clearing..."));
  cs_run (argv, env, 0, on_cleared, step_new (g));
}

static GtkWidget *
sized_button (const char *label, int width, GCallback cb, Gsf *g)
{
  GtkWidget *button = gtk_button_new_with_label (label);

  gtk_widget_set_size_request (button, width, 36);
  g_signal_connect (button, "clicked", cb, g);
  return button;
}

static GtkWidget *
centered_box (void)
{
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 16);

  gtk_widget_set_halign (box, GTK_ALIGN_CENTER);
  gtk_widget_set_valign (box, GTK_ALIGN_CENTER);
  return box;
}

static GtkWidget *
button_row (void)
{
  GtkWidget *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);

  gtk_widget_set_halign (row, GTK_ALIGN_CENTER);
  gtk_widget_set_margin_top (row, 8);
  return row;
}

void
cs_gsf_dialog_present (GtkWidget *parent)
{
  Gsf *g = g_new0 (Gsf, 1);
  AdwDialog *dialog = adw_dialog_new ();
  GtkWidget *toolbar = adw_toolbar_view_new ();
  GtkWidget *main_box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);
  GtkWidget *start = centered_box (), *progress = centered_box ();
  GtkWidget *error = centered_box (), *complete = centered_box ();
  GtkWidget *label, *row, *spinner, *icon, *frame, *cancel;

  g->dialog = dialog;
  g->alive = cs_alive_new (GTK_WIDGET (dialog));
  g_object_set_data_full (G_OBJECT (dialog), "cs-gsf", g, gsf_free);
  adw_dialog_set_title (dialog, S_("GSF ID Retriever"));
  adw_dialog_set_content_width (dialog, 480);
  adw_toolbar_view_add_top_bar (ADW_TOOLBAR_VIEW (toolbar), adw_header_bar_new ());

  g->stack = gtk_stack_new ();
  gtk_stack_set_transition_type (GTK_STACK (g->stack), GTK_STACK_TRANSITION_TYPE_SLIDE_LEFT_RIGHT);
  gtk_stack_set_transition_duration (GTK_STACK (g->stack), 300);
  gtk_widget_set_vexpand (g->stack, TRUE);
  gtk_widget_set_valign (g->stack, GTK_ALIGN_START);
  gtk_widget_set_margin_start (main_box, 18);
  gtk_widget_set_margin_end (main_box, 18);
  gtk_widget_set_margin_bottom (main_box, 18);
  gtk_box_append (GTK_BOX (main_box), g->stack);

  /* start */
  label = gtk_label_new (S_("Obtain your Google Services Framework (GSF) Android ID for device registration."));
  gtk_label_set_wrap (GTK_LABEL (label), TRUE);
  gtk_label_set_max_width_chars (GTK_LABEL (label), 50);
  gtk_label_set_justify (GTK_LABEL (label), GTK_JUSTIFY_CENTER);
  gtk_box_append (GTK_BOX (start), label);
  row = button_row ();
  gtk_box_append (GTK_BOX (row), sized_button (S_("Cancel"), 100, G_CALLBACK (on_close), g));
  {
    GtkWidget *retrieve = sized_button (S_("Retrieve"), 100, G_CALLBACK (on_retrieve), g);
    gtk_widget_add_css_class (retrieve, "suggested-action");
    gtk_box_append (GTK_BOX (row), retrieve);
  }
  gtk_box_append (GTK_BOX (start), row);
  gtk_stack_add_named (GTK_STACK (g->stack), start, "start");

  /* progress */
  spinner = cs_spinner (32);
  gtk_widget_set_halign (spinner, GTK_ALIGN_CENTER);
  gtk_box_append (GTK_BOX (progress), spinner);
  label = gtk_label_new ("Retrieving GSF ID, please wait...");
  gtk_label_set_wrap (GTK_LABEL (label), TRUE);
  gtk_label_set_max_width_chars (GTK_LABEL (label), 40);
  gtk_box_append (GTK_BOX (progress), label);
  cancel = sized_button (S_("Cancel"), 100, G_CALLBACK (on_close), g);
  gtk_widget_set_halign (cancel, GTK_ALIGN_CENTER);
  gtk_widget_set_margin_top (cancel, 8);
  gtk_box_append (GTK_BOX (progress), cancel);
  gtk_stack_add_named (GTK_STACK (g->stack), progress, "progress1");

  /* error */
  icon = gtk_image_new_from_icon_name ("dialog-error");
  gtk_image_set_pixel_size (GTK_IMAGE (icon), 48);
  gtk_box_append (GTK_BOX (error), icon);
  label = gtk_label_new (S_("Error"));
  gtk_widget_add_css_class (label, "title-3");
  gtk_box_append (GTK_BOX (error), label);
  g->error_label = gtk_label_new (NULL);
  gtk_label_set_wrap (GTK_LABEL (g->error_label), TRUE);
  gtk_label_set_max_width_chars (GTK_LABEL (g->error_label), 50);
  gtk_label_set_justify (GTK_LABEL (g->error_label), GTK_JUSTIFY_CENTER);
  gtk_box_append (GTK_BOX (error), g->error_label);
  row = button_row ();
  gtk_box_append (GTK_BOX (row), sized_button (S_("Retry"), 100, G_CALLBACK (on_retry), g));
  gtk_box_append (GTK_BOX (row), sized_button (S_("Close"), 100, G_CALLBACK (on_close), g));
  gtk_box_append (GTK_BOX (error), row);
  gtk_stack_add_named (GTK_STACK (g->stack), error, "error");

  /* complete */
  label = gtk_label_new (S_("GSF ID Retrieved"));
  gtk_widget_add_css_class (label, "title-3");
  gtk_box_append (GTK_BOX (complete), label);
  frame = gtk_frame_new (NULL);
  gtk_widget_set_margin_start (frame, 8);
  gtk_widget_set_margin_end (frame, 8);
  g->id_label = gtk_label_new (NULL);
  gtk_label_set_selectable (GTK_LABEL (g->id_label), TRUE);
  gtk_widget_set_margin_top (g->id_label, 8);
  gtk_widget_set_margin_bottom (g->id_label, 8);
  gtk_widget_set_margin_start (g->id_label, 12);
  gtk_widget_set_margin_end (g->id_label, 12);
  gtk_frame_set_child (GTK_FRAME (frame), g->id_label);
  gtk_box_append (GTK_BOX (complete), frame);
  label = gtk_label_new (S_("After registration, please clear data for Google Play Services and Google Play Store, then wait for a while."));
  gtk_label_set_wrap (GTK_LABEL (label), TRUE);
  gtk_label_set_max_width_chars (GTK_LABEL (label), 60);
  gtk_label_set_justify (GTK_LABEL (label), GTK_JUSTIFY_CENTER);
  gtk_widget_add_css_class (label, "dim-label");
  gtk_widget_set_margin_start (label, 8);
  gtk_widget_set_margin_end (label, 8);
  gtk_box_append (GTK_BOX (complete), label);
  g->clear = sized_button (S_("Clear Package Data"), 140, G_CALLBACK (on_clear), g);
  gtk_widget_set_halign (g->clear, GTK_ALIGN_CENTER);
  gtk_box_append (GTK_BOX (complete), g->clear);
  row = button_row ();
  gtk_box_append (GTK_BOX (row), sized_button (S_("Copy"), 90, G_CALLBACK (on_copy), g));
  gtk_box_append (GTK_BOX (row), sized_button (S_("Open registration page"), 140, G_CALLBACK (on_register), g));
  gtk_box_append (GTK_BOX (row), sized_button (S_("Done"), 90, G_CALLBACK (on_close), g));
  gtk_box_append (GTK_BOX (complete), row);
  gtk_stack_add_named (GTK_STACK (g->stack), complete, "complete");

  gtk_stack_set_visible_child_name (GTK_STACK (g->stack), "start");
  adw_toolbar_view_set_content (ADW_TOOLBAR_VIEW (toolbar), main_box);
  adw_dialog_set_child (dialog, toolbar);
  adw_dialog_present (dialog, parent);
}
