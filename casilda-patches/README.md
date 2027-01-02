# Casilda patches

Eight patches on Casilda (https://gitlab.gnome.org/jpu/casilda, commit
3f5ad69), applied in order with `git am` before building the Casilda copy
that Cocoon ships as a private library:

1. honour the viewport source rectangle
2. offload dmabuf surfaces with GtkGraphicsOffload
3. build with GTK 4.22 (Ubuntu 26.04)
4. `casilda_compositor_send_key()` (the Home button)
5. keyboard focus for windows that start maximized or fullscreen
6. keep repositioned popups (tooltips, menus) inside the compositor
7. hide the cursor when the client asks for none
8. `casilda_compositor_set_keep_maximized()`

## License

Casilda is Copyright Juan Pablo Ugarte and contributors, under the GNU
Lesser General Public License version 2.1 only (LGPL-2.1-only). These
patches change Casilda and are under the same license
(`COPYING.LGPL-2.1`). They were written for Cocoon by aquilescbt in 2027.
