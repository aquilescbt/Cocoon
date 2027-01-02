#!/usr/bin/env python3
"""Make Cocoon's Android engine (cocoonctl) from a Waydroid source tree.

usage: make-engine.py <waydroid source> <destination> [<hwcomposer.waydroid.so>]

Cocoon runs Android in its own copy of Waydroid, so it needs no waydroid
package and keeps its own state. Only the host side is renamed:

  command          waydroid                  -> cocoonctl
  system state     /var/lib/waydroid         -> /var/lib/cocoon (cocoon.cfg, cocoon.log)
  user data        ~/.local/share/waydroid   -> ~/.local/share/cocoon
  LXC container    waydroid                  -> cocoon
  network bridge   waydroid0                 -> cocoon0
  systemd unit     waydroid-container        -> cocoon-container
  D-Bus names      id.waydro.*               -> io.github.aquilescbt.Cocoon.*
  AppArmor         lxc-waydroid, adbd, android_app
                                             -> lxc-cocoon, cocoon-adbd, cocoon-android-app

What the Android images read stays as it is: the waydroid.* and
persist.waydroid.* properties, /vendor/waydroid.prop, the binder service
names (waydroidplatform, ...), the OTA file layout (waydroid_x86_64/...) and
the "Waydroid" value of waydroid.active_apps (full UI).

Cocoon's own defaults: the Waydroid ATV OTA channels, no desktop entry per
Android app (the apps live inside the Cocoon window), and the patched
hwcomposer (fullscreen, scaling, Alt+H) in the overlay while the
vendor image it was built for is in use.
"""
import os
import re
import shutil
import sys

SRC, DST = sys.argv[1], sys.argv[2]
HWC = sys.argv[3] if len(sys.argv) > 3 else None
ID = "io.github.aquilescbt.Cocoon"
ATV = "https://waydroid-atv.github.io/ota/a16-tv"
# datetime of lineage-23.0-20260403-MAINLINE-waydroid_tv_x86_64-vendor.zip in
# the ATV OTA: the image the bundled hwcomposer was built for
HWC_VENDOR_DATETIMES = ["1775149178"]

if os.path.exists(DST):
    raise SystemExit(f"{DST} already exists")
shutil.copytree(SRC, DST, ignore=shutil.ignore_patterns(".git", ".github", ".abstruse.yml", "debian", "FUNDING.yml"))


def path(rel):
    return os.path.join(DST, rel)


def edit(rel, *pairs, regex=False):
    """Replace each (old, new) pair; plain pairs must occur at least once."""
    p = path(rel)
    s = open(p, encoding="utf-8").read()
    for old, new in pairs:
        if regex:
            s, n = re.subn(old, new, s)
        else:
            n = s.count(old)
            s = s.replace(old, new)
        if n == 0:
            raise SystemExit(f"{rel}: {old!r} not found")
    open(p, "w", encoding="utf-8").write(s)


def move(old, new):
    os.rename(path(old), path(new))


# 1. Command: cocoonctl
move("waydroid.py", "cocoonctl.py")
edit("tools/helpers/arguments.py",
     ('parser = argparse.ArgumentParser(prog="waydroid")', 'parser = argparse.ArgumentParser(prog="cocoonctl")'),
     ("version=tools.config.version)", "version=tools.config.engine_version)"),
     (" /var/lib/waydroid/images)", " /var/lib/cocoon/images)"),
     ('help="set up waydroid specific"', 'help="set up Cocoon specific"'),
     ('help="custom path to waydroid images', 'help="custom path to Android images'),
     ('help="quick check for the waydroid")', 'help="quick check for Cocoon")'),
     ('help="follow the waydroid logfile")', 'help="follow the Cocoon engine logfile")'),
     ('help="start waydroid, prompting to initialize waydroid first if necessary (default)")',
      'help="start Cocoon, prompting to initialize it first if necessary (default)")'))

