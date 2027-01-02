/* Test client (not part of the patch) laid out like Waydroid's hwcomposer:
 *  - toplevel: 1x1 black buffer stretched with a viewport (the background)
 *  - subsurface "video": opaque XRGB 640x368 buffer cropped to 640x360 with
 *    the viewport source (the last 8 rows are magenta and must never show),
 *    with moving bars, redrawn on every frame callback
 *  - subsurface "ui": ARGB 640x360, transparent except a translucent white
 *    bar at the bottom and an opaque red square, above the video
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell-client-protocol.h"
#include "viewporter-client-protocol.h"

#define W 640
#define H 360
#define VH 368

static struct wl_compositor *compositor;
static struct wl_subcompositor *subcompositor;
static struct wl_shm *shm;
static struct xdg_wm_base *wm_base;
static struct wl_seat *seat;

/* Keys, as Android would get them: logged for the tests (Home button) */
static void kb_keymap (void *d, struct wl_keyboard *k, uint32_t f, int32_t fd, uint32_t sz) { close (fd); }
static void kb_enter (void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf, struct wl_array *a)
{ fprintf (stderr, "fake-android: keyboard focus\n"); }
static void kb_leave (void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf) {}
static void kb_key (void *d, struct wl_keyboard *k, uint32_t s, uint32_t t, uint32_t key, uint32_t state)
{ fprintf (stderr, "fake-android: key %u %s\n", key, state ? "pressed" : "released"); }
static void kb_mods (void *d, struct wl_keyboard *k, uint32_t s, uint32_t a, uint32_t b, uint32_t c, uint32_t g) {}
static void kb_repeat (void *d, struct wl_keyboard *k, int32_t r, int32_t dl) {}
static const struct wl_keyboard_listener kb_listener = { kb_keymap, kb_enter, kb_leave, kb_key, kb_mods, kb_repeat };

static void
seat_caps (void *d, struct wl_seat *s, uint32_t caps)
{
  static struct wl_keyboard *kb;
  if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !kb)
    {
      kb = wl_seat_get_keyboard (s);
      wl_keyboard_add_listener (kb, &kb_listener, NULL);
    }
}
static void seat_name (void *d, struct wl_seat *s, const char *n) {}
static const struct wl_seat_listener seat_listener = { seat_caps, seat_name };
static struct wp_viewporter *viewporter;
static struct wl_surface *video_surface;
static struct wl_buffer *video_buffers[2];
static uint32_t *video_data[2];
static int frame_no;

