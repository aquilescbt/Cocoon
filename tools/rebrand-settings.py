#!/usr/bin/env python3
"""Turn a Waydroid Helper source tree into "Cocoon Settings".

usage: rebrand-settings.py <waydroid-helper source> <destination>

Only what the user sees changes (name, application ID, icons, launcher), plus
the places where the helper starts Android itself: they now hand over to the
Cocoon window, and the helper uses Cocoon's own engine (cocoonctl, see
settings-use-engine.py). The helper's own service names and the extension
catalog stay as upstream, so the package conflicts with waydroid-helper
instead of living beside it.
"""
import os
import re
import shutil
import sys

SRC, DST = sys.argv[1], sys.argv[2]
OLD_ID, NEW_ID = "com.jaoushingan.WaydroidHelper", "io.github.aquilescbt.Cocoon.Settings"
OLD_PATH, NEW_PATH = "com/jaoushingan/WaydroidHelper", "io/github/aquilescbt/Cocoon/Settings"
NAME = "Cocoon Settings"
LAUNCHER = "cocoon-settings"

if os.path.exists(DST):
    shutil.rmtree(DST)
shutil.copytree(SRC, DST, ignore=shutil.ignore_patterns(".git", "appimage", "flatpak", "packaging",
                                                        "debian", "*.spec"))

# 1. Application ID, in file names and contents
for root, dirs, files in os.walk(DST):
    for f in files:
        p = os.path.join(root, f)
        try:
            s = open(p, encoding="utf-8").read()
        except (UnicodeDecodeError, IsADirectoryError):
            continue
        t = s.replace(OLD_ID, NEW_ID).replace(OLD_PATH, NEW_PATH)
        if t != s:
            open(p, "w", encoding="utf-8").write(t)
for root, dirs, files in os.walk(DST, topdown=False):
    for f in files:
        if OLD_ID in f:
            os.rename(os.path.join(root, f), os.path.join(root, f.replace(OLD_ID, NEW_ID)))


def edit(rel, *pairs):
    """Replace each (old, new) pair, which must occur exactly once."""
    p = os.path.join(DST, rel)
    s = open(p, encoding="utf-8").read()
    for old, new in pairs:
        n = s.count(old)
        if n != 1:
            raise SystemExit(f"{rel}: {old!r} found {n} times")
        s = s.replace(old, new)
    open(p, "w", encoding="utf-8").write(s)


# 2. Launcher: /usr/bin/cocoon-settings
edit("waydroid_helper/meson.build", ("    output: 'waydroid-helper',", f"    output: '{LAUNCHER}',"))
edit(f"data/{NEW_ID}.desktop.in", ("Exec=waydroid-helper", f"Exec={LAUNCHER}"))
for rel in ("systemd/user/waydroid-monitor.service", "systemd/system/waydroid-mount.service",
            "dbus/id.waydro.Mount.service"):
    edit(rel, ("/usr/bin/waydroid-helper", f"/usr/bin/{LAUNCHER}"))

# 3. Name shown to the user
desktop = os.path.join(DST, f"data/{NEW_ID}.desktop.in")
s = open(desktop, encoding="utf-8").read()
s = re.sub(r"^Name=.*$", f"Name={NAME}", s, count=1, flags=re.M)
s = re.sub(r"^Comment=.*$", "Comment=Configure Cocoon's Android TV and install extensions", s,
           count=1, flags=re.M)
# Opened from Cocoon (⋮): no icon of its own in the app grid
s = re.sub(r"^NoDisplay=.*\n", "", s, flags=re.M)
s = s.replace("[Desktop Entry]\n", "[Desktop Entry]\nNoDisplay=true\n", 1)
open(desktop, "w", encoding="utf-8").write(s)
edit(f"data/{NEW_ID}.metainfo.xml.in", ("<name>Waydroid Helper</name>", f"<name>{NAME}</name>"))
edit(f"data/{NEW_ID}.policy.in", ("Run Waydroid Helper CLI commands", "Run Cocoon Settings CLI commands"))

