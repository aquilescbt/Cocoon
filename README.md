# Cocoon 0.3.1

Android TV in a GNOME window. Android runs in Cocoon's own engine
(cocoonctl, a copy of Waydroid) and draws into an embedded Wayland
compositor (Casilda); video buffers are handed straight to GNOME through GTK
graphics offload. The waydroid package is not needed.

## Layout

- `src/cocoon.c`, `data/`, `meson.build`, `po/`: the Cocoon application
  (GPL-3.0-or-later). The interface follows the system language (gettext)
  and the system light or dark style (libadwaita). The Home button in the
  header bar sends the Home key to Android (like Alt+H). `cocoon --settings`
  opens the Settings (in the running Cocoon, or in a new one). The icon is
  `data/icons/io.github.aquilescbt.Cocoon.png` (512 px), installed at every
  size from `data/icons/hicolor/`; Android notifications on the desktop
  carry it too.
- `src/settings/`, `data/settings/`, `po-settings/`: the Settings, written in
  C inside Cocoon since 0.3.0 (an AdwDialog opened by the ⋮ button; GPL-3.0).
  They port the pages, the privileged transactions and the extension manager
  of Waydroid Helper 0.3.6: Home, Details (shared folders, Google Play ID),
  System, Extensions (catalog, install, update, uninstall, settings, hooks,
  systemd user units, seccomp) and Scripts (in a VTE terminal). They use
  libsoup 3, json-glib, libyaml and VTE. The administrator steps still go
  through `waydroid-cli` with pkexec, and shared folders through the
  `id.waydro.Mount` service, as before. `tools/make-settings-po.py` builds
  `po-settings/` from the old Settings catalogues plus `po-settings/extra/`
  (translations written for the C version). Debug builds read
  `COCOON_SETTINGS_OPEN` and `COCOON_SETTINGS_CLICK` (open a page, press
  buttons) for tests; release builds have no such hooks.
