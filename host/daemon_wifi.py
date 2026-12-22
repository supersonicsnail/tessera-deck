"""The daemon's side of the Wi-Fi link (docs/WIFI.md): pairing over the connected link, the panel's Wi-Fi status, and
opening the panel over Wi-Fi when no USB cable is plugged in."""
from __future__ import annotations

import json
import queue
import socket
import threading
import time
from pathlib import Path


ANSWER_SECONDS = 5
SCAN_SECONDS = 35  # the panel gives up after 15 s, and the Wi-Fi chip may have to start first
SCAN_POLL_SECONDS = 0.5


def _link():
    """panel_link, imported when Wi-Fi is first used: it needs the cryptography package, the rest of the host doesn't."""
    import panel_link
    return panel_link
PANEL_NAME_MAX = 24


def device_label() -> str:
    """This computer's name for the panel's device list: printable, at most 24 characters."""
    name = ''.join(char for char in socket.gethostname() if char.isprintable()).strip() or 'Laptop'
    return name[:PANEL_NAME_MAX]


class WifiMixin:
    """Mixed into Daemon. `answers` is filled by the reader thread with the panel's AD_WIFI_* / AD_LINK_* lines."""

    wifi_lock = threading.Lock()  # one exchange at a time: the answers queue has one reader

    def link_settings(self):
        return _link().LinkSettings(Path(self.args.profiles).parent)

    def wifi_paired(self) -> bool:
        """Whether this computer has a key for the panel; False without the cryptography package."""
        try:
            return self.link_settings().paired()
        except ImportError:
            return False

    def on_wifi_link(self) -> bool:
        return str(getattr(self, 'port', '') or '').startswith('wifi:')

    def note_answer(self, panel, line: str) -> bool:
        """Reader thread: keep a Wi-Fi answer for wifi_ask. True when the line was one."""
        if line.startswith(('AD_WIFI_', 'AD_LINK_')) or line.startswith(('{"type":"wifi"', '{"type":"wifi_networks"',
                                                                             '{"type":"devices"')):
            answers = getattr(panel, 'answers', None)
            if answers is not None:
                try:
                    answers.put_nowait(line)
                except queue.Full:
                    pass
            return True
        return False

    def wifi_ask(self, line: str, prefix: str, seconds: float = ANSWER_SECONDS) -> str:
        panel = self.panel
        if panel is None or self.connection_failed.is_set():
            raise OSError('The panel is not connected')
        answers = getattr(panel, 'answers', None)
        if answers is None:
            raise OSError('This connection cannot set up Wi-Fi')
        while True:  # answers to an earlier question that timed out
            try:
                answers.get_nowait()
            except queue.Empty:
                break
        panel.send_line(line)
        try:
            while True:
                answer = answers.get(timeout=seconds)
                if answer.startswith(prefix):
                    return answer
        except queue.Empty:
            raise TimeoutError(f'The panel did not answer {line.split(" ", 1)[0]}; update its firmware') from None

    def wifi_status(self) -> dict:
        """What the editor shows: whether this computer is paired, how the panel is connected, its network and devices."""
        settings = self.link_settings()
        data = settings.read()
        result = {'paired': settings.paired(), 'address': data.get('address', ''), 'manual': data.get('manual', ''),
                  'link': 'wifi' if self.on_wifi_link() else 'usb' if self.panel is not None else 'none',
                  'connected': self.panel is not None and not self.connection_failed.is_set(),
                  'supported': bool(self.device_info.get('linkPort')), 'name': device_label(),
                  'scan': bool(self.device_info.get('wifiScan'))}
        if result['connected'] and result['supported']:
            with self.wifi_lock:
                try:
                    result['panel'] = json.loads(self.wifi_ask('AD_WIFI_STATUS', '{"type":"wifi"'))
                    result['devices'] = json.loads(self.wifi_ask('AD_LINK_LIST', '{"type":"devices"'))['devices']
                except (OSError, ValueError, KeyError) as exc:
                    result['error'] = str(exc)
        own = data.get('id')
        for device in result.get('devices', []):
            device['this'] = device.get('id') == own
        return result

    def wifi_scan(self) -> dict:
        """The networks the panel can see, strongest first: what it will be able to join, not what this computer sees."""
        if not self.device_info.get('wifiScan'):
            raise OSError('This panel firmware cannot look for networks: type the name, or update the firmware')
        with self.wifi_lock:
            if self.wifi_ask('AD_WIFI_SCAN', 'AD_WIFI_SCAN') != 'AD_WIFI_SCAN OK':
                raise OSError('The panel could not look for networks. Type the name instead.')
            deadline = time.monotonic() + SCAN_SECONDS
            while time.monotonic() < deadline:
                time.sleep(SCAN_POLL_SECONDS)
                answer = json.loads(self.wifi_ask('AD_WIFI_NETWORKS', '{"type":"wifi_networks"'))
                if answer.get('state') == 'done':
                    # A name that is not UTF-8 arrives with replacement characters and could not be sent back.
                    return {'networks': [item for item in answer['networks'] if '\ufffd' not in item['ssid']]}
                if answer.get('state') == 'failed':
                    break
        raise OSError('The panel could not look for networks. Try again, or type the name.')

    def wifi_pair(self, ssid: str, password: str, name: str | None = None) -> dict:
        """Give the panel the network and this computer's key. Over USB, or over this computer's own Wi-Fi link."""
        if not self.device_info.get('linkPort'):
            raise OSError('This panel firmware has no Wi-Fi yet: update the firmware first')
        name = (name or device_label())[:PANEL_NAME_MAX]
        settings = self.link_settings()
        with self.wifi_lock:
            answer = self.wifi_ask('AD_WIFI_SET ' + json.dumps({'ssid': ssid, 'password': password}), 'AD_WIFI_SET')
            if answer != 'AD_WIFI_SET OK':
                raise ValueError({'AD_WIFI_SET INVALID': 'The network name or password is not valid (a password has '
                                  '8 to 64 characters)'}.get(answer, f'The panel could not store the network ({answer})'))
            credentials, fresh = settings.credentials(), None
            if credentials is None:  # kept only once the panel has taken it: a refused key must not look paired
                fresh = settings.new_pairing()
                credentials = fresh[:2]
            device_id, key = credentials
            pair = {'id': device_id.hex(), 'name': name, 'role': 'pc', 'key': key.hex()}
            answer = self.wifi_ask('AD_LINK_PAIR ' + json.dumps(pair), 'AD_LINK_PAIR')
            if answer != 'AD_LINK_PAIR OK':
                raise ValueError({'AD_LINK_PAIR FULL': 'The panel already knows 4 devices: forget one first'}.get(
                    answer, f'The panel did not take the key ({answer})'))
            if fresh:
                settings.keep(device_id, fresh[2])
        self.log(f'Wi-Fi: the panel joins {ssid!r} and knows this computer as {name!r}')
        return self.wifi_status()

    def wifi_add_server(self, name: str = 'Zima server') -> dict:
        """A key for the Zima server's T3 bridge (role server). Returns the setup string to paste into its container."""
        device_id, key = _link().noise_link.new_device_id(), _link().noise_link.new_key()
        pair = {'id': device_id.hex(), 'name': name[:PANEL_NAME_MAX], 'role': 'server', 'key': key.hex()}
        with self.wifi_lock:
            answer = self.wifi_ask('AD_LINK_PAIR ' + json.dumps(pair), 'AD_LINK_PAIR')
        if answer != 'AD_LINK_PAIR OK':
            raise ValueError({'AD_LINK_PAIR FULL': 'The panel already knows 4 devices: forget one first'}.get(
                answer, f'The panel did not take the key ({answer})'))
        status = {}
        try:
            status = json.loads(self.wifi_ask('AD_WIFI_STATUS', '{"type":"wifi"'))
        except (OSError, ValueError):
            pass
        setup = {'panel': status.get('ip') or self.link_settings().read().get('address', ''), 'id': device_id.hex(),
                 'key': key.hex()}
        return {'setup': 'tessera-link:' + json.dumps(setup, separators=(',', ':')), 'id': device_id.hex()}

    def wifi_forget(self, device_id: str | None = None) -> dict:
        """Forget a device on the panel (this computer when no id is given), and this computer's key if it was this one."""
        settings = self.link_settings()
        own = settings.read().get('id')
        target = device_id or own
        if target:
            if self.panel is not None and not self.connection_failed.is_set():
                try:
                    with self.wifi_lock:
                        answer = self.wifi_ask(f'AD_LINK_FORGET {target}', 'AD_LINK_FORGET')
                except OSError:
                    # Forgetting this computer over its own Wi-Fi link ends that link, sometimes before the answer
                    if not (target == own and self.on_wifi_link()):
                        raise
                    answer = 'AD_LINK_FORGET OK'
                if answer not in ('AD_LINK_FORGET OK', 'AD_LINK_FORGET UNKNOWN'):
                    raise ValueError(f'The panel did not forget the device ({answer})')
            if target == own:
                settings.forget()
        return self.wifi_status()

    def wifi_clear(self) -> dict:
        try:
            with self.wifi_lock:
                answer = self.wifi_ask('AD_WIFI_CLEAR', 'AD_WIFI_CLEAR')
        except OSError:
            if not self.on_wifi_link():
                raise
            answer = 'AD_WIFI_CLEAR OK'  # the panel left the network, and this link with it
        if answer != 'AD_WIFI_CLEAR OK':
            raise ValueError(f'The panel did not forget the network ({answer})')
        return self.wifi_status()

    def open_wifi(self):
        """(panel, 'wifi:<address>') when this computer is paired and the panel answers on the network."""
        return _link().open_wifi(Path(self.args.profiles).parent, self.log)
