#!/bin/bash
# Build Cocoon and create the .deb for Ubuntu 26.04 (runs on Ubuntu 26.04).
#
#   /build/wlroots      wlroots 0.20.3 (Ubuntu 26.04 only ships 0.19)
#   /build/casilda      Casilda with the 8 Cocoon patches
#   /build/cocoon       the Cocoon application
#   /build/settings     what stays of the Python Settings: the shared folders
#                       service, the user monitor and the administrator helper
#   /build/engine       Cocoon's Android engine, cocoonctl (tools/make-engine.py)
set -euo pipefail

W=/build
VERSION=${VERSION:-0.3.1}
ARCH=$(dpkg --print-architecture)
MULTIARCH=$(dpkg-architecture -qDEB_HOST_MULTIARCH)
DEV=$W/dev-prefix
PKG=$W/pkgroot
PRIV=/usr/lib/$MULTIARCH/cocoon
ENGINE=/usr/lib/cocoon/engine
ID=io.github.aquilescbt.Cocoon

export PKG_CONFIG_PATH=$DEV/lib/$MULTIARCH/pkgconfig:$DEV/share/pkgconfig

step () { echo; echo "==> $*"; }

step "wlroots 0.20.3, static (linked into the Casilda library)"
[ -f $W/b-wlroots/build.ninja ] || meson setup $W/b-wlroots $W/wlroots --prefix=$DEV \
  --buildtype=release -Ddefault_library=static -Db_staticpic=true \
  -Dbackends= -Drenderers= -Dallocators= -Dsession=disabled -Dxwayland=disabled \
  -Dexamples=false -Dxcb-errors=disabled -Dcolor-management=disabled -Dlibliftoff=disabled
ninja -C $W/b-wlroots install > /dev/null

step "Casilda with graphics offload, as a private library of Cocoon"
[ -f $W/b-casilda/build.ninja ] || meson setup $W/b-casilda $W/casilda --prefix=$DEV \
  --buildtype=release -Dwerror=true
ninja -C $W/b-casilda install > /dev/null

step "Cocoon"
[ -f $W/b-cocoon/build.ninja ] || meson setup $W/b-cocoon $W/cocoon --prefix=/usr --buildtype=release
ninja -C $W/b-cocoon
[ -f $W/b-settings/build.ninja ] || meson setup $W/b-settings $W/settings --prefix=/usr \
  -Dembedded_window=disabled -Dgamepad=disabled \
  -Dsystemd-system-unit-dir=/usr/lib/systemd/system -Dsystemd-user-unit-dir=/usr/lib/systemd/user
ninja -C $W/b-settings > /dev/null

step "Package"
test -d $PKG && find $PKG -mindepth 1 -delete
mkdir -p $PKG/DEBIAN
DESTDIR=$PKG meson install -C $W/b-cocoon --no-rebuild > /dev/null
DESTDIR=$PKG meson install -C $W/b-settings --no-rebuild > /dev/null
# Since 0.3.0 the Settings window is written in C inside Cocoon. Of the
# Python Settings only what runs without a window is kept: the shared folders
# service (--start-mount), the user monitor (--start-monitor) and the
# administrator helper (waydroid-cli). cocoon-settings alone opens the
# Settings in Cocoon (cocoon --settings).
WH=$PKG/usr/share/waydroid-helper
for d in controller ui compat_widget extensions config; do rm -r "$WH/waydroid_helper/$d"; done
for f in main models model_controller sdk waydroid extensions_page cage_command; do
  rm -f "$WH/waydroid_helper/$f.py"
done
rm -r "$WH/data"
rm -f "$WH/waydroid-helper.gresource" \
  $PKG/usr/share/icons/hicolor/scalable/apps/$ID.Settings.svg \
  $PKG/usr/share/icons/hicolor/symbolic/apps/$ID.Settings-symbolic.svg \
  $PKG/usr/share/applications/$ID.Settings.desktop \
  $PKG/usr/share/metainfo/$ID.Settings.metainfo.xml \
  $PKG/usr/share/glib-2.0/schemas/$ID.Settings.gschema.xml
install -d $PKG$PRIV
cp -a $DEV/lib/$MULTIARCH/libcasilda-1.0.so.* $PKG$PRIV/
strip --strip-unneeded $PKG/usr/bin/cocoon $PKG$PRIV/libcasilda-1.0.so.*.*