static struct wl_buffer *
make_buffer (int w, int h, uint32_t format, uint32_t **data)
{
  int stride = w * 4, size = stride * h;
  int fd = memfd_create ("android-like", MFD_CLOEXEC);
  if (fd < 0 || ftruncate (fd, size) < 0)
    exit (1);
  *data = mmap (NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  struct wl_shm_pool *pool = wl_shm_create_pool (shm, fd, size);
  struct wl_buffer *buffer = wl_shm_pool_create_buffer (pool, 0, w, h, stride, format);
  wl_shm_pool_destroy (pool);
  close (fd);
  return buffer;
}

static void
draw_video (uint32_t *p, int shift)
{
  static const uint32_t colors[] = { 0xff2060ff, 0xff20c040, 0xffffc020, 0xff8040c0 };
  for (int y = 0; y < VH; y++)
    for (int x = 0; x < W; x++)
      p[y * W + x] = y >= H ? 0xffff00ff : colors[((x + shift) / 80) % 4];
}

static const struct wl_callback_listener frame_listener;

static void
next_frame (void)
{
  int i = frame_no++ % 2;
  draw_video (video_data[i], frame_no * 8);
  wl_surface_attach (video_surface, video_buffers[i], 0, 0);
  wl_surface_damage_buffer (video_surface, 0, 0, W, VH);
  struct wl_callback *cb = wl_surface_frame (video_surface);
  wl_callback_add_listener (cb, &frame_listener, NULL);
  wl_surface_commit (video_surface);
}

static void
frame_done (void *data, struct wl_callback *cb, uint32_t time)
{
  (void) data; (void) time;
  wl_callback_destroy (cb);
  next_frame ();
}

static const struct wl_callback_listener frame_listener = { frame_done };

static void
wm_ping (void *data, struct xdg_wm_base *base, uint32_t serial)
{
  (void) data;
  xdg_wm_base_pong (base, serial);
}

static const struct xdg_wm_base_listener wm_listener = { wm_ping };

/* Like Waydroid's hwcomposer with persist.waydroid.scale_on_resize: the
 * fixed-size "Android display" (W x H) is scaled, letterboxed, into whatever
 * size the compositor configures. */
static struct wl_surface *bg_surface, *ui_surface;
static struct wp_viewport *bg_vp, *video_vp, *ui_vp;
static struct wl_subsurface *video_sub, *ui_sub;
static int conf_w, conf_h, win_w = W, win_h = H;
static int mapped;

static void
apply_size (void)
{
  double k = (double) win_w / W < (double) win_h / H ? (double) win_w / W : (double) win_h / H;
  int dw = (int) (W * k), dh = (int) (H * k);
  int ox = (win_w - dw) / 2, oy = (win_h - dh) / 2;

  wp_viewport_set_destination (bg_vp, win_w, win_h);
  wp_viewport_set_destination (video_vp, dw, dh);
  wp_viewport_set_destination (ui_vp, dw, dh);
  wl_subsurface_set_position (video_sub, ox, oy);
  wl_subsurface_set_position (ui_sub, ox, oy);
  wl_surface_commit (ui_surface);
  fprintf (stderr, "fake-android: window %dx%d, display %dx%d at %d,%d\n", win_w, win_h, dw, dh, ox, oy);
}

static void
xdg_surface_configure (void *data, struct xdg_surface *xs, uint32_t serial)
{
  (void) data;
  xdg_surface_ack_configure (xs, serial);
  if (conf_w > 0 && conf_h > 0 && (conf_w != win_w || conf_h != win_h))
    {
      win_w = conf_w;
      win_h = conf_h;
      if (mapped)
        {
          apply_size ();
          wl_surface_commit (bg_surface);
        }
    }
}

static void
toplevel_configure (void *data, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *states)
{
  (void) data; (void) t; (void) states;
  conf_w = w;
  conf_h = h;
}

static void
toplevel_close (void *data, struct xdg_toplevel *t)
{
  (void) data; (void) t;
  exit (0);
}

static const struct xdg_toplevel_listener toplevel_listener = { toplevel_configure, toplevel_close, NULL, NULL };

static const struct xdg_surface_listener xdg_surface_listener = { xdg_surface_configure };

static void
registry_global (void *data, struct wl_registry *r, uint32_t name, const char *iface, uint32_t version)
{
  (void) data; (void) version;
  if (!strcmp (iface, "wl_compositor"))
    compositor = wl_registry_bind (r, name, &wl_compositor_interface, 4);
  else if (!strcmp (iface, "wl_subcompositor"))
    subcompositor = wl_registry_bind (r, name, &wl_subcompositor_interface, 1);
  else if (!strcmp (iface, "wl_shm"))
    shm = wl_registry_bind (r, name, &wl_shm_interface, 1);
  else if (!strcmp (iface, "xdg_wm_base"))
    wm_base = wl_registry_bind (r, name, &xdg_wm_base_interface, 1);
  else if (!strcmp (iface, "wl_seat") && !seat)
    {
      seat = wl_registry_bind (r, name, &wl_seat_interface, 5);
      wl_seat_add_listener (seat, &seat_listener, NULL);
    }
  else if (!strcmp (iface, "wp_viewporter"))
    viewporter = wl_registry_bind (r, name, &wp_viewporter_interface, 1);
}

static void
registry_remove (void *data, struct wl_registry *r, uint32_t name)
{
  (void) data; (void) r; (void) name;
}

static const struct wl_registry_listener registry_listener = { registry_global, registry_remove };

int
main (void)
{
  struct wl_display *display = wl_display_connect (NULL);
  if (!display)
    return 1;
  struct wl_registry *registry = wl_display_get_registry (display);
  wl_registry_add_listener (registry, &registry_listener, NULL);
  wl_display_roundtrip (display);
  if (!compositor || !subcompositor || !shm || !wm_base || !viewporter)
    {
      fprintf (stderr, "missing globals\n");
      return 1;
    }
  xdg_wm_base_add_listener (wm_base, &wm_listener, NULL);

  /* Background: 1x1 black, stretched */
  struct wl_surface *bg = wl_compositor_create_surface (compositor);
  struct xdg_surface *xs = xdg_wm_base_get_xdg_surface (wm_base, bg);
  xdg_surface_add_listener (xs, &xdg_surface_listener, NULL);
  struct xdg_toplevel *top = xdg_surface_get_toplevel (xs);
  xdg_toplevel_add_listener (top, &toplevel_listener, NULL);
  xdg_toplevel_set_title (top, "fake-android");
  xdg_toplevel_set_app_id (top, "Waydroid");
  const char *fs = getenv ("FAKE_ANDROID_FULLSCREEN");
  if (fs && !strcmp (fs, "true"))
    xdg_toplevel_set_fullscreen (top, NULL);
  wl_surface_commit (bg);
  wl_display_roundtrip (display);

  uint32_t *bg_data;
  struct wl_buffer *bg_buffer = make_buffer (1, 1, WL_SHM_FORMAT_XRGB8888, &bg_data);
  bg_data[0] = 0xff000000;
  bg_surface = bg;
  bg_vp = wp_viewporter_get_viewport (viewporter, bg);
  wp_viewport_set_source (bg_vp, 0, 0, wl_fixed_from_int (1), wl_fixed_from_int (1));
  wp_viewport_set_destination (bg_vp, W, H);

  /* Video: opaque, cropped */
  video_surface = wl_compositor_create_surface (compositor);
  video_sub = wl_subcompositor_get_subsurface (subcompositor, video_surface, bg);
  wl_subsurface_set_desync (video_sub);
  video_vp = wp_viewporter_get_viewport (viewporter, video_surface);
  wp_viewport_set_source (video_vp, 0, 0, wl_fixed_from_int (W), wl_fixed_from_int (H));
  wp_viewport_set_destination (video_vp, W, H);
  for (int i = 0; i < 2; i++)
    video_buffers[i] = make_buffer (W, VH, WL_SHM_FORMAT_XRGB8888, &video_data[i]);

  /* UI: translucent overlay on top */
  struct wl_surface *ui = wl_compositor_create_surface (compositor);
  ui_surface = ui;
  ui_vp = wp_viewporter_get_viewport (viewporter, ui);
  ui_sub = wl_subcompositor_get_subsurface (subcompositor, ui, bg);
  wl_subsurface_place_above (ui_sub, video_surface);
  uint32_t *ui_data;
  struct wl_buffer *ui_buffer = make_buffer (W, H, WL_SHM_FORMAT_ARGB8888, &ui_data);
  for (int y = 0; y < H; y++)
    for (int x = 0; x < W; x++)
      {
        uint32_t v = 0;                                  /* transparent */
        if (y >= 300 && y < 340)
          v = 0xb3b3b3b3;                                /* white at 70%, premultiplied */
        if (x >= 20 && x < 100 && y >= 20 && y < 100)
          v = 0xffff0000;                                /* opaque red */
        ui_data[y * W + x] = v;
      }

  next_frame ();

  wl_surface_attach (bg, bg_buffer, 0, 0);
  wl_surface_damage_buffer (bg, 0, 0, 1, 1);
  wl_surface_commit (bg);
  wl_display_roundtrip (display);
  wl_surface_attach (ui, ui_buffer, 0, 0);
  wl_surface_damage_buffer (ui, 0, 0, W, H);
  mapped = 1;
  apply_size ();
  wl_surface_commit (bg);

  while (wl_display_dispatch (display) != -1)
    ;
  return 0;
}
