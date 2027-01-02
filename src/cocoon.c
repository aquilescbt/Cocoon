/* Cocoon: Android TV in a GNOME window.
 *
 * The window has a GNOME header bar and, below it, a Wayland compositor
 * (Casilda) that Android draws into. Android runs in Cocoon's own engine,
 * cocoonctl (a fork of Waydroid). Video buffers are handed straight to
 * GNOME (GtkGraphicsOffload, in Casilda with the Cocoon patches).
 *
 * Copyright 2027 aquilescbt
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <adwaita.h>
#include <casilda.h>
#include <glib-unix.h>
#include <glib/gi18n.h>
#include <glib/gstdio.h>
#include <locale.h>
#include <signal.h>

#include "cocoon-config.h"
#include "settings/cs-private.h"

#define APP_ID          "io.github.aquilescbt.Cocoon"
#define ENGINE_BIN      "cocoonctl"

/* Evdev key code of the Home key (linux/input-event-codes.h): the Home
 * button sends it to Android, like Alt+H in the patched hwcomposer */
#define KEY_HOMEPAGE 172

/* Android TV images: the Waydroid ATV OTA channels */
#define ATV_OTA_SYSTEM "https://waydroid-atv.github.io/ota/a16-tv/system"
#define ATV_OTA_VENDOR "https://waydroid-atv.github.io/ota/a16-tv/vendor"

typedef enum
{
  STEP_IDLE,
  STEP_CHECKING,
  STEP_STOPPING_OLD,
  STEP_STARTING,
  STEP_PROPS,
  STEP_RESTARTING,
  STEP_RUNNING,
  STEP_STOPPED,
  STEP_FAILED,
  STEP_WELCOME,
  STEP_INSTALLING,
  STEP_QUITTING,
} Step;

/* Properties of the patched hwcomposer (Waydroid ATV) that Cocoon needs */
typedef struct
{
  const char *key;
  const char *value;
  gboolean    restart; /* only read when the session starts */
  gboolean    restore; /* put back on exit (the others do no harm outside Cocoon) */
  gboolean    default_only; /* only when empty: a size chosen in the Settings stays */
} CocoonProp;

static const CocoonProp cocoon_props[] = {
  { "persist.waydroid.decorations",     "none", FALSE, TRUE,  FALSE }, /* Cocoon has its own header bar */
  { "persist.waydroid.fullscreen",      "true", FALSE, TRUE,  FALSE }, /* fill the whole compositor */
  { "persist.waydroid.scale_on_resize", "true", TRUE,  FALSE, FALSE }, /* resize without restarting Android */
  { "persist.waydroid.width",           "1920", TRUE,  FALSE, TRUE  }, /* fixed TV screen, scaled to the window */
  { "persist.waydroid.height",          "1080", TRUE,  FALSE, TRUE  },
};
#define N_PROPS G_N_ELEMENTS (cocoon_props)

typedef struct
{
  GtkApplication *app;
  GtkWindow      *window;
  AdwToolbarView *toolbar;
  AdwStatusPage  *status;
  GtkWidget      *spinner;
  GtkWidget      *retry;
  GtkWidget      *welcome;  /* first-run page: choice and Install button */
  AdwSwitchRow   *gapps;
  GtkWidget      *install;
  GtkWidget      *compositor;
  char           *socket;
  char           *engine;    /* path of cocoonctl */
  GSubprocess    *session;
  Step            step;
  guint           timeout_id;
  guint           quit_timeout_id;
  int             tries;
  gboolean        props_applied;
  gboolean        need_restart;
  gboolean        can_close;
  guint           prop_index;
  char           *saved_values[N_PROPS];
} Cocoon;

static Cocoon cocoon;

static void start_android (void);
static void start_if_stopped (void);
static void show_welcome (const char *problem);
static void spawn_session (gpointer unused);
static void show_full_ui (void);
static void apply_next_prop (void);
static void restore_next_prop (void);
static void stop_for_quit (void);
static void finish_quit (void);

/* Every change of step goes through here: the Home button only works
 * while Android is on screen */
static void
set_step (Step step)
{
  GAction *home;

  cocoon.step = step;
  home = cocoon.app ? g_action_map_lookup_action (G_ACTION_MAP (cocoon.app), "home") : NULL;
  if (home)
    g_simple_action_set_enabled (G_SIMPLE_ACTION (home), step == STEP_RUNNING);
}

/* Log in ~/.cache/cocoon/cocoon.log */

static char *
cache_path (const char *name)
{
  g_autofree char *dir = g_build_filename (g_get_user_cache_dir (), "cocoon", NULL);
  g_mkdir_with_parents (dir, 0700);
  return g_build_filename (dir, name, NULL);
}

static void G_GNUC_PRINTF (1, 2)
cocoon_log (const char *format, ...)
{
  static FILE *log_file;
  g_autofree char *msg = NULL;
  g_autoptr(GDateTime) now = g_date_time_new_now_local ();
  g_autofree char *stamp = g_date_time_format (now, "%H:%M:%S");
  va_list args;

  va_start (args, format);
  msg = g_strdup_vprintf (format, args);
  va_end (args);

  if (!log_file)
    {
      g_autofree char *path = cache_path ("cocoon.log");
      log_file = g_fopen (path, "w");
    }
  if (log_file)
    {
      fprintf (log_file, "%s %s\n", stamp, msg);
      fflush (log_file);
    }
  g_message ("%s", msg);
}

/* Status shown below Android: it is covered once Android appears */

static void
show_status (const char *title,
             const char *description,
             gboolean    busy,
             gboolean    can_retry)
{
  adw_status_page_set_title (cocoon.status, title);
  adw_status_page_set_description (cocoon.status, description);
  gtk_widget_set_visible (cocoon.spinner, busy);
  gtk_widget_set_visible (cocoon.retry, can_retry);
  gtk_widget_set_visible (cocoon.welcome, FALSE);
  /* With Android stopped, clicks go to the button, not to Casilda */
  gtk_widget_set_can_target (cocoon.compositor, !can_retry);
}

static void
clear_timeout (void)
{
  g_clear_handle_id (&cocoon.timeout_id, g_source_remove);
}

static void
fail (const char *title,
      const char *description)
{
  clear_timeout ();
  set_step (STEP_FAILED);
  cocoon_log ("error: %s — %s", title, description);
  show_status (title, description, FALSE, TRUE);
}

/* Engine commands (cocoonctl) */

typedef void (*RunDone) (gboolean ok, const char *out, gpointer data);

typedef struct
{
  RunDone  done;
  gpointer data;
  char    *what;
} RunCtx;

static GSubprocessLauncher *
new_launcher (GSubprocessFlags flags)
{
  GSubprocessLauncher *launcher = g_subprocess_launcher_new (flags);

  /* Android connects to Casilda, not to GNOME */
  g_subprocess_launcher_setenv (launcher, "WAYLAND_DISPLAY", cocoon.socket, TRUE);
  g_subprocess_launcher_unsetenv (launcher, "WAYLAND_SOCKET");
  g_subprocess_launcher_setenv (launcher, "LC_ALL", "C", TRUE);
  return launcher;
}

static void
run_finish (GObject      *object,
            GAsyncResult *result,
            gpointer      user_data)
{
  RunCtx *ctx = user_data;
  GSubprocess *proc = G_SUBPROCESS (object);
  g_autofree char *out = NULL;
  g_autofree char *err = NULL;
  g_autoptr(GError) error = NULL;
  gboolean ok;

  ok = g_subprocess_communicate_utf8_finish (proc, result, &out, &err, &error);
  if (ok)
    ok = g_subprocess_get_successful (proc);
  if (error)
    cocoon_log ("%s: %s", ctx->what, error->message);
  else if (!ok)
    cocoon_log ("%s failed: %s", ctx->what, err ? g_strstrip (err) : "");

  ctx->done (ok, out ? out : "", ctx->data);
  g_free (ctx->what);
  g_free (ctx);
}

