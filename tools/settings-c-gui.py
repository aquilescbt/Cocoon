#!/usr/bin/env python3
"""Since Cocoon 0.3.0 the Settings window is written in C inside Cocoon.

usage: settings-c-gui.py <settings tree>

The Python package stays for what runs without a window: the shared folders
service (--start-mount), the user monitor (--start-monitor) and the
administrator helper (waydroid-cli). Started without those options,
cocoon-settings now opens the Settings inside Cocoon (cocoon --settings)
instead of the old Python window.

It also removes the gamepad pictures (data/gamepads): Waydroid Helper took
them from the Valve Steam client and they are not under a free license.
Cocoon never used them (the embedded window and its gamepad support are
off). Running it twice changes nothing.
"""
import os
import re
import shutil
import sys

tree = sys.argv[1]
path = os.path.join(tree, "waydroid_helper", "waydroid-helper.in")
text = open(path, encoding="utf-8").read()

old = """    else:
        start_gui(emulator=args.emulator)
"""
new = """    else:
        # Cocoon 0.3.0: the Settings window lives inside Cocoon (written in C)
        os.execvp("cocoon", ["cocoon", "--settings"])
"""
if new not in text:
    if old not in text:
        raise SystemExit(f"{path}: the GUI start was not found")
    text = text.replace(old, new)
    open(path, "w", encoding="utf-8").write(text)
    print(f"{path}: cocoon-settings opens the Settings inside Cocoon")
else:
    print(f"{path}: already done")

gamepads = os.path.join(tree, "data", "gamepads")
if os.path.isdir(gamepads):
    shutil.rmtree(gamepads)
    print(f"{gamepads}: removed (Valve assets, not free)")
gresource = os.path.join(tree, "data", "io.github.aquilescbt.Cocoon.Settings.gresource.xml")
text = open(gresource, encoding="utf-8").read()
kept = re.sub(r"[ \t]*<file>gamepads/[^<]*</file>\n", "", text)
if kept != text:
    open(gresource, "w", encoding="utf-8").write(kept)
    print(f"{gresource}: no gamepad pictures")