- `engine/`: Cocoon's Android engine, generated from Waydroid 1.6.3
  (https://github.com/waydroid/waydroid) with `tools/make-engine.py`.
  GPL-3.0-or-later. Only the host side is renamed:

  | Waydroid | Cocoon |
  | --- | --- |
  | `waydroid` | `cocoonctl` |
  | `/var/lib/waydroid` (`waydroid.cfg`, `waydroid.log`) | `/var/lib/cocoon` (`cocoon.cfg`, `cocoon.log`) |
  | `~/.local/share/waydroid` | `~/.local/share/cocoon` |
  | LXC container `waydroid`, bridge `waydroid0` | `cocoon`, `cocoon0` |
  | `waydroid-container.service` | `cocoon-container.service` |
  | D-Bus `id.waydro.*` | `io.github.aquilescbt.Cocoon.*` |
  | AppArmor `lxc-waydroid`, `adbd`, `android_app` | `lxc-cocoon`, `cocoon-adbd`, `cocoon-android-app` |

  What the Android images read is unchanged (`waydroid.*` and
  `persist.waydroid.*` properties, `/vendor/waydroid.prop`, binder service
  names, OTA layout). Defaults: the Waydroid ATV OTA channels, and no
  desktop entry per Android app (the apps live inside the Cocoon window).
- `ext/hwcomposer/`: the patched `hwcomposer.waydroid.so` (release
  hwcomposer-20260403-ce61fbc-r3 of aquilescbt/waydroid-androidtv-builds,
  Apache-2.0 and MIT, see `ext/hwcomposer/README.md`): fullscreen, scaling
  without restarting Android, Alt+H, and no title bar of its own (Cocoon has
  its header bar). The engine puts it in
  the overlay only while the vendor image it was built for
  (lineage-23.0-20260403) is in use, and never replaces a file put there by
  hand. A new Android starts with the media volume at the top
  (`ro.config.media_vol_default=25` in `waydroid.prop`).
- `casilda-patches/`: the 8 patches applied to Casilda
  (https://gitlab.gnome.org/jpu/casilda, commit 3f5ad69): viewport source
  rectangle, graphics offload, building with GTK 4.22,
  `casilda_compositor_send_key()` (for the Home button), keyboard focus for
  windows that start fullscreen, popups (tooltips, menus) kept inside the
  compositor when they are moved, hiding the cursor when the client asks for
  none, keeping an embedded window maximized (LGPL-2.1-only, see
  `casilda-patches/README.md`). The package links Casilda with wlroots
  0.20.3, statically.
- `settings/`: the old Python Settings, generated from Waydroid Helper
  (https://github.com/ayasa520/waydroid-helper, commit 494f099) with
  `tools/rebrand-settings.py` (which runs `tools/settings-use-engine.py`),
  `tools/icons.py` and `tools/settings-c-gui.py`. GPL-3.0-or-later. The
  gamepad pictures of Waydroid Helper are left out: they come from the Valve
  Steam client and are not under a free license (Cocoon never used them).
  Since 0.3.0 the
  package keeps only what runs without a window: the shared folders service
  (`cocoon-settings --start-mount`), the user monitor
  (`cocoon-settings --start-monitor`) and the administrator helper
  (`waydroid-cli`). `cocoon-settings` alone opens the Settings in Cocoon.
- `i18n/`: translations. `cocoon_translations.py` holds the Cocoon window
  strings (`tools/make-cocoon-po.py` writes `po/*.po`); `pt_PT.json` holds the
  European Portuguese translation of Cocoon Settings (`tools/build-po.py`
  writes `settings/po/pt_PT.po`); `tools/rename-product.py` makes the
  Settings say Cocoon instead of Waydroid in every language, English
  included (`settings/po/en.po`).
- `packaging/build-deb.sh`: builds everything and creates the .deb on
  Ubuntu 26.04.
- `test/`: the fake engine (`fake-engine/cocoonctl`) and the client that
  mimics Android (`fake-android.c`, which also logs the keys it gets), used
  in tests.

## Moving from Waydroid

When Android TV was installed with the waydroid package, Cocoon's first-run
page says so and "Install Cocoon" moves it over: the images
(`/var/lib/waydroid/images` to `/var/lib/cocoon/images`), the configuration
(so nothing is downloaded again), the overlay (extensions) and the Android data
(`~/.local/share/waydroid` to `~/.local/share/cocoon`). The Google Play
switch follows the earlier install.

## Dependencies

`python3-gbinder` is not in the Ubuntu archive: it comes from the Waydroid
repository (repo.waydro.id), which has to stay configured. Since 0.3.0 the
Python GTK libraries (PyGObject GTK/Adwaita/VTE typelibs, httpx, aiofiles,
PyYAML, pywayland, pycairo) are no longer needed.

## Languages

Cocoon: English, German, Spanish, French, Italian, Portuguese (Portugal and
Brazil), Russian and Simplified Chinese. Settings: English, European
Portuguese and Simplified Chinese complete; German, Russian and Traditional
Chinese in part, as in the old Settings (missing strings and the other
languages fall back to English).

## License

Cocoon is free software. Each part keeps the license of the work it comes
from:

| Part | License | Copyright |
| --- | --- | --- |
| `src/`, `data/`, `po/`, `po-settings/`, `i18n/`, `tools/`, `test/`, `packaging/`, `meson.build` | GPL-3.0-or-later (`COPYING`) | 2027 aquilescbt |
| `src/settings/`, `data/settings/`, `po-settings/` (ported from Waydroid Helper) | GPL-3.0-or-later (`COPYING`) | 2024 rikka (ayasa520) and contributors; the C port 2027 aquilescbt |
| `engine/` (from Waydroid 1.6.3) | GPL-3.0-or-later (`engine/LICENSE`) | Waydroid contributors; changes for Cocoon 2027 aquilescbt |
| `settings/` (from Waydroid Helper, commit 494f099) | GPL-3.0-or-later (`settings/COPYING`); `settings/waydroid_helper/controller/third_party/` (scrcpy server) Apache-2.0 | rikka (ayasa520) and contributors; changes for Cocoon 2027 aquilescbt |
| `casilda-patches/` (patches on Casilda) | LGPL-2.1-only (`casilda-patches/COPYING.LGPL-2.1`) | 2027 aquilescbt |
| `ext/hwcomposer/`, `engine/data/overlay/` (binary built from android_hardware_waydroid) | Apache-2.0 and MIT (`ext/hwcomposer/`) | The Android Open Source Project, the Waydroid Project, Benjamin Franzke, Intel Corporation, Collabora Ltd. |
| `data/icons/` (the Cocoon icon) | GPL-3.0-or-later (`COPYING`) | 2027 aquilescbt |

The changes made for Cocoon are described in this README, in the tools that
make `engine/` and `settings/` (`tools/make-engine.py`,
`tools/rebrand-settings.py`, `tools/settings-use-engine.py`,
`tools/settings-c-gui.py`) and in the commit history.

The .deb also contains Casilda (LGPL-2.1-only, Juan Pablo Ugarte) and
wlroots 0.20.3 (MIT, statically linked into Casilda); its
`/usr/share/doc/cocoon/copyright` lists every part with its notice.

Extensions (GApps, microG, Widevine, ARM translation and others) are not
part of Cocoon: the Settings download them on request from their own
sources, under their own terms.
