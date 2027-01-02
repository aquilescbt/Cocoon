#!/usr/bin/env python3
"""Point Cocoon Settings at Cocoon's own Android engine.

usage: settings-use-engine.py <Cocoon Settings tree>

Run by rebrand-settings.py. Cocoon ships its own copy of Waydroid
(cocoonctl, see make-engine.py), so the Settings call cocoonctl, read
/var/lib/cocoon and ~/.local/share/cocoon, and talk to the
io.github.aquilescbt.Cocoon.* D-Bus services. The Settings' own services
(id.waydro.Mount, /var/lib/waydroid-helper) keep their names. Headings that
named Waydroid now name Cocoon.
"""
import os
import re
import sys

DST = sys.argv[1]
ID = "io.github.aquilescbt.Cocoon"

# Everywhere in the code
GLOBAL = [
    (r"/var/lib/waydroid/waydroid\.cfg", "/var/lib/cocoon/cocoon.cfg"),
    (r"/var/lib/waydroid(?![\w-])", "/var/lib/cocoon"),
    (r"waydroid-extra", "cocoon-extra"),
    (r"\.local/share/waydroid/data", ".local/share/cocoon/data"),
    (r"/usr/lib/waydroid/data/configs/", "/usr/lib/cocoon/engine/data/configs/"),
    (r'"lxc/waydroid/waydroid\.seccomp"', '"lxc/cocoon/waydroid.seccomp"'),
    (r'var / "waydroid\.cfg"', 'var / "cocoon.cfg"'),
    (r"\bid\.waydro\.(Container|ContainerManager|Session|SessionManager)\b", ID + r".\1"),
    # the command (GObject properties named "waydroid" are left alone)
    (r'\["waydroid",', '["cocoonctl",'),
    (r'run\("waydroid",', 'run("cocoonctl",'),
    (r'"--", "waydroid", "show-full-ui"', '"--", "cocoonctl", "show-full-ui"'),
    (r'"waydroid (status|session (?:start|stop|restart)|prop|show-full-ui|upgrade|shell|app|init)\b',
     r'"cocoonctl \1'),
    (r'logger\.info\("waydroid ', 'logger.info("cocoonctl '),
    (r"(?<![\w\"/.-])waydroid (shell|container) ", r"cocoonctl \1 "),
    (r'argv\[0\] in \("waydroid", "systemctl"\)', 'argv[0] in ("cocoonctl", "waydroid", "systemctl")'),
]

# File by file
FILES = {
    "waydroid_helper/sdk.py": [
        ('"waydroid is not initialized" in output.casefold()', '"is not initialized" in output.casefold()'),
        ('"waydroid session is stopped" in result["stderr"].casefold()',
         '"session is stopped" in result["stderr"].casefold()'),
        ('output.casefold().startswith("waydroid is not initialized,")',
         'output.casefold().startswith(("waydroid is not initialized,", "cocoon is not initialized,"))'),
    ],
    "waydroid_helper/ui/general_page.py": [
        ('from gettext import gettext as _\n', 'import os\nfrom gettext import gettext as _\n'),
        ('        connect_weakly(self.waydroid, "notify::state", self.on_waydroid_state_changed)\n',
         '        connect_weakly(self.waydroid, "notify::state", self.on_waydroid_state_changed)\n        # Inside Cocoon\'s window (the ⋮ button) Android is already on screen:\n        # no "Show full UI", which would only open the Cocoon window\n        if os.environ.get("COCOON_EMBEDDED"):\n            self.show_full_ui_button.set_visible(False)\n'),
    ],
    "waydroid_helper/util/mount.py": [
        ('("waydroid", "data", "media")', '("cocoon", "data", "media")'),
    ],
    "waydroid_helper/controller/app/emulator_tabs.py": [
        ('desktop_id = f"waydroid.{package}.desktop"', 'desktop_id = f"cocoon.{package}.desktop"'),
        ('self.home_page.set_title("Waydroid")', 'self.home_page.set_title("Cocoon")'),
        ('["waydroid", APP_ID]', f'["{ID}", APP_ID]'),
    ],
    "waydroid_helper/controller/app/emulator_device_settings.py": [
        ('Adw.PreferencesGroup(title="Waydroid Helper")', 'Adw.PreferencesGroup(title="Cocoon")'),
    ],
    "data/ui/GeneralPage.ui": [
        ('<property name="title">Waydroid</property>', '<property name="title">Cocoon</property>'),
    ],
    "data/ui/PropsPage.ui": [
        ('<property name="title">Waydroid Prop Options</property>',
         '<property name="title" translatable="true">Cocoon Properties</property>'),
        ('<property name="title">Waydroid Privileged Options</property>',
         '<property name="title" translatable="true">Privileged Cocoon Options</property>'),
        ('<property name="title">Waydroid Configuration</property>',
         '<property name="title" translatable="true">Cocoon Configuration</property>'),
    ],
    f"data/{ID}.Settings.policy.in": [
        ("<description>Configure Waydroid shared folders</description>",
         "<description>Configure Cocoon shared folders</description>"),
    ],
}