# 4. Window: no ☰ menu (Preferences and About are of no use in Cocoon). Inside
#    Cocoon's dialog it fills the dialog and only shows a close button; opened
#    on its own, it is grouped with Cocoon in the GNOME dash (one icon).
MENU_UPSTREAM = '''        toolbar = StackToolbar("Waydroid Helper")
        menu_button_model = Gio.Menu()
        menu_button_model.append(
            label=_("_Preferences"),
            detailed_action="app.preferences",
        )
        menu_button_model.append(
            label=_("_About waydroid-helper"),
            detailed_action="app.about",
        )
        menu_button = Gtk.MenuButton.new()
        menu_button.set_icon_name(icon_name="open-menu-symbolic")
        menu_button.set_menu_model(menu_model=menu_button_model)
        toolbar.header.pack_end(menu_button)
        self.navigation_view.push(NavigationPage.new(toolbar, "Waydroid Helper"))
'''
MENU_COCOON = f'''        toolbar = StackToolbar(_("{NAME}"))
        self.navigation_view.push(NavigationPage.new(toolbar, _("{NAME}")))
        if not EMBEDDED:
            self.connect("map", _group_with_cocoon)
'''
GROUP_FUNC = '''import os

COCOON_APP_ID = "io.github.aquilescbt.Cocoon"
# Opened from Cocoon's ⋮, inside a dialog with a Casilda compositor
EMBEDDED = bool(os.environ.get("COCOON_EMBEDDED"))


def _group_with_cocoon(window):
    """Give the window the app_id of Cocoon, so that GNOME shows it as a
    window of Cocoon instead of a second application. GDK sends its own
    app_id when the window is mapped; this replaces it right after."""
    try:
        import gi
        gi.require_version("GdkWayland", "4.0")
        from gi.repository import GdkWayland
    except (ImportError, ValueError):
        return
    surface = window.get_surface()
    if isinstance(surface, GdkWayland.WaylandToplevel):
        surface.set_application_id(COCOON_APP_ID)


'''
TEMPLATE_LINE = f'@template(resource_path="/{NEW_PATH}/ui/window.ui")'
BIND_UPSTREAM = '''            self.settings.bind(key, self, prop, Gio.SettingsBindFlags.DEFAULT)
'''
BIND_COCOON = '''            if not EMBEDDED:
                self.settings.bind(key, self, prop, Gio.SettingsBindFlags.DEFAULT)
        if EMBEDDED:
            Gtk.Settings.get_default().set_property("gtk-decoration-layout", ":close")
            self.maximize()
'''
edit("waydroid_helper/ui/window.py", (MENU_UPSTREAM, MENU_COCOON),
     (TEMPLATE_LINE, GROUP_FUNC + TEMPLATE_LINE), (BIND_UPSTREAM, BIND_COCOON))
edit("waydroid_helper/ui/host_integration.py",
     ('_("This action needs the Waydroid Helper CLI on the host.")',
      '_("This action needs the Cocoon Settings CLI on the host.")'),
     ('"If your distribution manages Waydroid Helper, use its package manager."',
      '"If your distribution manages Cocoon, use its package manager."'))
edit("waydroid_helper/extensions/settings.py",
     ('"Requires Waydroid Helper {0} or later. The current version is unknown."',
      '"Requires Waydroid Helper {0} or later (Cocoon Settings is based on it). The current version is unknown."'),
     ('"Requires Waydroid Helper {0} or later. You have {1}. Update Helper to continue."',
      '"Requires Waydroid Helper {0} or later (Cocoon Settings is based on it). You have {1}. Update Cocoon to continue."'))
edit("waydroid_helper/tools/mount_service.py",
     ('"Shared folder is not authorized; add it in Waydroid Helper first"',
      '"Shared folder is not authorized; add it in Cocoon Settings first"'))
edit("waydroid_helper/controller/core/constants.py",
     ('APP_TITLE = "Waydroid Helper Key Mapper"', 'APP_TITLE = "Cocoon Key Mapper"'))

# 5. Android runs inside the Cocoon window: starting the session or showing
#    the full UI opens Cocoon, which starts Android on its own compositor.
edit("waydroid_helper/sdk.py", ('''    async def start_session(self, wait: bool = False) -> bool:
        """Start Waydroid session"""
        try:
            if wait:
                await self._subprocess.submit("waydroid session start", flag=True, shell=False).get()
            else:
                await self._subprocess.start("waydroid session start", flag=True, shell=False)
            return True''', '''    async def start_session(self, wait: bool = False) -> bool:
        """Start the Android session inside the Cocoon window.

        Cocoon owns the session (Android draws into its own compositor), so
        it is asked to start it instead of running "waydroid session start"
        here, which would attach Android to the desktop instead."""
        try:
            await self._subprocess.start("cocoon", flag=True, shell=False)
            if wait:
                for _ in range(120):
                    await asyncio.sleep(1)
                    if await self.get_session_status() == SessionState.RUNNING:
                        break
            return True'''), ('''        return await self._subprocess.start(
            "waydroid show-full-ui", flag=True, shell=False,
            env={"LC_ALL": "C", **(env or {})},
        )''', '''        # Cocoon shows the full UI in its own window
        return await self._subprocess.start(
            "cocoon", flag=True, shell=False,
            env={"LC_ALL": "C", **(env or {})},
        )'''))

# 6. European Portuguese: the .po is generated later from the updated
#    template (tools/build-po.py); here the language is only registered
linguas = os.path.join(DST, "po", "LINGUAS")
langs = open(linguas, encoding="utf-8").read().split()
if "pt_PT" not in langs:
    with open(linguas, "a", encoding="utf-8") as f:
        f.write("pt_PT\n")

# 7. Cocoon's own Android engine (cocoonctl) instead of the waydroid package
import subprocess
subprocess.run([sys.executable, os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                             "settings-use-engine.py"), DST], check=True)

print("ok:", DST)
