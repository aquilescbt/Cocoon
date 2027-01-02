# Cocoon engine (cocoonctl)

Cocoon's Android engine: a copy of [Waydroid](https://github.com/waydroid/waydroid)
1.6.3, made by `tools/make-engine.py` in the Cocoon sources. Only the host
side is renamed (command, state in /var/lib/cocoon, data in
~/.local/share/cocoon, container, bridge cocoon0, D-Bus names, AppArmor
profiles); the Android images see the same Waydroid they were built for.
Waydroid's own README is in README.waydroid.md.

License: GPL-3.0-or-later, like Waydroid.