# 2. State, data, channels
edit("tools/config/__init__.py",
     ('version = "1.6.3"\n', 'version = "1.6.3"\n'
      '# cocoonctl --version: the Waydroid release it is based on\n'
      'engine_version = version + "-cocoon1"\n'),
     ('"work": "/var/lib/waydroid"', '"work": "/var/lib/cocoon"'),
     ('"/etc/waydroid-extra/images"', '"/etc/cocoon-extra/images"'),
     ('"/usr/share/waydroid-extra/images"', '"/usr/share/cocoon-extra/images"'),
     ('session_defaults["xdg_data_home"] + "/waydroid"', 'session_defaults["xdg_data_home"] + "/cocoon"'),
     ('"/usr/share/waydroid-extra/channels.cfg"', '"/usr/share/cocoon-extra/channels.cfg"'),
     ('"https://ota.waydro.id/system"', f'"{ATV}/system"'),
     ('"https://ota.waydro.id/vendor"', f'"{ATV}/vendor"'))
edit("tools/__init__.py",
     ('args.work + "/waydroid.cfg"', 'args.work + "/cocoon.cfg"'),
     ('args.work + "/waydroid.log"', 'args.work + "/cocoon.log"'),
     ('\'Waydroid is not initialized, run "waydroid init"\'', '\'Cocoon is not initialized, run "cocoonctl init"\''),
     ('"Run waydroid {} -h for usage information."', '"Run cocoonctl {} -h for usage information."'),
     ('"Run waydroid -h for usage information."', '"Run cocoonctl -h for usage information."'),
     ('"See also: <https://github.com/waydroid>"', '"Cocoon\'s engine is based on Waydroid: <https://github.com/waydroid>"'),
     ("\"Run 'waydroid log' for details.\"", "\"Run 'cocoonctl log' for details.\""))
edit("tools/actions/upgrader.py",
     ('"waydroid.prop", "waydroid.cfg"]', '"waydroid.prop", "cocoon.cfg"]'),
     ('tools.config.defaults["lxc"] + "/waydroid"', 'tools.config.defaults["lxc"] + "/cocoon"'),
     ("because Waydroid was configured", "because Cocoon was configured"))

# 3. LXC container "cocoon", bridge cocoon0, AppArmor lxc-cocoon
edit("tools/helpers/lxc.py",
     ('LXC_APPARMOR_PROFILE = "lxc-waydroid"', 'LXC_APPARMOR_PROFILE = "lxc-cocoon"'),
     ('tools.config.defaults["lxc"] + "/waydroid"', 'tools.config.defaults["lxc"] + "/cocoon"'),
     ('"-n", "waydroid"', '"-n", "cocoon"'),
     ('"WayDroid container is {}"', '"Cocoon container is {}"'))
edit("tools/actions/container_manager.py",
     ('tools.config.defaults["lxc"] + "/waydroid/config"', 'tools.config.defaults["lxc"] + "/cocoon/config"'),
     ('"/data/scripts/waydroid-net.sh"', '"/data/scripts/cocoon-net.sh"'),
     ('"Waydroid is not initialized"', '"Cocoon is not initialized"'),
     ('"WayDroid container is {}"', '"Cocoon container is {}"'))
edit("tools/actions/initializer.py",
     ('tools.config.defaults["lxc"] + "/waydroid"', 'tools.config.defaults["lxc"] + "/cocoon"'),
     ('title="Initialize Waydroid"', 'title="Initialize Cocoon"'),
     ('self.set_icon_name("waydroid")', f'self.set_icon_name("{ID}")'),
     ('"\\nWaiting for waydroid container service...\\n"', '"\\nWaiting for the Cocoon container service...\\n"'),
     ('GLib.set_prgname("Waydroid")', 'GLib.set_prgname("Cocoon")'))
for cfg in ("config_base", "config_1", "config_3"):
    edit(f"data/configs/{cfg}", ("/var/lib/waydroid/", "/var/lib/cocoon/"),
         ("/lxc/waydroid/", "/lxc/cocoon/"))