step "Android engine (cocoonctl)"
E=$W/engine
install -d $PKG$ENGINE $PKG/usr/bin
cp -a $E/cocoonctl.py $E/tools $E/data $E/README.md $E/LICENSE $PKG$ENGINE/
find $PKG$ENGINE -name '*.pyc' -delete
find $PKG$ENGINE -name __pycache__ -type d -empty -delete
chmod 0755 $PKG$ENGINE/cocoonctl.py $PKG$ENGINE/data/scripts/cocoon-net.sh
ln -s ../lib/cocoon/engine/cocoonctl.py $PKG/usr/bin/cocoonctl
install -Dm0644 $E/systemd/cocoon-container.service $PKG/usr/lib/systemd/system/cocoon-container.service
install -Dm0644 $E/dbus/$ID.Container.conf $PKG/usr/share/dbus-1/system.d/$ID.Container.conf
install -Dm0644 $E/dbus/$ID.Container.service $PKG/usr/share/dbus-1/system-services/$ID.Container.service
install -Dm0644 $E/dbus/$ID.Container.policy $PKG/usr/share/polkit-1/actions/$ID.Container.policy
AA=$E/data/configs/apparmor_profiles
install -Dm0644 $AA/cocoon-adbd $PKG/etc/apparmor.d/cocoon-adbd
install -Dm0644 $AA/cocoon-android-app $PKG/etc/apparmor.d/cocoon-android-app
install -Dm0644 $AA/lxc-cocoon $PKG/etc/apparmor.d/lxc/lxc-cocoon
printf '/etc/apparmor.d/cocoon-adbd\n/etc/apparmor.d/cocoon-android-app\n/etc/apparmor.d/lxc/lxc-cocoon\n' \
  > $PKG/DEBIAN/conffiles

DOC=$PKG/usr/share/doc/cocoon
install -d $DOC/casilda-patches
cp $W/casilda-patches/*.patch $DOC/casilda-patches/
cat > $DOC/copyright <<EOF
Cocoon $VERSION

Cocoon (/usr/bin/cocoon) and its icon
(/usr/share/icons/hicolor/*/apps/$ID.png)
  © 2027 aquilescbt — GPL-3.0-or-later

Cocoon Settings (inside /usr/bin/cocoon, /usr/share/cocoon/settings)
  A C port of the settings, scripts and extension manager of Waydroid Helper
  0.3.6, https://github.com/ayasa520/waydroid-helper
  © 2024 rikka (ayasa520) and contributors — GPL-3.0-or-later
  Changed for Cocoon (name, Android starting in the Cocoon window, Cocoon's
  own engine, options that do not fit Cocoon hidden). The devices list,
  scripts and symbolic icons in /usr/share/cocoon/settings come from it too.

Shared folders service, user monitor and administrator helper
(/usr/bin/cocoon-settings, /usr/bin/waydroid-cli, /usr/share/waydroid-helper)
  From Waydroid Helper 0.3.6 (Python and shell, GPL-3.0-or-later), changed
  for Cocoon.

Android engine (/usr/bin/cocoonctl, $ENGINE)
  Based on Waydroid 1.6.3, https://github.com/waydroid/waydroid
  © Waydroid contributors — GPL-3.0-or-later
  Host side renamed for Cocoon (command, /var/lib/cocoon, container,
  bridge cocoon0, D-Bus names, AppArmor profiles), Waydroid ATV channels by
  default, no desktop entry per Android app.

Android display driver ($ENGINE/data/overlay/vendor/lib64/hw/hwcomposer.waydroid.so)
  Built from https://github.com/WayDroid-ATV/android_hardware_waydroid,
  commit ce61fbc, with the patches of
  https://github.com/aquilescbt/waydroid-androidtv-builds (release
  hwcomposer-20260403-ce61fbc-r3): fullscreen, scaling, Alt+H, no title bar
  of its own.
  © The Android Open Source Project, the Waydroid Project — Apache-2.0
  wayland-hwc.cpp and wayland-hwc.h in it: © 2011 Benjamin Franzke,
  © 2010 Intel Corporation, © 2014 Collabora Ltd., © 2021 Waydroid Project
  — MIT (the notice is at the end of this file).
  Only used with the vendor image lineage-23.0-20260403.

Casilda ($PRIV/libcasilda-1.0.so.*)
  https://gitlab.gnome.org/jpu/casilda, commit 3f5ad69
  © Juan Pablo Ugarte — LGPL-2.1-only
  With the patches in casilda-patches/ (viewport source rectangle, graphics
  offload, building with GTK 4.22, sending a key from the application,
  keyboard focus for fullscreen windows, popups kept inside when moved,
  hiding the cursor when the client asks, keeping embedded windows
  maximized). It can be replaced by another build with
  the same interface.

wlroots 0.20.3 (statically linked into Casilda)
  https://gitlab.freedesktop.org/wlroots/wlroots — MIT (the notice is at the
  end of this file).

