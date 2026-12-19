#!/usr/bin/env python3
"""A BlueZ pairing agent for the bench: it answers for one device alone, the speaker under test.

While it runs it is BlueZ's default agent, in place of the desktop's,
so that a pairing or a service's authorization from the speaker needs nobody at the PC:
it confirms the speaker's pairing, authorizes its services and marks it trusted,
and refuses every other device's request, which the desktop's agent takes again once this one exits.

Usage: tools/bt-agent.py ADDRESS [SECONDS]
ADDRESS is the speaker's, aa:bb:cc:dd:ee:ff; the agent leaves after SECONDS, 120 by default.
"""

import sys

import dbus
import dbus.service
import dbus.mainloop.glib
from gi.repository import GLib

AGENT_PATH = "/org/rvuos/bench_agent"


class Rejected(dbus.DBusException):
    _dbus_error_name = "org.bluez.Error.Rejected"


class Agent(dbus.service.Object):
    def __init__(self, bus, address):
        super().__init__(bus, AGENT_PATH)
        self.bus = bus
        self.suffix = "dev_" + address.upper().replace(":", "_")

    def ours(self, device):
        ok = str(device).endswith(self.suffix)
        if not ok:
            print(f"bt-agent: refused {device}", flush=True)
        return ok

    def trust(self, device):
        try:
            props = dbus.Interface(self.bus.get_object("org.bluez", device), "org.freedesktop.DBus.Properties")
            props.Set("org.bluez.Device1", "Trusted", dbus.Boolean(True))
        except dbus.DBusException as e:
            print(f"bt-agent: could not trust {device}: {e}", flush=True)

    def accept(self, device, what):
        if not self.ours(device):
            raise Rejected("not the speaker under test")
        print(f"bt-agent: {what} for {device}: yes", flush=True)
        self.trust(device)

    @dbus.service.method("org.bluez.Agent1", in_signature="", out_signature="")
    def Release(self):
        print("bt-agent: released", flush=True)

    @dbus.service.method("org.bluez.Agent1", in_signature="os", out_signature="")
    def AuthorizeService(self, device, uuid):
        self.accept(device, f"service {uuid}")

    @dbus.service.method("org.bluez.Agent1", in_signature="o", out_signature="s")
    def RequestPinCode(self, device):
        self.accept(device, "PIN")
        return "0000"

    @dbus.service.method("org.bluez.Agent1", in_signature="o", out_signature="u")
    def RequestPasskey(self, device):
        self.accept(device, "passkey")
        return dbus.UInt32(0)

    @dbus.service.method("org.bluez.Agent1", in_signature="ouq", out_signature="")
    def DisplayPasskey(self, device, passkey, entered):
        print(f"bt-agent: passkey {passkey:06d} shown for {device}", flush=True)

    @dbus.service.method("org.bluez.Agent1", in_signature="os", out_signature="")
    def DisplayPinCode(self, device, pincode):
        print(f"bt-agent: PIN {pincode} shown for {device}", flush=True)

    @dbus.service.method("org.bluez.Agent1", in_signature="ou", out_signature="")
    def RequestConfirmation(self, device, passkey):
        self.accept(device, f"confirmation of {passkey:06d}")

    @dbus.service.method("org.bluez.Agent1", in_signature="o", out_signature="")
    def RequestAuthorization(self, device):
        self.accept(device, "authorization")

    @dbus.service.method("org.bluez.Agent1", in_signature="", out_signature="")
    def Cancel(self):
        print("bt-agent: cancelled", flush=True)


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    address = sys.argv[1]
    seconds = int(sys.argv[2]) if len(sys.argv) > 2 else 120
    dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
    bus = dbus.SystemBus()
    Agent(bus, address)
    manager = dbus.Interface(bus.get_object("org.bluez", "/org/bluez"), "org.bluez.AgentManager1")
    manager.RegisterAgent(AGENT_PATH, "DisplayYesNo")
    manager.RequestDefaultAgent(AGENT_PATH)
    print(f"bt-agent: the default agent for {seconds} s, answering for {address} alone", flush=True)
    loop = GLib.MainLoop()
    GLib.timeout_add_seconds(seconds, loop.quit)
    try:
        loop.run()
    finally:
        try:
            manager.UnregisterAgent(AGENT_PATH)
        except dbus.DBusException:
            pass
        print("bt-agent: left", flush=True)


if __name__ == "__main__":
    main()