static void
run_engine (RunDone              done,
            gpointer             data,
            const char * const  *args)
{
  g_autoptr(GSubprocessLauncher) launcher =
    new_launcher (G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE);
  g_autoptr(GPtrArray) argv = g_ptr_array_new ();
  g_autoptr(GSubprocess) proc = NULL;
  g_autoptr(GError) error = NULL;
  RunCtx *ctx;

  g_ptr_array_add (argv, cocoon.engine);
  for (guint i = 0; args[i]; i++)
    g_ptr_array_add (argv, (gpointer) args[i]);
  g_ptr_array_add (argv, NULL);

  ctx = g_new0 (RunCtx, 1);
  ctx->done = done;
  ctx->data = data;
  ctx->what = g_strjoinv (" ", (char **) argv->pdata + 1);

  proc = g_subprocess_launcher_spawnv (launcher, (const char * const *) argv->pdata, &error);
  if (!proc)
    {
      cocoon_log ("%s: %s", ctx->what, error->message);
      done (FALSE, "", data);
      g_free (ctx->what);
      g_free (ctx);
      return;
    }

  g_subprocess_communicate_utf8_async (proc, NULL, NULL, run_finish, ctx);
}

#define RUN(done, data, ...) run_engine (done, data, (const char *[]) { __VA_ARGS__, NULL })

static void
ignore_result (G_GNUC_UNUSED gboolean    ok,
               G_GNUC_UNUSED const char *out,
               G_GNUC_UNUSED gpointer    data)
{
}

/* "cocoonctl status": the value of a "Key:\tvalue" line */
static char *
status_field (const char *out,
              const char *key)
{
  g_auto(GStrv) lines = g_strsplit (out, "\n", -1);

  for (guint i = 0; lines[i]; i++)
    {
      char *colon = strchr (lines[i], ':');

      if (colon && strncmp (lines[i], key, colon - lines[i]) == 0 && strlen (key) == (gsize) (colon - lines[i]))
        return g_strstrip (g_strdup (colon + 1));
    }
  return NULL;
}

static gboolean
session_running (const char *out)
{
  g_autofree char *session = status_field (out, "Session");
  return session && strcmp (session, "RUNNING") == 0;
}

/* Start-up: status → (stop an old session) → session start → wait →
 * properties → (restart) → show-full-ui */

static void
on_session_exited (GObject      *object,
                   GAsyncResult *result,
                   G_GNUC_UNUSED gpointer user_data)
{
  GSubprocess *proc = G_SUBPROCESS (object);

  g_subprocess_wait_finish (proc, result, NULL);

  if (proc != cocoon.session)
    {
      g_object_unref (proc);
      return;
    }

  cocoon_log ("the Android session ended");
  cs_model_session_changed ();
  g_clear_object (&cocoon.session);
  g_object_unref (proc);

  switch (cocoon.step)
    {
    case STEP_QUITTING:
      finish_quit ();
      break;

    case STEP_RESTARTING:
      clear_timeout ();
      cocoon.timeout_id = g_timeout_add_seconds_once (2, spawn_session, NULL);
      break;

    case STEP_FAILED:
    case STEP_CHECKING:
    case STEP_STOPPING_OLD:
    case STEP_WELCOME:
    case STEP_INSTALLING:
      break;

    default:
      clear_timeout ();
      set_step (STEP_STOPPED);
      show_status (_("Cocoon Has Stopped"),
                   _("The Cocoon session ended. The log is in ~/.cache/cocoon."),
                   FALSE, TRUE);
      break;
    }
}

static void poll_session (gpointer unused);

static void
on_poll_status (gboolean    ok,
                const char *out,
                G_GNUC_UNUSED gpointer data)
{
  if (cocoon.step != STEP_STARTING)
    return;

  if (ok && session_running (out))
    {
      g_autofree char *display = status_field (out, "Wayland display");

      cocoon_log ("session running (Wayland display: %s)", display ? display : "?");
      cs_model_session_changed ();
      if (cocoon.props_applied)
        show_full_ui ();
      else
        {
          set_step (STEP_PROPS);
          cocoon.prop_index = 0;
          cocoon.need_restart = FALSE;
          show_status (_("Preparing Cocoon…"), "", TRUE, FALSE);
          apply_next_prop ();
        }
      return;
    }

  if (++cocoon.tries > 120)
    {
      fail (_("Cocoon Did Not Start"),
            _("The Cocoon session did not start within two minutes. The log is in ~/.cache/cocoon/session.log."));
      return;
    }

  cocoon.timeout_id = g_timeout_add_seconds_once (1, poll_session, NULL);
}

static void
poll_session (G_GNUC_UNUSED gpointer unused)
{
  cocoon.timeout_id = 0;
  RUN (on_poll_status, NULL, "status");
}

static void
spawn_session (G_GNUC_UNUSED gpointer unused)
{
  g_autoptr(GSubprocessLauncher) launcher =
    new_launcher (G_SUBPROCESS_FLAGS_STDERR_MERGE);
  g_autofree char *log_path = cache_path ("session.log");
  g_autoptr(GError) error = NULL;

  cocoon.timeout_id = 0;
  set_step (STEP_STARTING);
  cocoon.tries = 0;
  show_status (_("Starting Cocoon…"), _("This can take a while the first time."), TRUE, FALSE);
  cocoon_log ("cocoonctl session start (WAYLAND_DISPLAY=%s)", cocoon.socket);

  g_subprocess_launcher_set_stdout_file_path (launcher, log_path);
  cocoon.session = g_subprocess_launcher_spawn (launcher, &error, cocoon.engine, "session", "start", NULL);
  if (!cocoon.session)
    {
      fail (_("Could Not Start Cocoon"), error->message);
      return;
    }

  g_subprocess_wait_async (cocoon.session, NULL, on_session_exited, g_object_ref (cocoon.session));
  cocoon.timeout_id = g_timeout_add_seconds_once (2, poll_session, NULL);
}

static void
on_old_session_stopped (G_GNUC_UNUSED gboolean    ok,
                        G_GNUC_UNUSED const char *out,
                        G_GNUC_UNUSED gpointer    data)
{
  if (cocoon.step == STEP_STOPPING_OLD)
    cocoon.timeout_id = g_timeout_add_seconds_once (2, spawn_session, NULL);
}

/* First-run page (like Tangram's): without Android TV installed, Cocoon
 * offers to install it. The engine downloads the Waydroid ATV images from
 * the project's OTA channels, unless Waydroid already has them: then they
 * are moved over, with the user's Android data, and nothing is downloaded. */

static GSubprocess      *install_proc;
static GDataInputStream *install_out;

#define OLD_IMAGES "/var/lib/waydroid/images"

/* Once Android TV runs in Cocoon, what is left of Waydroid goes: the
 * configuration of the removed waydroid package and /var/lib/waydroid
 * (never while something is mounted there, and never crossing into
 * another file system) */
#define CLEAN_OLD_WAYDROID                                                      \
  "echo 'Removing what is left of Waydroid'; "                                  \
  "{ dpkg --purge waydroid >/dev/null 2>&1 || true; } && "                      \
  "if ! grep -q ' /var/lib/waydroid' /proc/mounts; then "                       \
  "rm -rf --one-file-system /var/lib/waydroid; fi"

/* Android TV installed earlier with the waydroid package */
static gboolean
has_old_waydroid (void)
{
  return g_file_test (OLD_IMAGES "/system.img", G_FILE_TEST_EXISTS) &&
         g_file_test (OLD_IMAGES "/vendor.img", G_FILE_TEST_EXISTS) &&
         !g_file_test ("/var/lib/cocoon/images/system.img", G_FILE_TEST_EXISTS);
}

/* With or without Google Play, as the Waydroid install was: switching would
 * download the system image again */
static void
follow_old_variant (void)
{
  g_autoptr(GKeyFile) kf = g_key_file_new ();
  g_autofree char *ota = NULL;

  if (!g_key_file_load_from_file (kf, "/var/lib/waydroid/waydroid.cfg", G_KEY_FILE_NONE, NULL))
    return;
  ota = g_key_file_get_string (kf, "waydroid", "system_ota", NULL);
  if (ota && strstr (ota, "/VANILLA.json"))
    adw_switch_row_set_active (cocoon.gapps, FALSE);
  else if (ota && strstr (ota, "/GAPPS.json"))
    adw_switch_row_set_active (cocoon.gapps, TRUE);
}