# Options that fit Cocoon, with readable names (the property name stays as
# the tooltip), and the arrow of the home row as a button
COCOON_OPTIONS = {
    'waydroid_helper/util/host.py': [
        ('    return host_data_dir() / "waydroid/data"\n',
         '    return host_data_dir() / "cocoon/data"\n'),
    ],
    'data/ui/PropsPage.ui': [
        ('<property name="subtitle" translatable="true">Enable automatic ADB connection</property>',
         '<property name="subtitle" translatable="true">When Android starts, this computer\'s adb connects to it</property>'),
        ('<property name="title">persist.waydroid.multi_windows</property>',
         '<property name="title">persist.waydroid.multi_windows</property><!-- Cocoon: each app in its own window: Cocoon shows the TV launcher in one window -->\n                <property name="visible">false</property>'),
        ('<property name="title">persist.waydroid.cursor_on_subsurface</property>',
         '<property name="title">persist.waydroid.cursor_on_subsurface</property><!-- Cocoon: only for multi_windows -->\n                <property name="visible">false</property>'),
        ('<property name="title">persist.waydroid.invert_colors</property>',
         '<property name="title">persist.waydroid.invert_colors</property><!-- Cocoon: only for a patched Mutter -->\n                <property name="visible">false</property>'),
        ('<property name="title">persist.waydroid.suspend</property>',
         '<property name="title">persist.waydroid.suspend</property><!-- Cocoon: a frozen container would look like a frozen Cocoon window -->\n                <property name="visible">false</property>'),
        ('<property name="title">persist.waydroid.height_padding</property>',
         '<property name="title">persist.waydroid.height_padding</property><!-- Cocoon: would shrink the TV screen (Cocoon scales it to the window) -->\n                <property name="visible">false</property>'),
        ('<property name="title">persist.waydroid.width_padding</property>',
         '<property name="title">persist.waydroid.width_padding</property><!-- Cocoon: would shrink the TV screen (Cocoon scales it to the window) -->\n                <property name="visible">false</property>'),
        ('<property name="title">qemu.hw.mainkeys</property>',
         '<property name="title">qemu.hw.mainkeys</property><!-- Cocoon: Android TV has no navigation bar -->\n                <property name="visible">false</property>'),
        ('<property name="title">mount_overlays</property>',
         '<property name="title">mount_overlays</property><!-- Cocoon: extensions and Cocoon\'s hwcomposer need the overlay -->\n                <property name="visible">false</property>'),
        ('<property name="title">images_path</property>',
         '<property name="title">images_path</property><!-- Cocoon: Cocoon keeps the images in /var/lib/cocoon/images -->\n                <property name="visible">false</property>'),
        ('<property name="title">persist.waydroid.uevent </property>',
         '<property name="title" translatable="true">USB devices in Android</property>\n                <property name="tooltip-text">persist.waydroid.uevent</property>'),
        ('<property name="title">persist.waydroid.fake_touch</property>',
         '<property name="title" translatable="true">Mouse as touch screen</property>\n                <property name="tooltip-text">persist.waydroid.fake_touch</property>'),
        ('<property name="title">persist.waydroid.fake_wifi</property>',
         '<property name="title" translatable="true">Pretend to be on Wi-Fi</property>\n                <property name="tooltip-text">persist.waydroid.fake_wifi</property>'),
        ('<property name="title">device</property>',
         '<property name="title" translatable="true">Device to imitate</property>\n                <property name="tooltip-text">device</property>'),
        ('<property name="title">auto_adb</property>',
         '<property name="title" translatable="true">Connect ADB automatically</property>\n                <property name="tooltip-text">auto_adb</property>'),
        ('<property name="title">persist.waydroid.width</property>\n                <property name="subtitle" translatable="true">Used for user to override desired resolution</property>',
         '<property name="title" translatable="true">Android screen width</property>\n                <property name="tooltip-text">persist.waydroid.width</property>\n                <property name="subtitle" translatable="true">In pixels, 1920 when empty. Cocoon scales the screen to the window</property>'),
        ('<property name="title">persist.waydroid.height</property>\n                <property name="subtitle" translatable="true">Used for user to override desired resolution</property>',
         '<property name="title" translatable="true">Android screen height</property>\n                <property name="tooltip-text">persist.waydroid.height</property>\n                <property name="subtitle" translatable="true">In pixels, 1080 when empty. Cocoon scales the screen to the window</property>'),
    ],
    'waydroid_helper/ui/props_page.py': [
        ('        with (package_data_dir() / "data/devices.json").open(encoding="utf-8") as f:\n            self.items = json.load(f)\n',
         '        with (package_data_dir() / "data/devices.json").open(encoding="utf-8") as f:\n            self.items = json.load(f)\n        # Cocoon: the first entry imitates no other device\n        default = _("Default")\n        self.items["index"] = {\n            (default if name == "Waydroid" else name): i for name, i in self.items["index"].items()\n        }\n'),
        ('from gi.repository import Adw, GLib, GObject, Gtk\n',
         'from gi.repository import Adw, Gio, GLib, GObject, Gtk\n'),
        ('from waydroid_helper.waydroid import PropsState, Waydroid\n',
         'from waydroid_helper.waydroid import PropsState, Waydroid, WaydroidState\n'),
        ('        self._init_bindings()\n',
         '        self._init_bindings()\n        self._cocoon_rows()\n'),
        ('    def _show_error_notification(self, message: str):\n',
         '    # Cocoon: the Android TV setup assistant, in the\n    # privileged group. cocoonctl asks the container service, which makes the\n    # change inside Android, so no password is needed.\n    def _cocoon_rows(self):\n        group = self.device_combo.get_ancestor(Adw.PreferencesGroup)\n        self._wizard_row = Adw.SwitchRow(\n            title=_("Android TV setup assistant"),\n            subtitle=_("Turn it off to skip the remote pairing and the first setup"),\n            visible=False,\n        )\n        self._wizard_updating = False\n        self._wizard_row.connect("notify::active", self._on_wizard_toggled)\n        group.add(self._wizard_row)\n\n        connect_weakly(self.waydroid, "notify::state", self._on_cocoon_state)\n        self._cocoon_refresh()\n\n    def _cocoonctl(self, arguments, done):\n        try:\n            proc = Gio.Subprocess.new(\n                ["cocoonctl", *arguments],\n                Gio.SubprocessFlags.STDOUT_PIPE | Gio.SubprocessFlags.STDERR_MERGE,\n            )\n        except GLib.Error as error:\n            logger.error(f"cocoonctl {\' \'.join(arguments)}: {error.message}")\n            done(False, "")\n            return\n\n        def finish(process, result):\n            try:\n                _ok, out, _err = process.communicate_utf8_finish(result)\n            except GLib.Error as error:\n                logger.error(f"cocoonctl {\' \'.join(arguments)}: {error.message}")\n                done(False, "")\n                return\n            lines = (out or "").strip().splitlines()\n            if not process.get_successful():\n                logger.error(f"cocoonctl {\' \'.join(arguments)}: {(out or \'\').strip()}")\n            done(process.get_successful(), lines[-1].strip() if lines else "")\n\n        proc.communicate_utf8_async(None, None, finish)\n\n    def _on_cocoon_state(self, *_args):\n        self._cocoon_refresh()\n\n    def _cocoon_refresh(self):\n        running = self.waydroid.get_property("state") == WaydroidState.RUNNING\n        if not running:\n            self._wizard_row.set_visible(False)\n            return\n        self._cocoonctl(["setup-wizard", "status"], self._on_wizard_state)\n\n    def _on_wizard_state(self, ok, state):\n        # Only images with Google Play have the assistant\n        if not ok or state not in ("on", "off"):\n            self._wizard_row.set_visible(False)\n            return\n        self._wizard_updating = True\n        self._wizard_row.set_active(state == "on")\n        self._wizard_updating = False\n        self._wizard_row.set_sensitive(True)\n        self._wizard_row.set_visible(True)\n\n    def _on_wizard_toggled(self, row, _pspec):\n        if self._wizard_updating:\n            return\n        row.set_sensitive(False)\n        self._cocoonctl(["setup-wizard", "on" if row.get_active() else "off"], self._on_wizard_changed)\n\n    def _on_wizard_changed(self, ok, state):\n        if ok:\n            self._on_wizard_state(ok, state)\n        else:\n            self._cocoon_refresh()  # shows the real state again\n\n    def _show_error_notification(self, message: str):\n'),
    ],
    'waydroid_helper/ui/instance_detail_page.py': [
        ('            ("settings", _("Settings"), "system-symbolic", _("Loading Settings...")),\n',
         '            ("settings", _("System"), "system-symbolic", _("Loading Settings...")),\n'),
    ],
    'data/ui/GeneralPage.ui': [
        ('<property name="text" translatable="yes">Initialize</property>',
         '<property name="text" translatable="yes">Install Cocoon</property>'),
        ('                    <child>\n                      <object class="GtkImage">\n                        <property name="icon-name">go-next-symbolic</property>\n                        <property name="halign">end</property>\n                        <property name="valign">center</property>\n                        <style>\n                          <class name="dim-label"/>\n                        </style>\n                      </object>\n                    </child>',
         '                    <child>\n                      <object class="GtkButton" id="details-button">\n                        <property name="icon-name">go-next-symbolic</property>\n                        <property name="halign">end</property>\n                        <property name="valign">center</property>\n                        <property name="tooltip-text" translatable="yes">Details</property>\n                        <signal name="clicked" handler="on_details_button_clicked"/>\n                        <style>\n                          <class name="flat"/>\n                        </style>\n                      </object>\n                    </child>'),
    ],
    'waydroid_helper/ui/general_page.py': [
        ('from gi.repository import Adw, GObject, Gtk\n',
         'from gi.repository import Adw, Gio, GLib, GObject, Gtk\n'),
        ('    def on_init_button_clicked(self, button: Gtk.Button):\n        self._disable_buttons()\n        logger.info("waydroid init")\n        # TODO\n',
         '    def on_init_button_clicked(self, button: Gtk.Button):\n        # Cocoon: Android is installed by the Cocoon window (its first page,\n        # with the "Install Cocoon" button). Inside Cocoon\'s dialog, closing\n        # the Settings shows that page.\n        logger.info("opening Cocoon to install Android")\n        try:\n            Gio.Subprocess.new(["cocoon"], Gio.SubprocessFlags.NONE)\n        except GLib.Error as error:\n            logger.error(f"cocoon: {error.message}")\n        root = self.get_root()\n        if os.environ.get("COCOON_EMBEDDED") and root and root.get_application():\n            root.get_application().quit()\n'),
        ('    @Gtk.Template.Callback()\n    def on_status_row_activated(self, row: Adw.ActionRow):\n        """Handle status row click to navigate to instance details"""\n        self.open_instance_details()\n',
         '    @Gtk.Template.Callback()\n    def on_status_row_activated(self, row: Adw.ActionRow):\n        """Handle status row click to navigate to instance details"""\n        self.open_instance_details()\n\n    # Cocoon: the arrow is a button, highlighted under the pointer like the\n    # power button next to it\n    @Gtk.Template.Callback()\n    def on_details_button_clicked(self, button: Gtk.Button):\n        self.open_instance_details()\n'),
    ],
}

