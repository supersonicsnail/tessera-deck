"""Other devices of the user that KDE Connect has paired (a phone, a laptop), on Linux: kdeconnectd is on the session bus.

What is asked is shared with Windows (host/kdeconnect.py). Nothing here needs an extra tool: the host talks D-Bus itself
(jeepney). The four functions the shared code uses (host/remote_devices.py): list_devices, read_device, write_volume,
send_action.
"""
from __future__ import annotations

from kdeconnect import TIMEOUT, KdeConnect
from platform_linux.dbus import SessionBus

client = KdeConnect(SessionBus(TIMEOUT))

list_devices, read_device = client.list_devices, client.read_device
write_volume, send_action, reset = client.write_volume, client.send_action, client.reset