static void
show_welcome (const char *problem)
{
  clear_timeout ();
  if (!problem && has_old_waydroid ())
    follow_old_variant ();
  set_step (STEP_WELCOME);
  adw_status_page_set_title (cocoon.status, problem ? problem : _("Welcome to Cocoon"));
  adw_status_page_set_description (cocoon.status,
    problem ? _("You can try again. The log is in ~/.cache/cocoon/install.log.")
            : has_old_waydroid ()
            ? _("Android TV from Waydroid was found. Cocoon moves it over, with your apps, "
                "so nothing is downloaded again.")
            : _("To get started, install Cocoon. The Android TV system is downloaded once, "
                "so this can take a few minutes."));
  gtk_widget_set_visible (cocoon.spinner, FALSE);
  gtk_widget_set_visible (cocoon.retry, FALSE);
  gtk_widget_set_visible (cocoon.welcome, TRUE);
  gtk_widget_set_sensitive (cocoon.welcome, TRUE);
  gtk_widget_set_can_target (cocoon.compositor, FALSE);
}

static void read_install_line (void);

static void
on_install_line (GObject      *object,
                 GAsyncResult *result,
                 G_GNUC_UNUSED gpointer data)
{
  g_autofree char *line = NULL;
  gsize len = 0;

  line = g_data_input_stream_read_upto_finish (G_DATA_INPUT_STREAM (object), result, &len, NULL);
  if (!line)
    return; /* end of output */

  /* skip the separator (\r of progress bars, or \n) */
  g_input_stream_skip (G_INPUT_STREAM (object), 1, NULL, NULL);
  g_strstrip (line);
  if (*line && cocoon.step == STEP_INSTALLING)
    {
      static FILE *log_file;

      adw_status_page_set_description (cocoon.status, line);
      if (!log_file)
        {
          g_autofree char *path = cache_path ("install.log");
          log_file = g_fopen (path, "w");
        }
      if (log_file)
        {
          fprintf (log_file, "%s\n", line);
          fflush (log_file);
        }
    }
  read_install_line ();
}

static void
read_install_line (void)
{
  if (install_out)
    g_data_input_stream_read_upto_async (install_out, "\r\n", 2, G_PRIORITY_DEFAULT, NULL,
                                         on_install_line, NULL);
}

static void
on_install_exited (GObject      *object,
                   GAsyncResult *result,
                   G_GNUC_UNUSED gpointer data)
{
  GSubprocess *proc = G_SUBPROCESS (object);
  int status;

  g_subprocess_wait_finish (proc, result, NULL);
  status = g_subprocess_get_if_exited (proc) ? g_subprocess_get_exit_status (proc) : -1;
  g_clear_object (&install_proc);
  g_clear_object (&install_out);
  g_object_unref (proc);
  cocoon_log ("installation finished (exit code %d)", status);

  if (cocoon.step != STEP_INSTALLING)
    return;
  if (status == 0)
    start_android ();
  else if (status == 126 || status == 127)
    show_welcome (_("The Installation Was Cancelled")); /* pkexec: password refused or dialog cancelled */
  else
    show_welcome (_("The Installation Did Not Finish"));
}

static void
on_install_clicked (G_GNUC_UNUSED GtkButton *button,
                    G_GNUC_UNUSED gpointer   data)
{
  g_autoptr(GError) error = NULL;
  g_autofree char *engine = g_find_program_in_path (ENGINE_BIN);
  g_autofree char *import = NULL;
  g_autofree char *script = NULL;
  const char *pkexec = g_getenv ("COCOON_PKEXEC") ? g_getenv ("COCOON_PKEXEC") : "pkexec";
  const char *variant = adw_switch_row_get_active (cocoon.gapps) ? "GAPPS" : "VANILLA";

  if (!engine)
    {
      show_welcome (_("Cocoon Is Not Installed Correctly"));
      return;
    }

  /* Images and configuration of an earlier Waydroid install: with the same
   * download dates in cocoon.cfg, init finds them up to date. The overlay
   * (extensions) and the Android data (apps, accounts) follow, if Cocoon has
   * none yet. */
  if (has_old_waydroid ())
    {
      g_autofree char *old_data = g_build_filename (g_get_user_data_dir (), "waydroid", NULL);
      g_autofree char *new_data = g_build_filename (g_get_user_data_dir (), "cocoon", NULL);
      g_autofree char *q_old = g_shell_quote (old_data);
      g_autofree char *q_new = g_shell_quote (new_data);

      import = g_strdup_printf (
        "echo 'Moving Android TV from Waydroid' && mkdir -p /var/lib/cocoon/images && "
        "mv " OLD_IMAGES "/system.img " OLD_IMAGES "/vendor.img /var/lib/cocoon/images/ && "
        "{ [ ! -f /var/lib/waydroid/waydroid.cfg ] || [ -e /var/lib/cocoon/cocoon.cfg ] || "
        "cp /var/lib/waydroid/waydroid.cfg /var/lib/cocoon/cocoon.cfg; } && "
        /* extensions (GApps, Widevine, ARM translation) and hand-made changes */
        "for d in overlay overlay_rw; do [ ! -d /var/lib/waydroid/$d ] || [ -e /var/lib/cocoon/$d ] || "
        "mv /var/lib/waydroid/$d /var/lib/cocoon/$d || exit 1; done && "
        "{ [ ! -d %s ] || [ -e %s ] || mv %s %s; } && ",
        q_old, q_new, q_old, q_new);
    }

  /* init and upgrade as administrator, with a single password prompt */
  script = g_strdup_printf ("%s'%s' init -f -c %s -v %s -r lineage -s %s && '%s' upgrade%s",
                            import ? import : "", engine, ATV_OTA_SYSTEM, ATV_OTA_VENDOR,
                            variant, engine, import ? " && " CLEAN_OLD_WAYDROID : "");
  cocoon_log ("installing Android TV (%s): %s", variant, script);

  install_proc = g_subprocess_new (G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_MERGE,
                                   &error, pkexec, "/bin/sh", "-c", script, NULL);
  if (!install_proc)
    {
      show_welcome (_("Could Not Start the Installation"));
      cocoon_log ("%s", error->message);
      return;
    }

  set_step (STEP_INSTALLING);
  adw_status_page_set_title (cocoon.status, _("Installing Cocoon…"));
  adw_status_page_set_description (cocoon.status, _("Type your password when the system asks for it."));
  gtk_widget_set_visible (cocoon.welcome, FALSE);
  gtk_widget_set_visible (cocoon.spinner, TRUE);

  install_out = g_data_input_stream_new (g_subprocess_get_stdout_pipe (install_proc));
  read_install_line ();
  g_subprocess_wait_async (install_proc, NULL, on_install_exited, g_object_ref (install_proc));
}

static void
on_first_status (gboolean    ok,
                 const char *out,
                 G_GNUC_UNUSED gpointer data)
{
  if (cocoon.step != STEP_CHECKING)
    return;

  if (strstr (out, "not initialized") || strstr (out, "NOT INITIALIZED"))
    {
      show_welcome (NULL);
      return;
    }

  if (!ok)
    {
      fail (_("Could Not Talk to the Cocoon Service"),
            _("The “cocoonctl status” command failed. The log is in ~/.cache/cocoon."));
      return;
    }

  if (session_running (out))
    {
      /* A session open on the desktop: move it into Cocoon */
      set_step (STEP_STOPPING_OLD);
      show_status (_("Closing the Session That Was Already Open…"), "", TRUE, FALSE);
      RUN (on_old_session_stopped, NULL, "session", "stop");
      return;
    }

  spawn_session (NULL);
}

static void
start_android (void)
{
  clear_timeout ();
  g_clear_pointer (&cocoon.engine, g_free);
  cocoon.engine = g_find_program_in_path (ENGINE_BIN);
  cocoon.props_applied = FALSE;

  if (!cocoon.engine)
    {
      fail (_("Cocoon Is Not Installed Correctly"),
            _("The cocoonctl command is missing. Reinstall the cocoon package."));
      return;
    }

  set_step (STEP_CHECKING);
  show_status (_("Starting Cocoon…"), "", TRUE, FALSE);
  RUN (on_first_status, NULL, "status");
}

