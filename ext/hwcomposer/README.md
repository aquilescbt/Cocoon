# hwcomposer.waydroid.so

Android's display driver for Waydroid, built for the Waydroid ATV vendor
image lineage-23.0-20260403 (x86_64). Cocoon's engine puts it in the
overlay while that image is in use.

- Source: https://github.com/WayDroid-ATV/android_hardware_waydroid,
  commit ce61fbc895d183279c304c1d1c516a710d587c7f.
- Changes: the patch
  `patches/lineage-23.0/hardware_waydroid/waydroid-atv-cocoon-ce61fbc.patch`
  in https://github.com/aquilescbt/waydroid-androidtv-builds (fullscreen,
  scaling without restarting Android, Alt+H sends Home, no title bar of its
  own), built by that repository's workflow and published as its release
  `hwcomposer-20260403-ce61fbc-r3`.
- `BUILD-INFO.txt`: the build inputs, the libraries the file needs and its
  SHA-256.

## Licenses

- Apache License 2.0 (`LICENSE-Apache-2.0`): the hwcomposer sources,
  Copyright The Android Open Source Project and The Waydroid Project.
- MIT (`LICENSE-MIT`): `wayland-hwc.cpp` and `wayland-hwc.h`, Copyright
  Benjamin Franzke, Intel Corporation, Collabora Ltd. and the Waydroid
  Project.

The same file is at `engine/data/overlay/vendor/lib64/hw/hwcomposer.waydroid.so`
(`tools/make-engine.py` copies it there).