edit("data/configs/config_base", ("# Waydroid LXC Config", "# Cocoon LXC config (from Waydroid)"))
edit("data/configs/config_1", ("lxc.utsname = waydroid", "lxc.utsname = cocoon"),
     ("lxc.network.link = waydroid0", "lxc.network.link = cocoon0"))
edit("data/configs/config_3", ("lxc.uts.name = waydroid", "lxc.uts.name = cocoon"),
     ("lxc.net.0.link = waydroid0", "lxc.net.0.link = cocoon0"))
move("data/scripts/waydroid-net.sh", "data/scripts/cocoon-net.sh")
edit("data/scripts/cocoon-net.sh",
     ('varrun="/run/waydroid-lxc"', 'varrun="/run/cocoon-lxc"'),
     ("/var/lib/waydroid/lxc/waydroid/config", "/var/lib/cocoon/lxc/cocoon/config"),
     ("waydroid0", "cocoon0"),
     ("waydroid-net", "cocoon-net"))
edit("tools/helpers/net.py",
     ('"/var/lib/misc/dnsmasq.waydroid0.leases"', '"/var/lib/misc/dnsmasq.cocoon0.leases"'),
     ("Is Waydroid running?", "Is Cocoon running?"),
     ("Was Waydroid ever running?", "Was Cocoon ever running?"),
     ("ADB connection to Waydroid device", "ADB connection to the Cocoon device"))

aa = "data/configs/apparmor_profiles"
move(f"{aa}/lxc-waydroid", f"{aa}/lxc-cocoon")
move(f"{aa}/adbd", f"{aa}/cocoon-adbd")
move(f"{aa}/android_app", f"{aa}/cocoon-android-app")
AA_NAMES = [
    (r"lxc-waydroid", "lxc-cocoon"),
    # profile names only: /system/bin/adbd (a path) stays
    (r"(?<![\w/.-])adbd(?![\w.-])", "cocoon-adbd"),
    (r"(?<=local/)adbd\b", "cocoon-adbd"),
    (r"(?<![\w/.-])android_app\b", "cocoon-android-app"),
    (r"(?<=local/)android_app\b", "cocoon-android-app"),
]
for f in ("lxc-cocoon", "cocoon-adbd", "cocoon-android-app"):
    s = open(path(f"{aa}/{f}"), encoding="utf-8").read()
    for old, new in AA_NAMES:
        s = re.sub(old, new, s)
    if not s.startswith(f"profile {f} "):
        raise SystemExit(f"{aa}/{f}: profile not renamed")
    open(path(f"{aa}/{f}"), "w", encoding="utf-8").write(s)

# 4. D-Bus: io.github.aquilescbt.Cocoon.Container / .Session / .Initializer
for root, _, files in os.walk(path("tools")):
    for f in files:
        if f.endswith(".py"):
            rel = os.path.relpath(os.path.join(root, f), DST)
            s = open(path(rel), encoding="utf-8").read()
            t = re.sub(r"\bid\.waydro\.(\w+)", ID + r".\1", s)
            if t != s:
                open(path(rel), "w", encoding="utf-8").write(t)
for old in ("conf", "service", "policy"):
    move(f"dbus/id.waydro.Container.{old}", f"dbus/{ID}.Container.{old}")
    edit(f"dbus/{ID}.Container.{old}", (r"\bid\.waydro\.(\w+)", ID + r".\1"), regex=True)
edit(f"dbus/{ID}.Container.service",
     ("Exec=/usr/bin/waydroid -w container start", "Exec=/usr/bin/cocoonctl -w container start"),
     ("SystemdService=waydroid-container.service", "SystemdService=cocoon-container.service"))
edit(f"dbus/{ID}.Container.policy",
     ("<vendor>Waydroid</vendor>", "<vendor>Cocoon</vendor>"),
     ("<vendor_url>https://waydro.id</vendor_url>", "<vendor_url>https://github.com/aquilescbt</vendor_url>"),
     ("Waydroid Initialization", "Cocoon Initialization"),
     ("Initialize Waydroid with", "Initialize Cocoon with"))