/* Properties: the previous values are saved once (even if Cocoon does not
 * exit cleanly) and put back on exit */

static char *
saved_props_path (void)
{
  g_autofree char *dir = g_build_filename (g_get_user_config_dir (), "cocoon", NULL);
  g_autofree char *old = g_build_filename (dir, "propriedades-antes-do-cocoon.ini", NULL);
  char *path;

  g_mkdir_with_parents (dir, 0700);
  path = g_build_filename (dir, "properties-before-cocoon.ini", NULL);
  /* file name used by the first test builds */
  if (g_file_test (old, G_FILE_TEST_EXISTS) && !g_file_test (path, G_FILE_TEST_EXISTS))
    g_rename (old, path);
  return path;
}

#define SAVED_GROUP "before"

static void
on_prop_set (gboolean ok,
             G_GNUC_UNUSED const char *out,
             G_GNUC_UNUSED gpointer data)
{
  if (cocoon.step != STEP_PROPS)
    return;
  if (!ok)
    cocoon_log ("could not change %s", cocoon_props[cocoon.prop_index].key);
  cocoon.prop_index++;
  apply_next_prop ();
}

static gboolean
is_positive_number (const char *value)
{
  guint64 n = 0;

  return g_ascii_string_to_unsigned (value, 10, 1, 9999, &n, NULL);
}

static void
on_prop_get (gboolean    ok,
             const char *out,
             G_GNUC_UNUSED gpointer data)
{
  const CocoonProp *prop = &cocoon_props[cocoon.prop_index];
  g_autofree char *value = g_strstrip (g_strdup (out));

  if (cocoon.step != STEP_PROPS)
    return;

  if (!ok)
    g_clear_pointer (&value, g_free);

  g_free (cocoon.saved_values[cocoon.prop_index]);
  cocoon.saved_values[cocoon.prop_index] = g_strdup (value ? value : "");

  if (value && (strcmp (value, prop->value) == 0 ||
                (prop->default_only && is_positive_number (value))))
    {
      cocoon.prop_index++;
      apply_next_prop ();
      return;
    }

  cocoon_log ("%s: \"%s\" → \"%s\"", prop->key, value ? value : "", prop->value);
  if (prop->restart)
    cocoon.need_restart = TRUE;
  RUN (on_prop_set, NULL, "prop", "set", prop->key, prop->value);
}

static void
on_restart_stop (G_GNUC_UNUSED gboolean    ok,
                 G_GNUC_UNUSED const char *out,
                 G_GNUC_UNUSED gpointer    data)
{
  /* on_session_exited starts it again */
}

static void
apply_next_prop (void)
{
  if (cocoon.prop_index < N_PROPS)
    {
      RUN (on_prop_get, NULL, "prop", "get", cocoon_props[cocoon.prop_index].key);
      return;
    }

  /* All checked: save the previous values, unless already saved */
  {
    g_autofree char *path = saved_props_path ();

    if (!g_file_test (path, G_FILE_TEST_EXISTS))
      {
        g_autoptr(GKeyFile) kf = g_key_file_new ();

        for (guint i = 0; i < N_PROPS; i++)
          if (cocoon_props[i].restore)
            g_key_file_set_string (kf, SAVED_GROUP, cocoon_props[i].key,
                                   cocoon.saved_values[i] ? cocoon.saved_values[i] : "");
        g_key_file_save_to_file (kf, path, NULL);
      }
  }

  cocoon.props_applied = TRUE;

  if (cocoon.need_restart && cocoon.session)
    {
      cocoon_log ("restarting the session so that Android gets the TV screen size");
      set_step (STEP_RESTARTING);
      show_status (_("Restarting Cocoon…"),
                   _("Only the first time: the screen becomes 1920×1080."), TRUE, FALSE);
      RUN (on_restart_stop, NULL, "session", "stop");
      return;
    }

  show_full_ui ();
}

/* The Android TV images start media at 20 of 25 and Android lowers the
 * sound before GNOME gets it, so Android sounded quieter than the rest of
 * the desktop. Once, Cocoon puts it at the top (the container service does
 * it, no password): from then on only the GNOME volume counts. */
static void
on_media_volume (gboolean    ok,
                 const char *out,
                 G_GNUC_UNUSED gpointer data)
{
  g_autofree char *dir = g_build_filename (g_get_user_config_dir (), "cocoon", NULL);
  g_autofree char *flag = g_build_filename (dir, "media-volume-at-top", NULL);
  g_autofree char *level = g_strstrip (g_strdup (out));

  if (!ok)
    return; /* tried again next time */
  g_mkdir_with_parents (dir, 0700);
  g_file_set_contents (flag, level, -1, NULL);
  cocoon_log ("Android media volume at the top (%s)", level);
}

static void
media_volume_once (G_GNUC_UNUSED gpointer data)
{
  g_autofree char *flag = g_build_filename (g_get_user_config_dir (), "cocoon",
                                            "media-volume-at-top", NULL);

  if (cocoon.step != STEP_RUNNING || g_file_test (flag, G_FILE_TEST_EXISTS))
    return;
  RUN (on_media_volume, NULL, "media-volume", "max");
}

/* Screen kept on while Android plays, as by a video player: GNOME only sees
 * the keyboard and the mouse, so while a film plays untouched it dimmed and
 * then blanked the screen. Every half minute Cocoon asks the engine whether
 * Android plays something (a video keeping Android's screen on, or media
 * playing), and holds an idle inhibitor only then, with the window shown. */
#define PLAYING_CHECK_SECONDS 30

static guint inhibit_cookie;
static gboolean screen_kept_on;

static gboolean
window_shown (void)
{
  GdkSurface *surface;

  if (!cocoon.window || !gtk_widget_get_mapped (GTK_WIDGET (cocoon.window)))
    return FALSE;
  surface = gtk_native_get_surface (GTK_NATIVE (cocoon.window));
  return !(GDK_IS_TOPLEVEL (surface) &&
           (gdk_toplevel_get_state (GDK_TOPLEVEL (surface)) &
            (GDK_TOPLEVEL_STATE_MINIMIZED | GDK_TOPLEVEL_STATE_SUSPENDED)));
}

static void
keep_screen_on (gboolean on)
{
  if (on && !inhibit_cookie && cocoon.window)
    inhibit_cookie = gtk_application_inhibit (cocoon.app, cocoon.window,
                                              GTK_APPLICATION_INHIBIT_IDLE,
                                              _("Android is playing"));
  else if (!on && inhibit_cookie)
    {
      gtk_application_uninhibit (cocoon.app, inhibit_cookie);
      inhibit_cookie = 0;
    }

  if (on != screen_kept_on)
    {
      screen_kept_on = on;
      if (on)
        cocoon_log ("Android is playing: keeping the screen on (%s)",
                    inhibit_cookie ? "idle inhibited" : "no session manager answered");
      else
        cocoon_log ("Android is not playing: the screen may dim again");
    }
}

static void
on_media_playing (gboolean    ok,
                  const char *out,
                  G_GNUC_UNUSED gpointer data)
{
  g_autofree char *text = g_strstrip (g_strdup (out));
  const char *last = strrchr (text, '\n') ? strrchr (text, '\n') + 1 : text;

  keep_screen_on (ok && cocoon.step == STEP_RUNNING && window_shown () &&
                  g_str_equal (last, "yes"));
}

static gboolean
check_playing (G_GNUC_UNUSED gpointer data)
{
  if (cocoon.step != STEP_RUNNING || !window_shown ())
    keep_screen_on (FALSE);
  else
    RUN (on_media_playing, NULL, "media-playing");
  return G_SOURCE_CONTINUE;
}

static void
show_full_ui (void)
{
  clear_timeout ();
  set_step (STEP_RUNNING);
  show_status (_("Opening Cocoon…"), "", TRUE, FALSE);
  cocoon_log ("cocoonctl show-full-ui");
  RUN (ignore_result, NULL, "show-full-ui");
  g_timeout_add_seconds_once (20, media_volume_once, NULL);
  gtk_widget_grab_focus (cocoon.compositor);
}

/* Quitting: put the properties back (unless someone changed them in the
 * meantime), stop the session, and only then close */

static guint restore_index;
static gboolean restore_ok;
static GKeyFile *restore_kf;