# Scripts page: the ones that only make sense for Waydroid on the desktop go
# (Cocoon makes no desktop entry per app and is the window itself)
DROP_SCRIPTS = ["waydroid-toggle-icons", "waydroid-weston-launcher"]


def read(rel):
    return open(os.path.join(DST, rel), encoding="utf-8").read()


def write(rel, s):
    open(os.path.join(DST, rel), "w", encoding="utf-8").write(s)


for rel, pairs in list(FILES.items()) + list(COCOON_OPTIONS.items()):
    s = read(rel)
    for old, new in pairs:
        if s.count(old) != 1:
            raise SystemExit(f"{rel}: {old!r} found {s.count(old)} times")
        s = s.replace(old, new)
    write(rel, s)

changed = 0
for root, _, files in os.walk(os.path.join(DST, "waydroid_helper")):
    for f in files:
        if not f.endswith((".py", ".in")):
            continue
        rel = os.path.relpath(os.path.join(root, f), DST)
        s = t = read(rel)
        for old, new in GLOBAL:
            t = re.sub(old, new, t)
        if t != s:
            write(rel, t)
            changed += 1

scripts = os.path.join(DST, "data", "scripts")
for name in DROP_SCRIPTS:
    d = os.path.join(scripts, name)
    for f in os.listdir(d):
        os.remove(os.path.join(d, f))
    os.rmdir(d)
for name in sorted(os.listdir(scripts)):
    for f in ("run.sh", "script.json"):
        rel = os.path.join("data", "scripts", name, f)
        s = read(rel)
        s = re.sub(r"(?<![\w./-])waydroid(?![\w.-])", "cocoonctl", s)
        s = re.sub(r"\bWaydroid\b(?! Helper)", "Cocoon", s)
        s = s.replace("$HOME/cocoonctl-logs", "$HOME/cocoon-logs")
        write(rel, s)

# (data/meson.build installs data/scripts as a whole)
print(f"settings use cocoonctl: {changed} files changed")