move("systemd/waydroid-container.service", "systemd/cocoon-container.service")
edit("systemd/cocoon-container.service",
     ("Description=Waydroid Container", "Description=Cocoon Android container"),
     ("BusName=id.waydro.Container", f"BusName={ID}.Container"),
     ("ExecStart=/usr/bin/waydroid container start", "ExecStart=/usr/bin/cocoonctl container start"))

# 5. Android apps stay inside the Cocoon window: no desktop entry per app
edit("tools/services/user_manager.py",
     ("apps_dir.glob('waydroid.*.desktop')", "apps_dir.glob('cocoon.*.desktop')"),
     ('apps_dir.glob("waydroid.*.desktop")', 'apps_dir.glob("cocoon.*.desktop")'),
     ('f"waydroid.{packageName}.desktop"', 'f"cocoon.{packageName}.desktop"'),
     ("f\"waydroid.{appInfo['packageName']}.desktop\"", "f\"cocoon.{appInfo['packageName']}.desktop\""),
     ('f"waydroid app launch {packageName}"', 'f"cocoonctl app launch {packageName}"'),
     ('f"waydroid app intent ', 'f"cocoonctl app intent '),
     ('["X-WayDroid-App"]', '["X-Cocoon-App"]'),
     ('''    def updateDesktopFile(appInfo):
        if appInfo is None:
            return
''', '''    def updateDesktopFile(appInfo):
        # Cocoon: the apps are opened from Android TV's own launcher, in the
        # Cocoon window; a desktop entry would open them outside it
        return
        if appInfo is None:
            return
'''))

# 6. Messages
edit("tools/actions/prop.py", ('"WayDroid session is stopped"', '"Cocoon session is stopped"'))
edit("tools/actions/app_manager.py", ('"WayDroid session is stopped"', '"Cocoon session is stopped"'),
     ('"Starting waydroid session"', '"Starting the Cocoon session"'))
edit("tools/actions/session_manager.py",
     ("please don't start a Waydroid session with 'sudo'!", "please don't start a Cocoon session with 'sudo'!"),
     ('"WayDroid container is not listening"', '"The Cocoon container service is not listening"'))
edit("tools/helpers/drivers.py", ('for waydroid not found', 'for Cocoon not found'))
edit("tools/helpers/run_core.py", ("\" 'waydroid -t'.\")", "\" 'cocoonctl -t'.\")"))
move("README.md", "README.waydroid.md")
with open(path("README.md"), "w", encoding="utf-8") as f:
    f.write("""# Cocoon engine (cocoonctl)

Cocoon's Android engine: a copy of [Waydroid](https://github.com/waydroid/waydroid)
%s, made by `tools/make-engine.py` in the Cocoon sources. Only the host
side is renamed (command, state in /var/lib/cocoon, data in
~/.local/share/cocoon, container, bridge cocoon0, D-Bus names, AppArmor
profiles); the Android images see the same Waydroid they were built for.
Waydroid's own README is in README.waydroid.md.

License: GPL-3.0-or-later, like Waydroid.
""" % ("1.6.3"))
edit("tools/actions/bugreport.py",
     ('TARBALL = "waydroid-bugreport.tar.xz"', 'TARBALL = "cocoon-bugreport.tar.xz"'),
     ("/var/lib/waydroid/waydroid.log", "/var/lib/cocoon/cocoon.log"),
     ("/var/lib/waydroid/waydroid.cfg", "/var/lib/cocoon/cocoon.cfg"),
     ("/var/lib/waydroid/", "/var/lib/cocoon/"),
     ("Waydroid container manager logs", "Cocoon container manager logs"),
     ("Waydroid configuration files", "Cocoon configuration files"),
     ("Waydroid session not found", "Cocoon session not found"),
     ("Waydroid will collect logs", "Cocoon will collect logs"))

# 7. The patched hwcomposer, in the overlay while its vendor image is in use
if HWC:
    dst = path("data/overlay/vendor/lib64/hw/hwcomposer.waydroid.so")
    os.makedirs(os.path.dirname(dst))
    shutil.copy2(HWC, dst)