static void
on_restore_set (gboolean ok,
                G_GNUC_UNUSED const char *out,
                G_GNUC_UNUSED gpointer data)
{
  if (!ok)
    restore_ok = FALSE;
  restore_index++;
  restore_next_prop ();
}

static void
on_restore_get (gboolean    ok,
                const char *out,
                G_GNUC_UNUSED gpointer data)
{
  const CocoonProp *prop = &cocoon_props[restore_index];
  g_autofree char *current = g_strstrip (g_strdup (out));
  g_autofree char *before = g_key_file_get_string (restore_kf, SAVED_GROUP, prop->key, NULL);

  /* Only if it still has Cocoon's value: if it was changed in the settings, keep it */
  if (ok && before && strcmp (current, prop->value) == 0 && strcmp (before, prop->value) != 0)
    {
      cocoon_log ("restoring %s = \"%s\"", prop->key, before);
      RUN (on_restore_set, NULL, "prop", "set", prop->key, before);
      return;
    }

  if (!ok)
    restore_ok = FALSE;
  restore_index++;
  restore_next_prop ();
}

static void
restore_next_prop (void)
{
  while (restore_index < N_PROPS && !cocoon_props[restore_index].restore)
    restore_index++;

  if (restore_kf && restore_index < N_PROPS)
    {
      RUN (on_restore_get, NULL, "prop", "get", cocoon_props[restore_index].key);
      return;
    }

  if (restore_kf && restore_ok)
    {
      g_autofree char *path = saved_props_path ();
      g_unlink (path);
    }
  g_clear_pointer (&restore_kf, g_key_file_unref);
  stop_for_quit ();
}

static void
stop_for_quit (void)
{
  if (!cocoon.session)
    {
      finish_quit ();
      return;
    }
  cocoon_log ("cocoonctl session stop");
  RUN (ignore_result, NULL, "session", "stop");
}

static void
finish_quit (void)
{
  g_clear_handle_id (&cocoon.quit_timeout_id, g_source_remove);
  if (cocoon.can_close)
    return;
  cocoon.can_close = TRUE;
  cocoon_log ("closing");
  /* destroy, not close: with a dialog open, close would only close the dialog */
  if (cocoon.window)
    gtk_window_destroy (cocoon.window);
}

static void
on_quit_timeout (G_GNUC_UNUSED gpointer data)
{
  cocoon.quit_timeout_id = 0;
  cocoon_log ("the session did not stop in time: closing anyway");
  if (cocoon.session)
    g_subprocess_force_exit (cocoon.session);
  finish_quit ();
}

static void
begin_quit (void)
{
  g_autofree char *path = NULL;

  if (cocoon.can_close || cocoon.step == STEP_QUITTING)
    return;

  clear_timeout ();
  set_step (STEP_QUITTING);
  keep_screen_on (FALSE);
  show_status (_("Shutting Down Cocoon…"), "", TRUE, FALSE);
  gtk_widget_set_can_target (cocoon.compositor, FALSE);
  cocoon.quit_timeout_id = g_timeout_add_seconds_once (25, on_quit_timeout, NULL);

  path = saved_props_path ();
  restore_index = 0;
  restore_ok = TRUE;
  g_clear_pointer (&restore_kf, g_key_file_unref);

  if (cocoon.session && cocoon.props_applied && g_file_test (path, G_FILE_TEST_EXISTS))
    {
      restore_kf = g_key_file_new ();
      if (!g_key_file_load_from_file (restore_kf, path, G_KEY_FILE_NONE, NULL))
        g_clear_pointer (&restore_kf, g_key_file_unref);
    }

  restore_next_prop ();
}

static gboolean
on_close_request (G_GNUC_UNUSED GtkWindow *window,
                  G_GNUC_UNUSED gpointer   data)
{
  if (cocoon.can_close)
    return FALSE;
  begin_quit ();
  return TRUE;
}

static gboolean
on_unix_signal (G_GNUC_UNUSED gpointer data)
{
  if (cocoon.window)
    begin_quit ();
  else
    g_application_quit (G_APPLICATION (cocoon.app));
  return G_SOURCE_CONTINUE;
}

/* Menu actions and shortcuts */

static void
toggle_fullscreen (void)
{
  if (gtk_window_is_fullscreen (cocoon.window))
    gtk_window_unfullscreen (cocoon.window);
  else
    gtk_window_fullscreen (cocoon.window);
}

static void
on_fullscreened (GtkWindow *window,
                 G_GNUC_UNUSED GParamSpec *pspec,
                 G_GNUC_UNUSED gpointer    data)
{
  gboolean fullscreen = gtk_window_is_fullscreen (window);
  GAction *action = g_action_map_lookup_action (G_ACTION_MAP (cocoon.app), "fullscreen");

  adw_toolbar_view_set_reveal_top_bars (cocoon.toolbar, !fullscreen);
  if (action)
    g_simple_action_set_state (G_SIMPLE_ACTION (action), g_variant_new_boolean (fullscreen));
}

static void
change_fullscreen (G_GNUC_UNUSED GSimpleAction *action,
                   GVariant                    *state,
                   G_GNUC_UNUSED gpointer       data)
{
  if (!cocoon.window)
    return;
  /* the action state follows in on_fullscreened */
  if (g_variant_get_boolean (state))
    gtk_window_fullscreen (cocoon.window);
  else
    gtk_window_unfullscreen (cocoon.window);
}

/* Settings (⋮): a dialog inside the window, like Tangram's. They are part
 * of Cocoon (src/settings), so they open at once. */

static AdwDialog *settings_dialog;

static void
on_settings_closed (AdwDialog *dialog,
                    G_GNUC_UNUSED gpointer data)
{
  if (settings_dialog == dialog)
    settings_dialog = NULL;
  if (cocoon.compositor)
    gtk_widget_grab_focus (cocoon.compositor);
}

/* "Start" in the Settings, and anything there that needs Android running */
static void
settings_start_android (G_GNUC_UNUSED gpointer data)
{
  start_if_stopped ();
}

static void
open_settings (void)
{
  gint64 start;

  if (!cocoon.window)
    return;
  gtk_window_present (cocoon.window);
  if (settings_dialog)
    {
      adw_dialog_present (settings_dialog, GTK_WIDGET (cocoon.window));
      return;
    }
  start = g_get_monotonic_time ();
  settings_dialog = ADW_DIALOG (cs_settings_dialog_new ());
  g_signal_connect (settings_dialog, "closed", G_CALLBACK (on_settings_closed), NULL);
  cocoon_log ("settings opened (built in %.0f ms)", (g_get_monotonic_time () - start) / 1000.0);
  adw_dialog_present (settings_dialog, GTK_WIDGET (cocoon.window));
}

/* Shortcuts in Tangram's style: GTK's classic shortcuts window, with the
 * keys on the left and the groups in columns */

static GtkWindow *shortcuts_window;

G_GNUC_BEGIN_IGNORE_DEPRECATIONS

static void
add_shortcut (GtkShortcutsGroup *group,
              const char        *title,
              const char        *subtitle,
              const char        *accelerator)
{
  GtkShortcutsShortcut *shortcut = g_object_new (GTK_TYPE_SHORTCUTS_SHORTCUT,
                                                 "title", title,
                                                 "subtitle", subtitle,
                                                 "accelerator", accelerator,
                                                 NULL);
  gtk_shortcuts_group_add_shortcut (group, shortcut);
}

static GtkShortcutsGroup *
new_group (GtkShortcutsSection *section,
           const char          *title)
{
  GtkShortcutsGroup *group = g_object_new (GTK_TYPE_SHORTCUTS_GROUP, "title", title, NULL);
  gtk_shortcuts_section_add_group (section, group);
  return group;
}