The full GPL, LGPL and Apache-2.0 texts are in /usr/share/common-licenses.
EOF
{ echo; echo "MIT notice of wlroots:"; echo; cat $W/wlroots/LICENSE
  echo; echo "MIT notice of the hwcomposer's wayland-hwc.cpp and wayland-hwc.h:"; echo
  sed -n '/^Copyright/,$p' $W/cocoon/ext/hwcomposer/LICENSE-MIT; } >> $DOC/copyright
gzip -9n -c > $DOC/changelog.Debian.gz <<EOF
cocoon ($VERSION) resolute; urgency=low

  * The Settings are written in C inside Cocoon: they open at once (about
    10 ms instead of starting a Python program each time) and no longer need
    the Python GTK libraries. Same pages: Home, Details (shared folders,
    Google Play ID), System, Extensions and Scripts. The shared folders
    service, the user monitor and the administrator helper stay as they were.
  * cocoon --settings (and cocoon-settings) opens the Settings in Cocoon.
  * New Cocoon icon, everywhere: the launcher, the window and dock, the
    About dialog, the first-run and status pages, and Android notifications
    on the desktop. The Settings no longer have an icon of their own.
  * Settings: translated script details, the "Script information" labels and
    the GSF dialog title; the graphics details ask to start Android instead
    of opening Cocoon.
  * The Settings follow the Android session that Cocoon sees (start, stop,
    restart) right away.
  * Cocoon's own Android engine (cocoonctl, from Waydroid
    1.6.3), so the waydroid package is no longer needed. Android TV
    installed with Waydroid is moved over without downloading it again.
  * The patched hwcomposer (fullscreen, scaling, Alt+H) comes with Cocoon.
    Since 0.2.7 it has no title bar of its own (Cocoon has its header bar).
  * Home button in the header bar (the Home key, like Alt+H).
  * "Cocoon" instead of "Waydroid" and "Android TV" in the interface.
  * What Waydroid left behind is removed without the terminal: its files in
    /var/lib/waydroid (once Android TV is in Cocoon) and its app launchers.
  * Settings: readable option names; options that do not fit Cocoon are
    hidden (multi-window, paddings, navigation bar, overlay, images path,
    suspend); the arrow of the home row is a button. A screen size chosen
    in the Settings is kept by Cocoon.
  * Tooltips and menus no longer cut off at the edge of the Settings
    (Casilda keeps moved popups inside).
  * Settings: the tab with the Android options is called System.
  * Settings, System tab: switch for the Android TV setup assistant (skips
    the remote pairing screen), without a password (new cocoonctl
    setup-wizard command).
  * The Android media volume starts at the top (25): a new Android through
    ro.config.media_vol_default, an existing one lifted once by Cocoon. The
    "Maximum" button of the Settings is gone.
  * The Android volume is put at the top once, so Android no longer sounds
    quieter than the rest of the desktop.
  * The mouse pointer disappears when it has not moved for a while and comes
    back when it moves, as with Waydroid on the desktop (Casilda now hides
    the cursor when Android asks).
  * Settings: shared folders use the Cocoon data folder; "Install Cocoon"
    (shown when Android is not installed) opens Cocoon's first page instead
    of doing nothing.
  * The screen stays on while Android plays a video or media (like a
    video player) and dims as usual otherwise (new cocoonctl
    media-playing command).
  * "Reiniciar (atualizar as configurações)" and container restarts bring
    Android back into the window instead of leaving it in the background.
  * Dragging or double clicking the title bar of the Settings no longer
    shrinks them inside the dialog.

 -- aquilescbt <aquilescbt@users.noreply.github.com>  $(date -R)
EOF

cat > $PKG/DEBIAN/postinst <<'EOF'
#!/bin/sh
set -e
if [ "$1" = configure ]; then
  glib-compile-schemas /usr/share/glib-2.0/schemas 2>/dev/null || true
  gtk4-update-icon-cache -q -t -f /usr/share/icons/hicolor 2>/dev/null || gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor 2>/dev/null || true
  update-desktop-database -q /usr/share/applications 2>/dev/null || true
  # AppArmor profiles of the engine, with the usual local/ files for changes
  for p in cocoon-adbd cocoon-android-app lxc-cocoon; do
    [ -e /etc/apparmor.d/local/$p ] || { mkdir -p /etc/apparmor.d/local; : > /etc/apparmor.d/local/$p; }
  done
  if command -v apparmor_parser >/dev/null && aa-enabled --quiet 2>/dev/null; then
    apparmor_parser -r -T -W /etc/apparmor.d/cocoon-adbd /etc/apparmor.d/cocoon-android-app \
      /etc/apparmor.d/lxc/lxc-cocoon || true
  fi
  # What the waydroid package left, once Android TV is in Cocoon: never while
  # waydroid is installed or something is mounted there
  if [ -d /var/lib/waydroid ] && [ -f /var/lib/cocoon/images/system.img ] \
     && [ -f /var/lib/cocoon/images/vendor.img ] \
     && ! dpkg-query -W -f='${db:Status-Abbrev}' waydroid 2>/dev/null | grep -q '^ii' \
     && ! grep -q ' /var/lib/waydroid' /proc/mounts; then
    rm -rf --one-file-system /var/lib/waydroid || true
  fi
  if [ -d /run/systemd/system ]; then
    systemctl daemon-reload || true
    systemctl reload dbus.service 2>/dev/null || true
    # the container service starts Android on request (like waydroid-container)
    systemctl enable cocoon-container.service >/dev/null 2>&1 || true
    # restarted to use the new engine, unless Android is open right now
    if [ "$(lxc-info -P /var/lib/cocoon/lxc -n cocoon -sH 2>/dev/null)" = RUNNING ]; then
      systemctl start cocoon-container.service || true
    else
      systemctl restart cocoon-container.service || true
    fi
  fi
