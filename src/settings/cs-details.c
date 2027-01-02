/* cs-details.c: Cocoon Settings, the Details tab: shared folders and the
 * Google Services Framework ID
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

#define MOUNT_BUS "id.waydro.Mount"
#define MOUNT_PATH "/org/waydro/Mount"
#define MOUNT_IFACE "id.waydro.Mount"
#define POLKIT_TIMEOUT (300 * 1000)

/* ---- Mount service ----------------------------------------------------------- */

typedef void (*MountDone) (GVariant *reply, GError *error, gpointer data);

typedef struct {
  MountDone done;
  gpointer data;
} MountCall;

static void
mount_reply (GObject *source, GAsyncResult *res, gpointer user_data)
{
  MountCall *call = user_data;
  g_autoptr(GError) error = NULL;
  g_autoptr(GVariant) reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), res, &error);

  call->done (reply, error, call->data);
  g_free (call);
}

static void
mount_call (const char *method, GVariant *args, const char *reply_type, int timeout,
            MountDone done, gpointer data)
{
  g_autoptr(GError) error = NULL;
  g_autoptr(GDBusConnection) bus = g_bus_get_sync (G_BUS_TYPE_SYSTEM, NULL, &error);
  MountCall *call;

  if (!bus)
    {
      if (args)
        g_variant_unref (g_variant_ref_sink (args));
      done (NULL, error, data);
      return;
    }
  call = g_new0 (MountCall, 1);
  call->done = done;
  call->data = data;
  g_dbus_connection_call (bus, MOUNT_BUS, MOUNT_PATH, MOUNT_IFACE, method, args,
                          reply_type ? G_VARIANT_TYPE (reply_type) : NULL,
                          G_DBUS_CALL_FLAGS_ALLOW_INTERACTIVE_AUTHORIZATION, timeout,
                          NULL, mount_reply, call);
}

static char *
dbus_message (GError *error)
{
  g_autofree char *remote = g_dbus_error_get_remote_error (error);
  char *message = g_strdup (error->message);

  if (remote)
    g_dbus_error_strip_remote_error (error), g_free (message), message = g_strdup (error->message);
  return message;
}

static gboolean
unknown_method (GError *error)
{
  g_autofree char *remote = g_dbus_error_get_remote_error (error);
  return g_strcmp0 (remote, "org.freedesktop.DBus.Error.UnknownMethod") == 0 ||
         g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD);
}

/* The Android user a media target belongs to: …/cocoon/data/media/<uid>/… */
static char *
android_user_of (const char *path)
{
  g_autofree char *real = realpath (path, NULL);
  g_auto(GStrv) parts = NULL;
  guint n;

  if (!real)
    real = g_canonicalize_filename (path, NULL);
  parts = g_strsplit (real, "/", -1);
  n = g_strv_length (parts);
  for (guint i = 1; i + 4 < n; i++)
    if (g_str_equal (parts[i], "cocoon") && g_str_equal (parts[i + 1], "data") &&
        g_str_equal (parts[i + 2], "media"))
      {
        const char *uid = parts[i + 3];
        gboolean digits = *uid != '\0';
        for (const char *c = uid; *c; c++)
          digits &= g_ascii_isdigit (*c);
        if (digits && parts[i + 4] && *parts[i + 4] && !g_str_equal (parts[i + 4], ".") &&
            !g_str_equal (parts[i + 4], ".."))
          return g_strdup (uid);
      }
  return NULL;
}

/* ---- Shared folders ------------------------------------------------------------ */

typedef struct {
  GtkWidget *group;
  GtkWidget *listbox;
  GtkWidget *add;
  GtkWidget *migration;
  GtkWidget *infobar;
  GPtrArray *pairs; /* source, target, source, target… */
  GPtrArray *legacy;
  CsAlive *alive;
} Folders;

static void folders_refresh (Folders *f, gboolean then_check_legacy, GPtrArray *mount_now);

static void
folders_free (gpointer data)
{
  Folders *f = data;
  g_ptr_array_unref (f->pairs);
  g_clear_pointer (&f->legacy, g_ptr_array_unref);
  g_free (f);
}

static void
folders_error (Folders *f, const char *action, GError *error)
{
  g_warning ("%s: %s", action, error->message);
  if (unknown_method (error))
    {
      cs_message (f->group, S_("Mount service update required"),
                  S_("The running waydroid-mount.service is outdated. "
                     "Restart it with 'sudo systemctl restart waydroid-mount.service' and try again."));
      return;
    }
  g_autofree char *message = dbus_message (error);
  g_autofree char *body = g_strdup_printf ("%s:\n\n%s", action, message);
  cs_message (f->group, S_("Error"), body);
}

static void on_remove_folder (GtkButton *button, gpointer data);