static void
show_shortcuts (void)
{
  if (!shortcuts_window)
    {
      GtkShortcutsSection *section = g_object_new (GTK_TYPE_SHORTCUTS_SECTION,
                                                   "section-name", "cocoon",
                                                   "max-height", 10,
                                                   NULL);
      GtkShortcutsGroup *group;

      group = new_group (section, _("Navigation"));
      add_shortcut (group, _("Go to the home screen"), _("Change it with persist.waydroid.home_key"), "<Alt>h");
      add_shortcut (group, _("Go back to the previous screen"), NULL, "Escape");
      add_shortcut (group, _("Move between options"), NULL, "Up Down Left Right");
      add_shortcut (group, _("Choose the option"), NULL, "Return");

      group = new_group (section, _("Window"));
      add_shortcut (group, _("Fullscreen"), NULL, "F11");
      add_shortcut (group, _("Open the settings"), NULL, "<Control>comma");

      group = new_group (section, _("General"));
      add_shortcut (group, _("Quit"), NULL, "<Control>q");
      add_shortcut (group, _("Shortcuts"), NULL, "<Control>question");

      shortcuts_window = g_object_new (GTK_TYPE_SHORTCUTS_WINDOW, "modal", TRUE, NULL);
      gtk_shortcuts_window_add_section (GTK_SHORTCUTS_WINDOW (shortcuts_window), section);
      g_object_add_weak_pointer (G_OBJECT (shortcuts_window), (gpointer *) &shortcuts_window);
      gtk_window_set_transient_for (shortcuts_window, cocoon.window);
      gtk_window_set_hide_on_close (shortcuts_window, FALSE);
    }
  gtk_window_present (shortcuts_window);
}

G_GNUC_END_IGNORE_DEPRECATIONS

/* About → Troubleshooting: versions and the end of the log, in English,
 * to copy or save and send to whoever is helping */

static const char *
step_name (Step step)
{
  static const char *names[] = {
    "idle", "checking", "stopping the old session", "starting", "setting properties",
    "restarting", "running", "stopped", "error", "first-run page", "installing", "quitting",
  };
  return step < G_N_ELEMENTS (names) ? names[step] : "?";
}

static char *
command_output (const char *program, const char *arg)
{
  g_autofree char *path = g_find_program_in_path (program);
  g_autofree char *out = NULL;

  if (!path)
    return g_strdup ("not installed");
  if (!g_spawn_sync (NULL, (char *[]) { path, (char *) arg, NULL }, NULL, G_SPAWN_STDERR_TO_DEV_NULL,
                     NULL, NULL, &out, NULL, NULL, NULL) || !out)
    return g_strdup ("?");
  return g_strdup (g_strstrip (out));
}

static char *
debug_info (void)
{
  GString *info = g_string_new (NULL);
  g_autofree char *engine = command_output (ENGINE_BIN, "--version");
  g_autofree char *log_path = cache_path ("cocoon.log");
  g_autofree char *log = NULL;
  const char *offload = g_getenv ("CASILDA_OFFLOAD");
  GskRenderer *renderer = cocoon.window ? gtk_native_get_renderer (GTK_NATIVE (cocoon.window)) : NULL;

  g_string_append_printf (info, "Cocoon %s\n", COCOON_VERSION);
  g_string_append_printf (info, "Casilda %s (with graphics offload)\n", COCOON_CASILDA_VERSION);
  g_string_append_printf (info, "wlroots %s\n", WLROOTS_VERSION);
  g_string_append_printf (info, "Adw %u.%u.%u\n", adw_get_major_version (), adw_get_minor_version (), adw_get_micro_version ());
  g_string_append_printf (info, "GTK %u.%u.%u\n", gtk_get_major_version (), gtk_get_minor_version (), gtk_get_micro_version ());
  g_string_append_printf (info, "GLib %u.%u.%u\n", glib_major_version, glib_minor_version, glib_micro_version);
  g_string_append_printf (info, "Engine (cocoonctl, Waydroid fork) %s\n", engine);
  g_string_append_printf (info, "\nRenderer: %s\n", renderer ? G_OBJECT_TYPE_NAME (renderer) : "?");
  g_string_append_printf (info, "Graphics offload: %s\n", offload ? offload : "auto");
  g_string_append_printf (info, "Android socket: %s\n", cocoon.socket);
  g_string_append_printf (info, "State: %s\n", step_name (cocoon.step));
  g_string_append_printf (info, "Language: %s\n", g_getenv ("LANG") ? g_getenv ("LANG") : "?");

  if (g_file_get_contents (log_path, &log, NULL, NULL))
    {
      g_auto(GStrv) lines = g_strsplit (log, "\n", -1);
      guint n = g_strv_length (lines);
      guint first = n > 41 ? n - 41 : 0;

      g_string_append (info, "\nLast lines of ~/.cache/cocoon/cocoon.log:\n");
      for (guint i = first; i < n; i++)
        if (*lines[i])
          g_string_append_printf (info, "%s\n", lines[i]);
    }

  return g_string_free (info, FALSE);
}

static void
show_about (void)
{
  AdwDialog *about = adw_about_dialog_new ();
  AdwAboutDialog *a = ADW_ABOUT_DIALOG (about);
  g_autofree char *info = debug_info ();

  adw_about_dialog_set_application_name (a, "Cocoon");
  adw_about_dialog_set_application_icon (a, APP_ID);
  adw_about_dialog_set_version (a, COCOON_VERSION);
  adw_about_dialog_set_developer_name (a, "aquilescbt");
  adw_about_dialog_set_website (a, "https://github.com/aquilescbt");
  adw_about_dialog_set_debug_info (a, info);
  adw_about_dialog_set_debug_info_filename (a, "cocoon-debug-info.txt");
  adw_about_dialog_set_developers (a, (const char *[]) { "aquilescbt https://github.com/aquilescbt", NULL });
  adw_about_dialog_set_designers (a, (const char *[]) { "aquilescbt https://github.com/aquilescbt", NULL });
  adw_about_dialog_set_artists (a, (const char *[]) { "aquilescbt https://github.com/aquilescbt", NULL });
  /* TRANSLATORS: your name, shown in About → Credits */
  adw_about_dialog_set_translator_credits (a, _("translator-credits"));
  adw_about_dialog_add_credit_section (a, _("Design inspired by"), (const char *[]) {
    "Tangram (Sonny Piers) https://github.com/sonnyp/Tangram",
    NULL });
  adw_about_dialog_add_credit_section (a, _("Based on"), (const char *[]) {
    "Waydroid https://waydro.id",
    "Waydroid Android TV https://github.com/WayDroid-ATV/waydroid-androidtv-builds",
    "Casilda https://gitlab.gnome.org/jpu/casilda",
    "Waydroid Helper https://github.com/ayasa520/waydroid-helper",
    "wlroots https://gitlab.freedesktop.org/wlroots/wlroots",
    NULL });
  adw_about_dialog_set_copyright (a, "© 2027 aquilescbt");
  adw_about_dialog_set_license_type (a, GTK_LICENSE_GPL_3_0);
  adw_about_dialog_add_legal_section (a, "Casilda", _("© Juan Pablo Ugarte, with changes for Cocoon"),
                                      GTK_LICENSE_LGPL_2_1_ONLY, NULL);
  adw_about_dialog_add_legal_section (a, "wlroots", _("© the wlroots authors"), GTK_LICENSE_MIT_X11, NULL);
  adw_about_dialog_add_legal_section (a, _("Android engine (Waydroid)"),
                                      _("© the Waydroid authors, with changes for Cocoon"),
                                      GTK_LICENSE_GPL_3_0, NULL);
  adw_about_dialog_add_legal_section (a, _("Android display driver (Waydroid hwcomposer)"),
                                      _("© the Waydroid authors, with changes for Cocoon"),
                                      GTK_LICENSE_APACHE_2_0, NULL);
  adw_about_dialog_add_legal_section (a, _("Settings (Waydroid Helper)"), "© 2024 rikka",
                                      GTK_LICENSE_GPL_3_0, NULL);

  adw_dialog_present (about, GTK_WIDGET (cocoon.window));
}

#define SIMPLE_ACTION(name, fn)                                  \
  static void                                                    \
  action_##name (G_GNUC_UNUSED GSimpleAction *action,            \
                 G_GNUC_UNUSED GVariant      *param,             \
                 G_GNUC_UNUSED gpointer       data)              \
  {                                                              \
    fn ();                                                       \
  }

static void quit_app (void) { if (cocoon.window) begin_quit (); }

static void
start_if_stopped (void)
{
  if (cocoon.step == STEP_IDLE || cocoon.step == STEP_STOPPED || cocoon.step == STEP_FAILED ||
      cocoon.step == STEP_WELCOME)
    start_android ();
}