edit("tools/helpers/images.py", ("def mount_rootfs(args, images_dir, session):\n",
'''# Cocoon: the patched hwcomposer (fullscreen, scaling, Alt+H) ships
# with the engine. It only fits the vendor image it was built for, so it is in
# the overlay while that image is in use, and taken out otherwise. A file put
# there by hand (no .cocoon marker next to it) is left alone.
COCOON_HWC = tools.config.tools_src + "/data/overlay/vendor/lib64/hw/hwcomposer.waydroid.so"
COCOON_HWC_VENDORS = %r


def cocoon_overlay(args, cfg):
    import filecmp
    dst = tools.config.defaults["overlay"] + "/vendor/lib64/hw/hwcomposer.waydroid.so"
    marker = dst + ".cocoon"
    ours = os.path.exists(marker) or not os.path.exists(dst)
    fits = os.path.isfile(COCOON_HWC) and \\
        cfg["waydroid"].get("vendor_datetime") in COCOON_HWC_VENDORS
    if not ours:
        return
    if fits:
        if not (os.path.isfile(dst) and filecmp.cmp(COCOON_HWC, dst, shallow=False)):
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.copyfile(COCOON_HWC, dst)
            os.chmod(dst, 0o644)
            open(marker, "w").close()
            logging.info("Cocoon hwcomposer added to the overlay")
    elif os.path.exists(marker):
        for f in (dst, marker):
            if os.path.exists(f):
                os.remove(f)
        logging.info("Cocoon hwcomposer taken out of the overlay (other vendor image)")


def mount_rootfs(args, images_dir, session):
''' % HWC_VENDOR_DATETIMES))
s = open(path("tools/helpers/images.py"), encoding="utf-8").read()
# call it before the overlays are mounted
anchor = '    if cfg["waydroid"]["mount_overlays"] == "True":\n        try:'
if anchor not in s:
    raise SystemExit("images.py: overlay anchor not found")
s = s.replace(anchor, '    cocoon_overlay(args, cfg)\n' + anchor, 1)
for mod in ("shutil", "logging"):
    if not re.search(rf"^import {mod}$", s, re.M):
        s = f"import {mod}\n" + s
open(path("tools/helpers/images.py"), "w", encoding="utf-8").write(s)

# 8. Not installed by Cocoon: Waydroid's own launcher, menu, icon and metainfo
for f in ("Waydroid.desktop", "waydroid.market.desktop", "waydroid.app.install.desktop",
          "waydroid.directory", "waydroid.menu", "id.waydro.waydroid.metainfo.xml", "AppIcon.png"):
    os.remove(path(f"data/{f}"))
os.remove(path("Makefile"))

# 10. Cocoon's own commands, for the Settings and the Cocoon window: a few
#     fixed changes inside Android that the desktop user may make without a
#     password (the container service runs them as root, for the session's
#     own user only). The code is in tools/engine/ next to this script.
EXTRA = os.path.join(os.path.dirname(os.path.abspath(__file__)), "engine")
shutil.copy2(os.path.join(EXTRA, "cocoon.py"), path("tools/helpers/cocoon.py"))
edit("tools/helpers/__init__.py",
     ("import tools.helpers.props\n", "import tools.helpers.props\nimport tools.helpers.cocoon\n"))
GET_SESSION = ('    @helpers.logging.log_exceptions\n'
               '    @dbus.service.method("io.github.aquilescbt.Cocoon.ContainerManager", '
               "in_signature='', out_signature='a{ss}')\n"
               '    def GetSession(self):')
edit("tools/actions/container_manager.py",
     (GET_SESSION, open(os.path.join(EXTRA, "container-manager-methods.py"), encoding="utf-8").read() + GET_SESSION))