static void
folders_update_description (Folders *f)
{
  if (f->pairs->len == 0)
    adw_preferences_group_set_description (ADW_PREFERENCES_GROUP (f->group),
      S_("Use the button below to add your first shared folder. For file sharing to work, "
         "you need to have <a href='https://bindfs.org/'>bindfs</a> installed."));
  else
    adw_preferences_group_set_description (ADW_PREFERENCES_GROUP (f->group), NULL);
}

static void
folders_rebuild (Folders *f)
{
  GtkWidget *child;

  while ((child = gtk_widget_get_first_child (f->listbox)))
    {
      if (child == gtk_widget_get_parent (f->add) || child == f->add)
        {
          child = gtk_widget_get_next_sibling (child);
          if (!child)
            break;
        }
      gtk_list_box_remove (GTK_LIST_BOX (f->listbox), child);
    }
  for (guint i = 0; i + 1 < f->pairs->len; i += 2)
    {
      GtkWidget *row = adw_action_row_new ();
      GtkWidget *trash = gtk_button_new_from_icon_name ("user-trash-symbolic");
      g_autofree char *source = cs_markup (f->pairs->pdata[i]);
      g_autofree char *target = cs_markup (f->pairs->pdata[i + 1]);

      adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), source);
      adw_action_row_set_subtitle (ADW_ACTION_ROW (row), target);
      gtk_widget_add_css_class (trash, "flat");
      gtk_widget_set_valign (trash, GTK_ALIGN_CENTER);
      g_object_set_data_full (G_OBJECT (trash), "source", g_strdup (f->pairs->pdata[i]), g_free);
      g_object_set_data_full (G_OBJECT (trash), "target", g_strdup (f->pairs->pdata[i + 1]), g_free);
      g_signal_connect (trash, "clicked", G_CALLBACK (on_remove_folder), f);
      adw_action_row_add_suffix (ADW_ACTION_ROW (row), trash);
      gtk_list_box_insert (GTK_LIST_BOX (f->listbox), row, i / 2);
    }
  folders_update_description (f);
}

/* Mount right away the pairs whose Android user is the one running */
typedef struct {
  Folders *f;
  CsAlive *alive;
  GPtrArray *pairs;
} MountNow;

static void
on_bind_mount (GVariant *reply, GError *error, gpointer data)
{
  char *label = data;

  if (error)
    g_warning ("Immediate mount for %s failed: %s", label, error->message);
  else
    {
      g_autoptr(GVariant) dict = g_variant_get_child_value (reply, 0);
      gint64 rc = 0;
      const char *err = "";
      g_autoptr(GVariant) v = g_variant_lookup_value (dict, "returncode", NULL);
      if (v && g_variant_is_of_type (v, G_VARIANT_TYPE_INT32))
        rc = g_variant_get_int32 (v);
      else if (v && g_variant_is_of_type (v, G_VARIANT_TYPE_INT64))
        rc = g_variant_get_int64 (v);
      g_variant_lookup (dict, "stderr", "&s", &err);
      if (rc != 0)
        g_warning ("Immediate mount for %s failed: %s", label, err);
    }
  g_free (label);
}

static void
on_current_user (GVariant *reply, GError *error, gpointer data)
{
  MountNow *now = data;
  const char *user = NULL;

  if (!error)
    g_variant_get (reply, "(&s)", &user);
  if (user && *user)
    {
      g_autofree char *current = g_strstrip (g_strdup (user));
      for (guint i = 0; i + 1 < now->pairs->len; i += 2)
        {
          const char *source = now->pairs->pdata[i], *target = now->pairs->pdata[i + 1];
          g_autofree char *owner = android_user_of (target);
          if (g_strcmp0 (owner, current) != 0)
            continue;
          mount_call ("BindMount", g_variant_new ("(ssuu)", source, target, getuid (), getgid ()),
                      "(a{sv})", 25000, on_bind_mount, g_strdup_printf ("%s -> %s", source, target));
        }
    }
  cs_alive_unref (now->alive);
  g_ptr_array_unref (now->pairs);
  g_free (now);
}

static void
mount_if_active_user (Folders *f, GPtrArray *pairs)
{
  MountNow *now;

  if (!pairs || pairs->len == 0)
    return;
  now = g_new0 (MountNow, 1);
  now->f = f;
  now->alive = cs_alive_ref (f->alive);
  now->pairs = g_ptr_array_ref (pairs);
  mount_call ("GetCurrentUser", NULL, "(s)", 25000, on_current_user, now);
}

/* Legacy folders: SOURCE/TARGET in the monitor's drop-in */
static char *
legacy_override_path (void)
{
  return g_build_filename (g_get_user_config_dir (), "systemd", "user",
                           "waydroid-monitor.service.d", "override.conf", NULL);
}

