# pyright: reportOptionalCall=false
# pyright: reportUnknownParameterType=false
# pyright: reportMissingParameterType=false
# pyright: reportUnknownArgumentType=false

from gettext import gettext as _

from gi.repository import Adw, Gio, Gtk

from waydroid_helper.compat_widget import (
    Dialog, NavigationPage, NavigationView, StackToolbar, ToolbarView,
)
from waydroid_helper.util.host import APP_ID
from waydroid_helper.util import template

from .general_page import GeneralPage


import os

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


@template(resource_path="/io/github/aquilescbt/Cocoon/Settings/ui/window.ui")
class WaydroidHelperWindow(Adw.ApplicationWindow):
    __gtype_name__: str = "WaydroidHelperWindow"
    navigation_view: NavigationView = Gtk.Template.Child()

    def __init__(self, **kwargs):
        super().__init__(**kwargs)
        self.settings = Gio.Settings(schema_id=APP_ID)
        for key, prop in (
            ("width", "default-width"),
            ("height", "default-height"),
            ("is-maximized", "maximized"),
            ("is-fullscreen", "fullscreened"),
        ):
            if not EMBEDDED:
                self.settings.bind(key, self, prop, Gio.SettingsBindFlags.DEFAULT)
        if EMBEDDED:
            Gtk.Settings.get_default().set_property("gtk-decoration-layout", ":close")
            self.maximize()

        toolbar = StackToolbar(_("Cocoon Settings"))
        self.navigation_view.push(NavigationPage.new(toolbar, _("Cocoon Settings")))
        if not EMBEDDED:
            self.connect("map", _group_with_cocoon)

        self.general_page = GeneralPage()
        self.general_page.set_navigation_view(self.navigation_view)
        toolbar.add_page(self.general_page, "page01", _("Home"), "home-symbolic")

    def show_preferences(self) -> None:
        toolbar = ToolbarView()
        toolbar.add_top_bar(Adw.HeaderBar())
        page = Adw.PreferencesPage()
        toolbar.set_content(page)
        group = Adw.PreferencesGroup(title=_("Key Mapper"))
        page.add(group)

        switch = Gtk.Switch(valign=Gtk.Align.CENTER)
        self.settings.bind(
            "show-legacy-key-mapping-window", switch, "active", Gio.SettingsBindFlags.DEFAULT
        )
        row = Adw.ActionRow(
            title=_("Show legacy key mapping window in instance details"),
            activatable_widget=switch,
        )
        row.add_suffix(switch)
        group.add(row)

        Dialog(
            title=_("Preferences"), parent=self, content_widget=toolbar,
            content_width=480, content_height=220,
        ).present()

    def open_extension(self, extension_id):
        stack = self.navigation_view.get_navigation_stack()
        if stack[-1].get_tag() == f"ext-detail-{extension_id}":
            return
        detail = self.general_page.open_instance_details()
        while self.navigation_view.get_navigation_stack()[-1] != detail:
            self.navigation_view.pop()
        detail.open_extension(extension_id)