edit("tools/helpers/arguments.py",
     ("def arguments_bugreport(subparser):",
      "def arguments_setup_wizard(subparser):\n"
      "    ret = subparser.add_parser(\"setup-wizard\", help=\"turn the Android TV setup assistant on or off\")\n"
      "    ret.add_argument(\"state\", choices=[\"status\", \"on\", \"off\"])\n"
      "    return ret\n\n"
      "def arguments_media_volume(subparser):\n"
      "    ret = subparser.add_parser(\"media-volume\", help=\"put the Android media volume at the top\")\n"
      "    ret.add_argument(\"level\", choices=[\"max\"])\n"
      "    return ret\n\n"
      "def arguments_media_playing(subparser):\n"
      "    return subparser.add_parser(\"media-playing\", help=\"whether Android is playing a video or media\")\n\n"
      "def arguments_bugreport(subparser):"),
     ("    arguments_bugreport(sub)\n",
      "    arguments_bugreport(sub)\n    arguments_setup_wizard(sub)\n    arguments_media_volume(sub)\n"
      "    arguments_media_playing(sub)\n"))
edit("tools/__init__.py",
     ("        elif args.action == \"bugreport\":\n            actions.bugreport(args)\n",
      "        elif args.action == \"bugreport\":\n            actions.bugreport(args)\n"
      "        elif args.action == \"setup-wizard\":\n"
      "            print(helpers.cocoon.client_setup_wizard(args.state))\n"
      "        elif args.action == \"media-volume\":\n"
      "            print(helpers.cocoon.client_media_volume())\n"
      "        elif args.action == \"media-playing\":\n"
      "            print(helpers.cocoon.client_media_playing())\n"))

# 11. After "Reiniciar (atualizar as configurações)" (cocoonctl upgrade -o)
#     or a container restart, Android comes back on screen: the session was
#     started in the background and Cocoon asked for the full UI only once
edit("tools/actions/upgrader.py",
     ("        try:\n            container.Start(args.session)\n",
      "        try:\n"
      "            # Cocoon: back on screen, not in the background (foreground after restart)\n"
      "            args.session[\"background_start\"] = \"false\"\n"
      "            container.Start(args.session)\n"))
edit("tools/actions/container_manager.py",
     ("    if status == \"RUNNING\":\n        helpers.lxc.stop(args)\n        helpers.lxc.start(args)\n",
      "    if status == \"RUNNING\":\n        helpers.lxc.stop(args)\n"
      "        helpers.cocoon.foreground_after_restart(args)\n        helpers.lxc.start(args)\n"))

# 12. A new Android starts with the media volume at the top. The Android TV
#     images start media at 20 of 25, which made Android quieter than the
#     desktop; at the top only the GNOME volume counts. AudioService reads
#     ro.config.media_vol_default at boot and ignores a value above the top.
#     It only counts while Android has no saved volume: an Android that
#     already has one is lifted once by the Cocoon window.
edit("tools/helpers/images.py",
     ("    dpi = cfg[\"lcd_density\"]\n",
      "    props.append(\"ro.config.media_vol_default=25\")  # Cocoon\n"
      "    dpi = cfg[\"lcd_density\"]\n"))

# 13. Android notifications on the desktop carry the Cocoon icon. There is
#     no desktop entry per Android app (the apps live inside the Cocoon
#     window), so GNOME shows the Android app name with this icon.
edit("tools/services/notification_manager.py",
     ("        app_icon = \"\"\n",
      "        app_icon = \"io.github.aquilescbt.Cocoon\"  # Cocoon: no desktop entry per app\n"))

# 9. Nothing user-facing may still say Waydroid
left = []
for root, _, files in os.walk(DST):
    for f in files:
        if not f.endswith((".py", ".sh", ".service", ".conf", ".policy")):
            continue
        p = os.path.join(root, f)
        for i, line in enumerate(open(p, encoding="utf-8"), 1):
            if re.search(r"(logging\.\w+|print|raise \w+|help=|title=)\(?.*['\"][^'\"]*\bWay[Dd]roid\b", line) \
                    and '"Waydroid"' not in line and "based on Waydroid" not in line:
                left.append(f"{os.path.relpath(p, DST)}:{i}: {line.strip()}")
if left:
    print("still says Waydroid:\n  " + "\n  ".join(left))
print("ok:", DST)