static char *
env_var (const char *content, const char *name)
{
  g_autofree char *pattern = g_strdup_printf ("Environment=\"%s=(.*?)\"", name);
  g_autoptr(GMatchInfo) match = NULL;
  g_autoptr(GRegex) re = g_regex_new (pattern, 0, 0, NULL);

  if (g_regex_match (re, content, 0, &match))
    return g_match_info_fetch (match, 1);
  return NULL;
}

static char *
expand_user (const char *path)
{
  if (g_str_has_prefix (path, "~/") || g_str_equal (path, "~"))
    return g_build_filename (g_get_home_dir (), path + 1, NULL);
  return g_strdup (path);
}

static GPtrArray *
legacy_pairs (const char *content)
{
  g_autofree char *sources = env_var (content, "SOURCE");
  g_autofree char *targets = env_var (content, "TARGET");
  GPtrArray *pairs = g_ptr_array_new_with_free_func (g_free);

  if (sources && targets)
    {
      g_auto(GStrv) s = g_strsplit (sources, ":", -1);
      g_auto(GStrv) t = g_strsplit (targets, ":", -1);
      for (int i = 0; s[i] && t[i]; i++)
        if (*s[i] && *t[i])
          {
            g_ptr_array_add (pairs, expand_user (s[i]));
            g_ptr_array_add (pairs, expand_user (t[i]));
          }
    }
  return pairs;
}

static char *
canon (const char *path)
{
  char *real = realpath (path, NULL);
  return real ? real : g_canonicalize_filename (path, NULL);
}

static void on_migrate (GtkButton *button, gpointer data);

static void
clear_migration (Folders *f)
{
  if (f->migration)
    adw_preferences_group_remove (ADW_PREFERENCES_GROUP (f->group), f->migration);
  f->migration = NULL;
  g_clear_pointer (&f->legacy, g_ptr_array_unref);
}

static void
check_legacy (Folders *f)
{
  g_autofree char *path = legacy_override_path ();
  g_autofree char *content = NULL;
  g_autoptr(GPtrArray) pairs = NULL;
  g_autoptr(GHashTable) authorized = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  GPtrArray *pending;

  if (!g_file_get_contents (path, &content, NULL, NULL))
    return;
  pairs = legacy_pairs (content);
  if (pairs->len == 0)
    return;
  for (guint i = 0; i + 1 < f->pairs->len; i += 2)
    {
      g_autofree char *s = canon (f->pairs->pdata[i]);
      g_autofree char *t = canon (f->pairs->pdata[i + 1]);
      g_hash_table_add (authorized, g_strdup_printf ("%s\n%s", s, t));
    }
  pending = g_ptr_array_new_with_free_func (g_free);
  for (guint i = 0; i + 1 < pairs->len; i += 2)
    {
      g_autofree char *s = canon (pairs->pdata[i]);
      g_autofree char *t = canon (pairs->pdata[i + 1]);
      g_autofree char *key = g_strdup_printf ("%s\n%s", s, t);
      if (!g_hash_table_contains (authorized, key))
        {
          g_ptr_array_add (pending, g_strdup (pairs->pdata[i]));
          g_ptr_array_add (pending, g_strdup (pairs->pdata[i + 1]));
        }
    }
  if (pending->len == 0)
    {
      g_ptr_array_unref (pending);
      return;
    }
  clear_migration (f);
  f->legacy = pending;
  {
    GtkWidget *row = adw_action_row_new ();
    GtkWidget *button = gtk_button_new_with_label (S_("Migrate"));
    g_autofree char *count = g_strdup_printf ("%u", pending->len / 2);
    g_autofree char *subtitle = cs_fmt (S_("Authorize once to migrate {count} existing shared folder(s) to the system mount service."),
                                        "count", count, NULL);
    adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), S_("Legacy shared folders found"));
    adw_action_row_set_subtitle (ADW_ACTION_ROW (row), subtitle);
    gtk_widget_add_css_class (button, "suggested-action");
    gtk_widget_set_valign (button, GTK_ALIGN_CENTER);
    g_signal_connect (button, "clicked", G_CALLBACK (on_migrate), f);
    adw_action_row_add_suffix (ADW_ACTION_ROW (row), button);
    f->migration = row;
    adw_preferences_group_add (ADW_PREFERENCES_GROUP (f->group), row);
  }
}