fi
EOF
cat > $PKG/DEBIAN/prerm <<'EOF'
#!/bin/sh
set -e
if [ "$1" = remove ] && [ -d /run/systemd/system ]; then
  systemctl stop cocoon-container.service 2>/dev/null || true
  systemctl disable cocoon-container.service >/dev/null 2>&1 || true
fi
EOF
cat > $PKG/DEBIAN/postrm <<'EOF'
#!/bin/sh
set -e
if [ "$1" = remove ] || [ "$1" = purge ]; then
  glib-compile-schemas /usr/share/glib-2.0/schemas 2>/dev/null || true
  gtk4-update-icon-cache -q -t -f /usr/share/icons/hicolor 2>/dev/null || true
  update-desktop-database -q /usr/share/applications 2>/dev/null || true
  [ -d /run/systemd/system ] && systemctl daemon-reload || true
  if command -v apparmor_parser >/dev/null; then
    for p in cocoon-adbd cocoon-android-app lxc-cocoon; do
      echo "profile $p {}" | apparmor_parser -R 2>/dev/null || true
    done
  fi
fi
if [ "$1" = purge ]; then
  rm -f /etc/apparmor.d/local/cocoon-adbd /etc/apparmor.d/local/cocoon-android-app /etc/apparmor.d/local/lxc-cocoon
  # Android TV images and the engine's state (each user's Android data stays
  # in ~/.local/share/cocoon)
  rm -rf /var/lib/cocoon
fi
EOF
chmod 0755 $PKG/DEBIAN/postinst $PKG/DEBIAN/prerm $PKG/DEBIAN/postrm

# Library dependencies, worked out from the binaries
mkdir -p $W/shlibs/debian
printf 'Source: cocoon\n\nPackage: cocoon\nArchitecture: any\n' > $W/shlibs/debian/control
(cd $W/shlibs && dpkg-shlibdeps -O --ignore-missing-info -l$PKG$PRIV \
   $PKG/usr/bin/cocoon $PKG$PRIV/libcasilda-1.0.so.*.* 2>/dev/null) > $W/shlibs/vars
LIBDEPS=$(sed -n 's/^shlibs:Depends=//p' $W/shlibs/vars)

SIZE=$(du -sk --exclude=DEBIAN $PKG | cut -f1)
cat > $PKG/DEBIAN/control <<EOF
Package: cocoon
Version: $VERSION
Architecture: $ARCH
Maintainer: aquilescbt <aquilescbt@users.noreply.github.com>
Installed-Size: $SIZE
Section: video
Priority: optional
Depends: $LIBDEPS, glib-networking, python3, lxc, python3-gbinder, dnsmasq-base, iptables, dbus, polkitd, pkexec, pipewire-pulse | pulseaudio, python3-gi (>= 3.50.0), python3-dbus, fakeroot, adb, e2fsprogs
Recommends: ca-certificates
Suggests: bindfs
Conflicts: waydroid-helper, waydroid
Replaces: waydroid-helper
Description: Android TV in a GNOME window
 Cocoon shows Android TV in a window with a GNOME header bar, through the
 Casilda compositor, with video buffers handed straight to the graphics
 card. Android runs in Cocoon's own engine, cocoonctl, based on Waydroid,
 with the Waydroid ATV images.
 .
 Its Settings (a C port of Waydroid Helper's) have Android properties,
 shared folders, scripts and extensions downloaded on demand (GApps, microG,
 Widevine, ARM translation).
EOF

OUT=$W/out; mkdir -p $OUT
dpkg-deb --root-owner-group -Zxz --build $PKG $OUT/cocoon_${VERSION}_$ARCH.deb
ls -la $OUT
