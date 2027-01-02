# Copyright 2027 aquilescbt
# SPDX-License-Identifier: GPL-3.0-or-later
"""Cocoon: fixed changes inside Android, run by the container service (root)
for the user of the session, so the Settings need no password for them.

Copied into the engine as tools/helpers/cocoon.py by tools/make-engine.py."""
import re
import subprocess

import tools.config
import tools.helpers.ipc
from tools.helpers import lxc

# Google's Android TV setup assistant (GAPPS images only). While it is
# enabled and setup was never finished, it keeps Android on its first screen,
# which asks for a Bluetooth remote.
SETUP_WIZARD = "com.google.android.tungsten.setupwraith"


def android_sh(args, script):
    if lxc.status(args) != "RUNNING":
        raise RuntimeError("Android is not running")
    command = ["lxc-attach", "-P", tools.config.defaults["lxc"], "-n", "cocoon", "--clear-env"]
    command.extend(lxc.android_env_attach_options(args))
    command.extend(["--", "/system/bin/sh", "-c", script])
    p = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    return p.returncode, p.stdout.decode(errors="replace")


def setup_wizard(args, state):
    """state: "status", "on" or "off". Returns "missing", "on" or "off"."""
    if state == "on":
        android_sh(args, f"pm enable {SETUP_WIZARD}")
    elif state == "off":
        android_sh(args, f"pm disable-user --user 0 {SETUP_WIZARD}; "
                         "am start -a android.intent.action.MAIN -c android.intent.category.HOME")
    _, out = android_sh(args, f"pm path {SETUP_WIZARD}; echo ---; pm list packages -d {SETUP_WIZARD}")
    installed, _, disabled = out.partition("---")
    if "package:" not in installed:
        return "missing"
    return "off" if f"package:{SETUP_WIZARD}" in disabled else "on"


def media_volume_max(args):
    """The Android TV images start media at 20 of 25, and Android lowers the
    sound before the desktop gets it: at the top, the desktop volume is the
    only one that counts. Returns "volume/max"."""
    _, out = android_sh(args, "cmd media_session volume --stream 3 --get")
    found = re.search(r"\[(\d+)\.\.(\d+)\]", out)
    top = found.group(2) if found else "25"
    android_sh(args, f"cmd media_session volume --stream 3 --set {top}")
    return f"{top}/{top}"


def media_playing(args):
    """Whether Android is showing a video or playing media, so that the
    desktop keeps the screen on, as with a video player on the desktop.
    Video apps keep Android's screen on while they play (the window manager
    then holds a screen wake lock); media sessions in the PLAYING state count
    too. Returns "yes" or "no"."""
    _, out = android_sh(args, "dumpsys power | grep -E '(SCREEN_BRIGHT|SCREEN_DIM|FULL)_WAKE_LOCK'; "
                              "echo ---; dumpsys media_session | grep -E 'state=PlaybackState'")
    locks, _, sessions = out.partition("---")
    if re.search(r"(SCREEN_BRIGHT|SCREEN_DIM|FULL)_WAKE_LOCK\s+'", locks):
        return "yes"
    if re.search(r"PlaybackState \{state=(3\b|PLAYING)", sessions):
        return "yes"
    return "no"


def foreground_after_restart(args):
    """Android restarted by "cocoonctl container restart" (Settings) comes
    back on screen, not in the background: the session was started in the
    background and Cocoon only asked for the full UI once. The property file
    is bind-mounted into Android, so it is changed in place."""
    path = args.work + "/waydroid.prop"
    try:
        with open(path, "r+") as f:
            text = f.read()
            new = text.replace("waydroid.background_start=true", "waydroid.background_start=false")
            if new != text:
                f.seek(0)
                f.write(new)
                f.truncate()
    except OSError:
        pass


# The cocoonctl side (any user): asks the container service

def client_setup_wizard(state):
    return str(tools.helpers.ipc.DBusContainerService().SetupWizard(state))


def client_media_volume():
    return str(tools.helpers.ipc.DBusContainerService().MediaVolumeMax())


def client_media_playing():
    return str(tools.helpers.ipc.DBusContainerService().MediaPlaying())