static void
cleanup_legacy_override (void)
{
  g_autofree char *path = legacy_override_path ();
  g_autofree char *content = NULL;
  g_auto(GStrv) lines = NULL;
  GString *kept = g_string_new (NULL);
  gboolean custom = FALSE;
  g_autoptr(GRegex) re = g_regex_new ("^Environment=\"(?:SOURCE|TARGET)=.*\"$", 0, 0, NULL);

  if (!g_file_get_contents (path, &content, NULL, NULL))
    {
      g_string_free (kept, TRUE);
      return;
    }
  lines = g_strsplit (content, "\n", -1);
  for (int i = 0; lines[i]; i++)
    {
      g_autofree char *stripped = g_strstrip (g_strdup (lines[i]));
      if (g_regex_match (re, stripped, 0, NULL))
        continue;
      if (lines[i + 1] || *lines[i])
        g_string_append_printf (kept, "%s\n", lines[i]);
      if (*stripped && !g_str_equal (stripped, "[Service]") &&
          !g_str_has_prefix (stripped, "#") && !g_str_has_prefix (stripped, ";"))
        custom = TRUE;
    }
  if (!custom)
    g_unlink (path);
  else
    g_file_set_contents (path, kept->str, -1, NULL);
  g_string_free (kept, TRUE);
}

typedef struct {
  Folders *f;
  CsAlive *alive;
  gboolean check_legacy;
  gboolean after_migration;
  GPtrArray *mount_now;
} Refresh;

static void
on_list_mounts (GVariant *reply, GError *error, gpointer data)
{
  Refresh *r = data;
  Folders *f = r->f;

  if (r->alive->dead)
    goto out;
  if (error)
    {
      g_warning ("Failed to query configured mounts: %s", error->message);
      folders_update_description (f);
      goto out;
    }
  g_ptr_array_set_size (f->pairs, 0);
  {
    g_autoptr(GVariantIter) iter = NULL;
    const char *source, *target;
    g_variant_get (reply, "(a(ss))", &iter);
    while (g_variant_iter_next (iter, "(&s&s)", &source, &target))
      {
        g_ptr_array_add (f->pairs, g_strdup (source));
        g_ptr_array_add (f->pairs, g_strdup (target));
      }
  }
  folders_rebuild (f);
  if (r->check_legacy)
    check_legacy (f);
  if (r->after_migration)
    {
      clear_migration (f);
      cleanup_legacy_override ();
      mount_if_active_user (f, f->pairs);
    }
  if (r->mount_now)
    mount_if_active_user (f, r->mount_now);
out:
  cs_alive_unref (r->alive);
  g_clear_pointer (&r->mount_now, g_ptr_array_unref);
  g_free (r);
}

static void
folders_refresh_full (Folders *f, gboolean check, gboolean after_migration, GPtrArray *mount_now)
{
  Refresh *r = g_new0 (Refresh, 1);

  r->f = f;
  r->alive = cs_alive_ref (f->alive);
  r->check_legacy = check;
  r->after_migration = after_migration;
  r->mount_now = mount_now ? g_ptr_array_ref (mount_now) : NULL;
  mount_call ("ListMounts", NULL, "(a(ss))", 25000, on_list_mounts, r);
}

static void
folders_refresh (Folders *f, gboolean check, GPtrArray *mount_now)
{
  folders_refresh_full (f, check, FALSE, mount_now);
}

typedef struct {
  Folders *f;
  CsAlive *alive;
  char *action;
} FolderOp;

static void
on_folder_added (GVariant *reply, GError *error, gpointer data)
{
  FolderOp *op = data;

  if (!op->alive->dead)
    {
      if (error)
        folders_error (op->f, op->action, error);
      else
        {
          g_autoptr(GVariant) dict = g_variant_get_child_value (reply, 0);
          const char *source = NULL, *target = NULL;
          GPtrArray *saved = g_ptr_array_new_with_free_func (g_free);
          g_variant_lookup (dict, "source", "&s", &source);
          g_variant_lookup (dict, "target", "&s", &target);
          g_ptr_array_add (saved, g_strdup (source ? source : g_object_get_data (G_OBJECT (op->f->group), "cs-src")));
          g_ptr_array_add (saved, g_strdup (target ? target : g_object_get_data (G_OBJECT (op->f->group), "cs-dst")));
          folders_refresh (op->f, FALSE, saved);
          g_ptr_array_unref (saved);
          g_signal_emit_by_name (op->f->group, "cs-updated");
        }
    }
  cs_alive_unref (op->alive);
  g_free (op->action);
  g_free (op);
}

static void
folders_save (Folders *f, const char *source, const char *target)
{
  g_autofree char *src = expand_user (source);
  g_autofree char *dst = expand_user (target);
  FolderOp *op = g_new0 (FolderOp, 1);

  op->f = f;
  op->alive = cs_alive_ref (f->alive);
  op->action = g_strdup (S_("Failed to add shared folder"));
  g_object_set_data_full (G_OBJECT (f->group), "cs-src", g_strdup (src), g_free);
  g_object_set_data_full (G_OBJECT (f->group), "cs-dst", g_strdup (dst), g_free);
  mount_call ("AddMount", g_variant_new ("(ss)", src, dst), "(a{sv})", POLKIT_TIMEOUT,
              on_folder_added, op);
}