/* app.install action (D-Bus): the same as the first-run page button */
static void
install_from_welcome (void)
{
  if (cocoon.step == STEP_WELCOME)
    on_install_clicked (NULL, NULL);
}

static void
open_menu (void)
{
  /* Only through the app.menu action (D-Bus), to open the menu without a
   * mouse; without autohide the popover needs no click to act as grab */
  GtkWidget *button = g_object_get_data (G_OBJECT (cocoon.window), "menu-button");
  GtkPopover *popover = gtk_menu_button_get_popover (GTK_MENU_BUTTON (button));
  if (popover)
    gtk_popover_set_autohide (popover, FALSE);
  gtk_menu_button_popup (GTK_MENU_BUTTON (button));
}

/* Home button: the Home key, straight to Android (the window keeps the
 * keyboard focus on Android afterwards) */
static void
go_home (void)
{
  if (cocoon.step != STEP_RUNNING)
    return;
  cocoon_log ("home button: sending the Home key");
  casilda_compositor_send_key (CASILDA_COMPOSITOR (cocoon.compositor), KEY_HOMEPAGE, TRUE);
  casilda_compositor_send_key (CASILDA_COMPOSITOR (cocoon.compositor), KEY_HOMEPAGE, FALSE);
  gtk_widget_grab_focus (cocoon.compositor);
}

SIMPLE_ACTION (settings, open_settings)
SIMPLE_ACTION (shortcuts, show_shortcuts)
SIMPLE_ACTION (about, show_about)
SIMPLE_ACTION (quit, quit_app)
SIMPLE_ACTION (start, start_if_stopped)
SIMPLE_ACTION (menu, open_menu)
SIMPLE_ACTION (install, install_from_welcome)
SIMPLE_ACTION (home, go_home)

static gboolean
shortcut_cb (G_GNUC_UNUSED GtkWidget *widget,
             G_GNUC_UNUSED GVariant  *args,
             gpointer                 fn)
{
  ((void (*) (void)) fn) ();
  return TRUE;
}

static void
add_capture_shortcuts (GtkWidget *window)
{
  /* Capture phase: Cocoon sees these keys before Casilda, which sends every
   * other key to Android */
  GtkEventController *controller = gtk_shortcut_controller_new ();
  struct { const char *trigger; void (*fn) (void); } keys[] = {
    { "F11", toggle_fullscreen },
    { "<Control>q", quit_app },
    { "<Control>comma", open_settings },
    { "<Control>question", show_shortcuts },
  };

  gtk_event_controller_set_propagation_phase (controller, GTK_PHASE_CAPTURE);
  for (guint i = 0; i < G_N_ELEMENTS (keys); i++)
    gtk_shortcut_controller_add_shortcut (GTK_SHORTCUT_CONTROLLER (controller),
                                          gtk_shortcut_new (gtk_shortcut_trigger_parse_string (keys[i].trigger),
                                                            gtk_callback_action_new (shortcut_cb, keys[i].fn, NULL)));
  gtk_widget_add_controller (window, controller);
}

static void
on_retry_clicked (G_GNUC_UNUSED GtkButton *button,
                  G_GNUC_UNUSED gpointer   data)
{
  start_android ();
}

static void
start_android_cb (G_GNUC_UNUSED gpointer data)
{
  start_android ();
}

static void
on_window_mapped (G_GNUC_UNUSED GtkWidget *widget,
                  G_GNUC_UNUSED gpointer   data)
{
  /* Casilda already has a size: Android sees the right screen at once */
  if (cocoon.step == STEP_IDLE)
    g_idle_add_once (start_android_cb, NULL);
}

static GtkWidget *
build_window (GtkApplication *app)
{
  GtkWidget *window = adw_application_window_new (app);
  GtkWidget *toolbar = adw_toolbar_view_new ();
  GtkWidget *header = adw_header_bar_new ();
  GtkWidget *menu_button = gtk_menu_button_new ();
  GtkWidget *home_button = gtk_button_new_from_icon_name ("go-home-symbolic");
  GtkWidget *settings_button = gtk_button_new_from_icon_name ("view-more-symbolic");
  GtkWidget *fs_button = gtk_button_new_from_icon_name ("view-fullscreen-symbolic");
  GMenuItem *item;
  GtkWidget *overlay = gtk_overlay_new ();
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 18);
  GtkWidget *list = gtk_list_box_new ();
  GMenu *menu = g_menu_new ();
  GMenu *section = g_menu_new ();

  gtk_window_set_title (GTK_WINDOW (window), "Cocoon");
  gtk_window_set_default_size (GTK_WINDOW (window), 1280, 766);
  gtk_window_set_icon_name (GTK_WINDOW (window), APP_ID);

  /* ☰: Keyboard Shortcuts, About Cocoon (settings in ⋮, fullscreen in the header bar) */
  item = g_menu_item_new (_("_Keyboard Shortcuts"), "app.shortcuts");
  g_menu_item_set_attribute (item, "accel", "s", "<Control>question");
  g_menu_append_item (section, item);
  g_object_unref (item);
  g_menu_append (section, _("_About Cocoon"), "app.about");
  g_menu_append_section (menu, NULL, G_MENU_MODEL (section));
  gtk_menu_button_set_icon_name (GTK_MENU_BUTTON (menu_button), "open-menu-symbolic");
  gtk_menu_button_set_menu_model (GTK_MENU_BUTTON (menu_button), G_MENU_MODEL (menu));
  gtk_menu_button_set_primary (GTK_MENU_BUTTON (menu_button), TRUE);
  gtk_widget_set_tooltip_text (menu_button, _("Main Menu"));
  g_object_set_data (G_OBJECT (window), "menu-button", menu_button);
  g_object_unref (section);
  g_object_unref (menu);

  gtk_actionable_set_action_name (GTK_ACTIONABLE (home_button), "app.home");
  gtk_widget_set_tooltip_text (home_button, _("Android Home (Alt+H)"));
  gtk_actionable_set_action_name (GTK_ACTIONABLE (settings_button), "app.settings");
  gtk_widget_set_tooltip_text (settings_button, _("Settings (Ctrl+,)"));
  gtk_actionable_set_action_name (GTK_ACTIONABLE (fs_button), "app.fullscreen");
  gtk_widget_set_tooltip_text (fs_button, _("Fullscreen (F11)"));

  adw_header_bar_pack_start (ADW_HEADER_BAR (header), home_button);
  adw_header_bar_pack_start (ADW_HEADER_BAR (header), settings_button);
  adw_header_bar_pack_end (ADW_HEADER_BAR (header), menu_button);
  adw_header_bar_pack_end (ADW_HEADER_BAR (header), fs_button);
  adw_toolbar_view_add_top_bar (ADW_TOOLBAR_VIEW (toolbar), header);

  /* Below: the status page. On top: Casilda, where Android draws */
  cocoon.status = ADW_STATUS_PAGE (adw_status_page_new ());
  adw_status_page_set_icon_name (cocoon.status, APP_ID);
  cocoon.spinner = adw_spinner_new ();
  gtk_widget_set_size_request (cocoon.spinner, 32, 32);
  cocoon.retry = gtk_button_new_with_mnemonic (_("_Start Again"));
  gtk_widget_add_css_class (cocoon.retry, "pill");
  gtk_widget_add_css_class (cocoon.retry, "suggested-action");
  gtk_widget_set_halign (cocoon.retry, GTK_ALIGN_CENTER);
  g_signal_connect (cocoon.retry, "clicked", G_CALLBACK (on_retry_clicked), NULL);
  gtk_box_append (GTK_BOX (box), cocoon.spinner);
  gtk_box_append (GTK_BOX (box), cocoon.retry);

  /* First-run page: how to install, and the button */
  cocoon.welcome = gtk_box_new (GTK_ORIENTATION_VERTICAL, 24);
  gtk_widget_set_halign (cocoon.welcome, GTK_ALIGN_CENTER);
  gtk_widget_set_size_request (cocoon.welcome, 420, -1);
  gtk_list_box_set_selection_mode (GTK_LIST_BOX (list), GTK_SELECTION_NONE);
  gtk_widget_add_css_class (list, "boxed-list");
  cocoon.gapps = ADW_SWITCH_ROW (adw_switch_row_new ());
  adw_preferences_row_set_title (ADW_PREFERENCES_ROW (cocoon.gapps), _("With Google Play"));
  adw_action_row_set_subtitle (ADW_ACTION_ROW (cocoon.gapps),
                               _("To install apps such as MEO Go, Netflix or YouTube"));
  adw_switch_row_set_active (cocoon.gapps, TRUE);
  gtk_list_box_append (GTK_LIST_BOX (list), GTK_WIDGET (cocoon.gapps));
  cocoon.install = gtk_button_new_with_mnemonic (_("_Install Cocoon"));
  gtk_widget_add_css_class (cocoon.install, "pill");
  gtk_widget_add_css_class (cocoon.install, "suggested-action");
  gtk_widget_set_halign (cocoon.install, GTK_ALIGN_CENTER);
  g_signal_connect (cocoon.install, "clicked", G_CALLBACK (on_install_clicked), NULL);
  gtk_box_append (GTK_BOX (cocoon.welcome), list);
  gtk_box_append (GTK_BOX (cocoon.welcome), cocoon.install);
  gtk_widget_set_visible (cocoon.welcome, FALSE);
  gtk_box_append (GTK_BOX (box), cocoon.welcome);
  adw_status_page_set_child (cocoon.status, box);

  cocoon.compositor = GTK_WIDGET (casilda_compositor_new (cocoon.socket));
  gtk_widget_set_hexpand (cocoon.compositor, TRUE);
  gtk_widget_set_vexpand (cocoon.compositor, TRUE);

  gtk_overlay_set_child (GTK_OVERLAY (overlay), GTK_WIDGET (cocoon.status));
  gtk_overlay_add_overlay (GTK_OVERLAY (overlay), cocoon.compositor);
  adw_toolbar_view_set_content (ADW_TOOLBAR_VIEW (toolbar), overlay);
  adw_application_window_set_content (ADW_APPLICATION_WINDOW (window), toolbar);
  cocoon.toolbar = ADW_TOOLBAR_VIEW (toolbar);

  add_capture_shortcuts (window);
  g_signal_connect (window, "close-request", G_CALLBACK (on_close_request), NULL);
  g_signal_connect (window, "notify::fullscreened", G_CALLBACK (on_fullscreened), NULL);
  g_signal_connect (window, "map", G_CALLBACK (on_window_mapped), NULL);

  show_status (_("Starting Cocoon…"), "", TRUE, FALSE);
  return window;
}

