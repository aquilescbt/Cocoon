    # Cocoon: see tools/helpers/cocoon.py (inserted by tools/make-engine.py)
    def _cocoon_caller_ok(self, sender, conn):
        dbus_info = dbus.Interface(conn.get_object("org.freedesktop.DBus", "/org/freedesktop/DBus/Bus", False), "org.freedesktop.DBus")
        uid = str(dbus_info.GetConnectionUnixUser(sender))
        session = getattr(self.args, "session", None) or {}
        if uid != "0" and uid != session.get("user_id"):
            raise RuntimeError("Only the user of the Android session can do this")

    @helpers.logging.log_exceptions
    @dbus.service.method("io.github.aquilescbt.Cocoon.ContainerManager", in_signature='s', out_signature='s', sender_keyword="sender", connection_keyword="conn")
    def SetupWizard(self, state, sender, conn):
        if state not in ("status", "on", "off"):
            raise RuntimeError("state must be status, on or off")
        self._cocoon_caller_ok(sender, conn)
        return helpers.cocoon.setup_wizard(self.args, state)

    @helpers.logging.log_exceptions
    @dbus.service.method("io.github.aquilescbt.Cocoon.ContainerManager", in_signature='', out_signature='s', sender_keyword="sender", connection_keyword="conn")
    def MediaVolumeMax(self, sender, conn):
        self._cocoon_caller_ok(sender, conn)
        return helpers.cocoon.media_volume_max(self.args)

    @helpers.logging.log_exceptions
    @dbus.service.method("io.github.aquilescbt.Cocoon.ContainerManager", in_signature='', out_signature='s', sender_keyword="sender", connection_keyword="conn")
    def MediaPlaying(self, sender, conn):
        self._cocoon_caller_ok(sender, conn)
        return helpers.cocoon.media_playing(self.args)