static void
on_folder_removed (G_GNUC_UNUSED GVariant *reply, GError *error, gpointer data)
{
  FolderOp *op = data;

  if (!op->alive->dead)
    {
      if (error)
        folders_error (op->f, op->action, error);
      folders_refresh (op->f, FALSE, NULL);
      if (!error)
        g_signal_emit_by_name (op->f->group, "cs-updated");
    }
  cs_alive_unref (op->alive);
  g_free (op->action);
  g_free (op);
}

static void
on_remove_folder (GtkButton *button, gpointer data)
{
  Folders *f = data;
  const char *source = g_object_get_data (G_OBJECT (button), "source");
  const char *target = g_object_get_data (G_OBJECT (button), "target");
  FolderOp *op = g_new0 (FolderOp, 1);

  op->f = f;
  op->alive = cs_alive_ref (f->alive);
  op->action = cs_fmt (S_("Failed to remove shared folder {target}"), "target", target, NULL);
  mount_call ("RemoveMount", g_variant_new ("(ss)", source, target), "(a{sv})", POLKIT_TIMEOUT,
              on_folder_removed, op);
}

static void
on_migrated (G_GNUC_UNUSED GVariant *reply, GError *error, gpointer data)
{
  FolderOp *op = data;

  if (!op->alive->dead)
    {
      if (error)
        {
          folders_error (op->f, op->action, error);
          folders_refresh (op->f, FALSE, NULL);
        }
      else
        folders_refresh_full (op->f, FALSE, TRUE, NULL);
    }
  cs_alive_unref (op->alive);
  g_free (op->action);
  g_free (op);
}

static void
on_migrate (G_GNUC_UNUSED GtkButton *button, gpointer data)
{
  Folders *f = data;
  GVariantBuilder builder;
  g_autoptr(GHashTable) seen = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  FolderOp *op;

  if (!f->legacy)
    return;
  g_variant_builder_init (&builder, G_VARIANT_TYPE ("a(ss)"));
  for (guint i = 0; i + 1 < f->pairs->len; i += 2)
    {
      g_variant_builder_add (&builder, "(ss)", f->pairs->pdata[i], f->pairs->pdata[i + 1]);
      g_hash_table_add (seen, canon (f->pairs->pdata[i + 1]));
    }
  for (guint i = 0; i + 1 < f->legacy->len; i += 2)
    {
      char *t = canon (f->legacy->pdata[i + 1]);
      if (g_hash_table_contains (seen, t))
        {
          g_free (t);
          continue;
        }
      g_hash_table_add (seen, t);
      g_variant_builder_add (&builder, "(ss)", f->legacy->pdata[i], f->legacy->pdata[i + 1]);
    }
  op = g_new0 (FolderOp, 1);
  op->f = f;
  op->alive = cs_alive_ref (f->alive);
  op->action = g_strdup (S_("Failed to migrate legacy shared folders"));
  mount_call ("SetMounts", g_variant_new ("(a(ss))", &builder), "(a{sv})", POLKIT_TIMEOUT, on_migrated, op);
}

/* ---- Add-folder dialog ----------------------------------------------------------- */

typedef struct {
  Folders *f;
  CsAlive *alive;
  AdwDialog *dialog;
  GtkWidget *source_button;
  GtkWidget *target;
  char *current;
  char *media_dir;
} FolderDialog;

static void
folder_dialog_free (gpointer data)
{
  FolderDialog *d = data;
  cs_alive_unref (d->alive);
  g_free (d->current);
  g_free (d->media_dir);
  g_free (d);
}

static const char *
default_media_name (const char *path)
{
  static const struct { GUserDirectory dir; const char *name; } map[] = {
    { G_USER_DIRECTORY_DOCUMENTS, "Documents" },
    { G_USER_DIRECTORY_DOWNLOAD, "Download" },
    { G_USER_DIRECTORY_MUSIC, "Music" },
    { G_USER_DIRECTORY_PICTURES, "Pictures" },
    { G_USER_DIRECTORY_VIDEOS, "Movies" },
  };
  for (guint i = 0; i < G_N_ELEMENTS (map); i++)
    if (g_strcmp0 (g_get_user_special_dir (map[i].dir), path) == 0)
      return map[i].name;
  return NULL;
}

static void
folder_select_source (FolderDialog *d, const char *path)
{
  const char *name = default_media_name (path);
  g_autofree char *target = name ? g_build_filename (d->media_dir, name, NULL) : g_strdup ("");

  g_free (d->current);
  d->current = g_strdup (path);
  adw_split_button_set_label (ADW_SPLIT_BUTTON (d->source_button), path);
  gtk_editable_set_text (GTK_EDITABLE (d->target), target);
}

static void
on_folder_chosen (GObject *source, GAsyncResult *res, gpointer data)
{
  FolderDialog *d = data;
  g_autoptr(GFile) file = gtk_file_dialog_select_folder_finish (GTK_FILE_DIALOG (source), res, NULL);

  if (file && !d->alive->dead)
    {
      g_autofree char *path = g_file_get_path (file);
      if (path)
        folder_select_source (d, path);
    }
  g_object_unref (d->dialog);
}