/* cocoon --settings: the Settings over the window, in the running Cocoon or
 * in a new one (cocoon-settings opens them this way) */
static gboolean settings_at_start;

static void
on_activate (GtkApplication *app,
             G_GNUC_UNUSED gpointer data)
{
  if (!cocoon.window)
    {
      cocoon.window = GTK_WINDOW (build_window (app));
      g_object_add_weak_pointer (G_OBJECT (cocoon.window), (gpointer *) &cocoon.window);
    }
  else
    start_if_stopped ();

  gtk_window_present (cocoon.window);
  if (settings_at_start)
    {
      settings_at_start = FALSE;
      open_settings ();
    }
}

static int
on_handle_local_options (GApplication *app,
                         GVariantDict *options,
                         G_GNUC_UNUSED gpointer data)
{
  g_autoptr(GError) error = NULL;

  if (!g_variant_dict_contains (options, "settings"))
    return -1;
  if (!g_application_register (app, NULL, &error))
    {
      g_printerr ("%s\n", error->message);
      return 1;
    }
  if (g_application_get_is_remote (app))
    {
      GDBusConnection *bus = g_application_get_dbus_connection (app);
      g_action_group_activate_action (G_ACTION_GROUP (app), "settings", NULL);
      if (bus)
        g_dbus_connection_flush_sync (bus, NULL, NULL);
      return 0;
    }
  settings_at_start = TRUE;
  return -1;
}

static void
remove_waydroid_launchers (void)
{
  g_autofree char *waydroid = g_find_program_in_path ("waydroid");
  g_autofree char *dir = g_build_filename (g_get_user_data_dir (), "applications", NULL);
  g_autoptr(GPtrArray) old = g_ptr_array_new_with_free_func (g_free);
  g_autoptr(GDir) d = NULL;
  const char *name;

  if (waydroid)
    return; /* Waydroid is still installed: its launchers work */
  d = g_dir_open (dir, 0, NULL);
  if (!d)
    return;
  while ((name = g_dir_read_name (d)))
    if ((g_str_has_prefix (name, "waydroid.") && g_str_has_suffix (name, ".desktop")) ||
        g_str_equal (name, "Waydroid.desktop"))
      g_ptr_array_add (old, g_build_filename (dir, name, NULL));
  for (guint i = 0; i < old->len; i++)
    if (g_unlink (old->pdata[i]) == 0)
      cocoon_log ("removed the old Waydroid launcher %s", (char *) old->pdata[i]);
}

static void
on_startup (GtkApplication *app,
            G_GNUC_UNUSED gpointer data)
{
  static const GActionEntry entries[] = {
    { "settings", action_settings, NULL, NULL, NULL, { 0 } },
    { "shortcuts", action_shortcuts, NULL, NULL, NULL, { 0 } },
    { "about", action_about, NULL, NULL, NULL, { 0 } },
    { "quit", action_quit, NULL, NULL, NULL, { 0 } },
    { "fullscreen", NULL, NULL, "false", change_fullscreen, { 0 } },
    { "start", action_start, NULL, NULL, NULL, { 0 } },
    { "menu", action_menu, NULL, NULL, NULL, { 0 } },
    { "install", action_install, NULL, NULL, NULL, { 0 } },
    { "home", action_home, NULL, NULL, NULL, { 0 } },
  };

  cs_model_set_start_handler (settings_start_android, NULL);

  g_action_map_add_action_entries (G_ACTION_MAP (app), entries, G_N_ELEMENTS (entries), NULL);
  set_step (cocoon.step); /* Home starts disabled */
  remove_waydroid_launchers ();
  g_timeout_add_seconds (PLAYING_CHECK_SECONDS, check_playing, NULL);
  /* light or dark, following the system (libadwaita's default) */
  gtk_window_set_default_icon_name (APP_ID);
}

int
main (int argc, char *argv[])
{
  g_autoptr(AdwApplication) app = NULL;
  int status;

  /* Follow the system language */
  setlocale (LC_ALL, "");
  bindtextdomain (GETTEXT_PACKAGE, LOCALEDIR);
  bind_textdomain_codeset (GETTEXT_PACKAGE, "UTF-8");
  textdomain (GETTEXT_PACKAGE);
  /* the Settings keep the translations they had as a separate program */
  bindtextdomain (CS_DOMAIN, LOCALEDIR);
  bind_textdomain_codeset (CS_DOMAIN, "UTF-8");

  /* Casilda socket name: $XDG_RUNTIME_DIR/cocoon-0 */
  cocoon.socket = g_strdup (g_getenv ("COCOON_SOCKET") ? g_getenv ("COCOON_SOCKET") : "cocoon-0");

  app = adw_application_new (APP_ID, G_APPLICATION_DEFAULT_FLAGS);
  cocoon.app = GTK_APPLICATION (app);
  g_signal_connect (app, "startup", G_CALLBACK (on_startup), NULL);
  g_signal_connect (app, "activate", G_CALLBACK (on_activate), NULL);
  g_application_add_main_option (G_APPLICATION (app), "settings", 0, G_OPTION_FLAG_NONE, G_OPTION_ARG_NONE,
                                 _("Open the Settings"), NULL);
  g_signal_connect (app, "handle-local-options", G_CALLBACK (on_handle_local_options), NULL);
  g_unix_signal_add (SIGINT, on_unix_signal, NULL);
  g_unix_signal_add (SIGTERM, on_unix_signal, NULL);

  status = g_application_run (G_APPLICATION (app), argc, argv);

  for (guint i = 0; i < N_PROPS; i++)
    g_free (cocoon.saved_values[i]);
  g_free (cocoon.engine);
  g_free (cocoon.socket);
  return status;
}