static void
on_source_clicked (G_GNUC_UNUSED AdwSplitButton *button, gpointer data)
{
  FolderDialog *d = data;
  g_autoptr(GtkFileDialog) chooser = gtk_file_dialog_new ();
  GtkRoot *root = gtk_widget_get_root (GTK_WIDGET (d->dialog));

  gtk_file_dialog_set_title (chooser, S_("Select Folder"));
  gtk_file_dialog_set_modal (chooser, TRUE);
  g_object_ref (d->dialog);
  gtk_file_dialog_select_folder (chooser, GTK_IS_WINDOW (root) ? GTK_WINDOW (root) : NULL,
                                 NULL, on_folder_chosen, d);
}

static void
on_dir_action (GSimpleAction *action, G_GNUC_UNUSED GVariant *param, gpointer data)
{
  folder_select_source (data, g_object_get_data (G_OBJECT (action), "path"));
}

static void
on_folder_cancel (G_GNUC_UNUSED GtkButton *b, gpointer data)
{
  FolderDialog *d = data;
  adw_dialog_force_close (d->dialog);
}

static void
on_folder_save (G_GNUC_UNUSED GtkButton *b, gpointer data)
{
  FolderDialog *d = data;
  const char *target = gtk_editable_get_text (GTK_EDITABLE (d->target));

  if (!*target)
    return;
  if (d->current && !d->alive->dead)
    folders_save (d->f, d->current, target);
  adw_dialog_force_close (d->dialog);
}

static void
folder_dialog_present (Folders *f, const char *android_user)
{
  FolderDialog *d = g_new0 (FolderDialog, 1);
  AdwDialog *dialog = adw_dialog_new ();
  GtkWidget *content = gtk_box_new (GTK_ORIENTATION_VERTICAL, 12);
  GtkWidget *grid = gtk_grid_new ();
  GtkWidget *source_label = gtk_label_new (S_("Source"));
  GtkWidget *target_label = gtk_label_new (S_("Target"));
  GtkWidget *buttons = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *cancel = gtk_button_new_with_label (S_("Cancel"));
  GtkWidget *save = gtk_button_new_with_label (S_("Save"));
  g_autoptr(GMenu) menu = g_menu_new ();
  g_autoptr(GMenu) section = g_menu_new ();
  g_autoptr(GSimpleActionGroup) actions = g_simple_action_group_new ();
  g_autofree char *data_dir = cs_android_data_dir ();
  static const GUserDirectory dirs[] = {
    G_USER_DIRECTORY_DOCUMENTS, G_USER_DIRECTORY_DOWNLOAD, G_USER_DIRECTORY_MUSIC,
    G_USER_DIRECTORY_PICTURES, G_USER_DIRECTORY_PUBLIC_SHARE, G_USER_DIRECTORY_VIDEOS,
    G_USER_DIRECTORY_DESKTOP,
  };
  const char *public_dir = g_get_user_special_dir (G_USER_DIRECTORY_PUBLIC_SHARE);

  d->f = f;
  d->alive = cs_alive_ref (f->alive);
  d->dialog = dialog;
  d->media_dir = g_build_filename (data_dir, "media", android_user, NULL);
  d->current = g_strdup (public_dir ? public_dir : g_get_home_dir ());
  g_object_set_data_full (G_OBJECT (dialog), "cs-folder-dialog", d, folder_dialog_free);

  adw_dialog_set_content_width (dialog, 400);
  adw_dialog_set_content_height (dialog, 100);
  gtk_widget_set_margin_top (content, 24);
  gtk_widget_set_margin_bottom (content, 24);
  gtk_widget_set_margin_start (content, 24);
  gtk_widget_set_margin_end (content, 24);
  gtk_grid_set_row_spacing (GTK_GRID (grid), 6);
  gtk_grid_set_column_spacing (GTK_GRID (grid), 12);
  gtk_widget_set_halign (source_label, GTK_ALIGN_START);
  gtk_grid_attach (GTK_GRID (grid), source_label, 0, 0, 1, 1);
  d->source_button = adw_split_button_new ();
  adw_split_button_set_label (ADW_SPLIT_BUTTON (d->source_button), d->current);
  gtk_widget_set_hexpand (d->source_button, TRUE);
  g_signal_connect (d->source_button, "clicked", G_CALLBACK (on_source_clicked), d);
  gtk_grid_attach (GTK_GRID (grid), d->source_button, 1, 0, 1, 1);
  gtk_widget_set_halign (target_label, GTK_ALIGN_START);
  gtk_grid_attach (GTK_GRID (grid), target_label, 0, 1, 1, 1);
  d->target = gtk_entry_new ();
  gtk_entry_set_placeholder_text (GTK_ENTRY (d->target), S_("Target Directory"));
  gtk_widget_set_hexpand (d->target, TRUE);
  gtk_grid_attach (GTK_GRID (grid), d->target, 1, 1, 1, 1);
  gtk_box_append (GTK_BOX (content), grid);

  for (guint i = 0; i < G_N_ELEMENTS (dirs); i++)
    {
      const char *path = g_get_user_special_dir (dirs[i]);
      g_autofree char *name = NULL, *action_name = NULL, *detailed = NULL;
      GSimpleAction *action;
      if (!path)
        continue;
      name = g_path_get_basename (path);
      action_name = g_strdup_printf ("choose%u", i);
      detailed = g_strdup_printf ("folder.%s", action_name);
      g_menu_append (section, name, detailed);
      action = g_simple_action_new (action_name, NULL);
      g_object_set_data_full (G_OBJECT (action), "path", g_strdup (path), g_free);
      g_signal_connect (action, "activate", G_CALLBACK (on_dir_action), d);
      g_action_map_add_action (G_ACTION_MAP (actions), G_ACTION (action));
      g_object_unref (action);
    }
  g_menu_append_section (menu, NULL, G_MENU_MODEL (section));
  gtk_widget_insert_action_group (d->source_button, "folder", G_ACTION_GROUP (actions));
  adw_split_button_set_menu_model (ADW_SPLIT_BUTTON (d->source_button), G_MENU_MODEL (menu));

  gtk_box_set_homogeneous (GTK_BOX (buttons), TRUE);
  gtk_widget_set_margin_top (buttons, 12);
  gtk_widget_add_css_class (save, "suggested-action");
  g_signal_connect (cancel, "clicked", G_CALLBACK (on_folder_cancel), d);
  g_signal_connect (save, "clicked", G_CALLBACK (on_folder_save), d);
  gtk_box_append (GTK_BOX (buttons), cancel);
  gtk_box_append (GTK_BOX (buttons), save);
  gtk_box_append (GTK_BOX (content), buttons);
  adw_dialog_set_child (dialog, content);
  adw_dialog_present (dialog, f->group);
}

typedef struct {
  Folders *f;
  CsAlive *alive;
} AddUser;

static void
on_add_user (GVariant *reply, GError *error, gpointer data)
{
  AddUser *a = data;
  const char *user = NULL;

  if (!a->alive->dead)
    {
      g_autofree char *u = NULL;
      if (!error)
        g_variant_get (reply, "(&s)", &user);
      else
        g_debug ("Could not query current Cocoon user: %s", error->message);
      u = g_strstrip (g_strdup (user ? user : ""));
      folder_dialog_present (a->f, *u ? u : "0");
    }
  cs_alive_unref (a->alive);
  g_free (a);
}

static void
on_add_folder (G_GNUC_UNUSED GtkButton *button, gpointer data)
{
  Folders *f = data;
  AddUser *a = g_new0 (AddUser, 1);

  a->f = f;
  a->alive = cs_alive_ref (f->alive);
  mount_call ("GetCurrentUser", NULL, "(s)", 25000, on_add_user, a);
}

/* Hidden when the mount and monitor services are missing */
typedef struct {
  Folders *f;
  CsAlive *alive;
  int pending;
  gboolean missing;
} UnitCheck;

static void
on_unit_checked (CsResult *result, gpointer data)
{
  UnitCheck *c = data;

  if (result->status != 0)
    c->missing = TRUE;
  if (--c->pending > 0)
    return;
  if (!c->alive->dead)
    {
      if (c->missing)
        {
          g_warning ("Could not find waydroid-monitor.service or waydroid-mount.service");
          gtk_widget_set_visible (c->f->group, FALSE);
        }
      else
        folders_refresh (c->f, TRUE, NULL);
    }
  cs_alive_unref (c->alive);
  g_free (c);
}

static void
on_service_restarted (CsResult *result, G_GNUC_UNUSED gpointer data)
{
  if (result->status != 0)
    g_warning ("systemctl --user restart waydroid-monitor.service: %s", result->err);
}

static void
on_daemon_reloaded (G_GNUC_UNUSED CsResult *result, G_GNUC_UNUSED gpointer data)
{
  const char *argv[] = { "systemctl", "--user", "restart", "waydroid-monitor.service", NULL };
  cs_run (argv, NULL, 0, on_service_restarted, NULL);
}

static void
on_restart_service (G_GNUC_UNUSED GtkButton *button, G_GNUC_UNUSED gpointer data)
{
  const char *argv[] = { "systemctl", "--user", "daemon-reload", NULL };
  cs_run (argv, NULL, 0, on_daemon_reloaded, NULL);
}

static void
on_folders_updated (G_GNUC_UNUSED GtkWidget *group, gpointer infobar)
{
  cs_infobar_reveal (infobar, TRUE);
}

GtkWidget *
cs_folders_group_new (GtkWidget *infobar)
{
  Folders *f = g_new0 (Folders, 1);
  GtkWidget *group = adw_preferences_group_new ();
  UnitCheck *check = g_new0 (UnitCheck, 1);
  const char *user_argv[] = { "systemctl", "--user", "list-unit-files", "waydroid-monitor.service", NULL };
  const char *system_argv[] = { "systemctl", "list-unit-files", "waydroid-mount.service", NULL };
  static gboolean signal_added;

  if (!signal_added)
    {
      g_signal_new ("cs-updated", ADW_TYPE_PREFERENCES_GROUP, G_SIGNAL_RUN_LAST, 0,
                    NULL, NULL, NULL, G_TYPE_NONE, 0);
      signal_added = TRUE;
    }
  f->group = group;
  f->pairs = g_ptr_array_new_with_free_func (g_free);
  f->alive = cs_alive_new (group);
  f->infobar = infobar;
  g_object_set_data_full (G_OBJECT (group), "cs-folders", f, folders_free);
  adw_preferences_group_set_title (ADW_PREFERENCES_GROUP (group), S_("Shared Folders"));
  f->listbox = gtk_list_box_new ();
  gtk_list_box_set_selection_mode (GTK_LIST_BOX (f->listbox), GTK_SELECTION_NONE);
  gtk_widget_add_css_class (f->listbox, "boxed-list");
  f->add = gtk_button_new_from_icon_name ("list-add-symbolic");
  gtk_widget_add_css_class (f->add, "flat");
  g_signal_connect (f->add, "clicked", G_CALLBACK (on_add_folder), f);
  gtk_list_box_append (GTK_LIST_BOX (f->listbox), f->add);
  adw_preferences_group_add (ADW_PREFERENCES_GROUP (group), f->listbox);
  folders_update_description (f);
  g_signal_connect (group, "cs-updated", G_CALLBACK (on_folders_updated), infobar);

  check->f = f;
  check->alive = cs_alive_ref (f->alive);
  check->pending = 2;
  cs_run (user_argv, NULL, 10, on_unit_checked, check);
  cs_run (system_argv, NULL, 10, on_unit_checked, check);
  return group;
}

/* ---- The tab ------------------------------------------------------------------ */

static GtkWidget *
action_button (const char *label, GtkSizeGroup *group)
{
  GtkWidget *button = gtk_button_new_with_label (label);

  gtk_widget_set_valign (button, GTK_ALIGN_CENTER);
  gtk_widget_set_size_request (button, 160, 40);
  gtk_size_group_add_widget (group, button);
  return button;
}

static void
on_gsf_clicked (GtkButton *button, G_GNUC_UNUSED gpointer data)
{
  cs_gsf_dialog_present (GTK_WIDGET (button));
}

GtkWidget *
cs_details_tab_new (void)
{
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  GtkWidget *overlay = gtk_overlay_new ();
  GtkWidget *page = adw_preferences_page_new ();
  GtkWidget *infobar = cs_infobar_new (S_("Restart the systemd user service immediately"),
                                       NULL, G_CALLBACK (on_restart_service), NULL);
  GtkWidget *play = adw_preferences_group_new ();
  GtkWidget *row = adw_action_row_new ();
  g_autoptr(GtkSizeGroup) sizes = gtk_size_group_new (GTK_SIZE_GROUP_BOTH);
  GtkWidget *gsf = action_button (S_("Retrieve GSF ID"), sizes);

  gtk_widget_set_vexpand (page, TRUE);
  adw_preferences_page_add (ADW_PREFERENCES_PAGE (page),
                            ADW_PREFERENCES_GROUP (cs_folders_group_new (infobar)));
  adw_preferences_group_set_title (ADW_PREFERENCES_GROUP (play), S_("Google Play Services"));
  adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), S_("GSF ID Retriever"));
  adw_action_row_set_subtitle (ADW_ACTION_ROW (row),
                               S_("Retrieve Google Services Framework ID for Google Play registration"));
  gtk_widget_add_css_class (gsf, "suggested-action");
  g_signal_connect (gsf, "clicked", G_CALLBACK (on_gsf_clicked), NULL);
  adw_action_row_add_suffix (ADW_ACTION_ROW (row), gsf);
  adw_preferences_group_add (ADW_PREFERENCES_GROUP (play), row);
  adw_preferences_page_add (ADW_PREFERENCES_PAGE (page), ADW_PREFERENCES_GROUP (play));
  gtk_overlay_set_child (GTK_OVERLAY (overlay), page);
  gtk_overlay_add_overlay (GTK_OVERLAY (overlay), infobar);
  gtk_widget_set_vexpand (overlay, TRUE);
  gtk_box_append (GTK_BOX (box), overlay);
  return box;
}
