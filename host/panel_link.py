"""The Wi-Fi link to the panel (docs/WIFI.md): an encrypted TCP session that looks like the USB port to everything above.

`NoisePort` has the few pyserial methods PanelSerial uses (read, write, in_waiting, reset_input_buffer, close), so
`PanelLink` is PanelSerial with another port, and the daemon, CLI and terminal don't know the difference.

The settings live in link.local.json next to profiles.json, readable by this user only:
  {"id": "<16 hex>", "key": "<sealed>", "address": "192.168.1.40", "manual": ""}
`address` is the last one that worked; `manual` is one typed in the editor. The key is sealed by the system's secret
store, like the T3 token, and never goes into profiles.json.
"""
from __future__ import annotations

import json
import os
import queue
import random
import socket
import struct
import threading
import time
from pathlib import Path

import config_store
import noise_link
import secrets_store
from panel_serial import PanelSerial
from platform_support import load

FILE_NAME = 'link.local.json'
PORT = 5747
PROLOGUE = b'tessera-link 1'
FRAME_MAX = 4096
CONNECT_SECONDS = 2.0
HANDSHAKE_SECONDS = 3.0
MDNS_NAME = 'tessera.local'
MDNS_SECONDS = 1.0


class LinkSettings:
    """The laptop's id and key for the panel, and where it was last found."""

    def __init__(self, folder: Path):
        self.path = Path(folder) / FILE_NAME

    def read(self) -> dict:
        try:
            data = json.loads(self.path.read_text('utf-8'))
        except (OSError, ValueError):
            return {}
        return data if isinstance(data, dict) else {}

    def save(self, data: dict) -> None:
        config_store.write_atomic(self.path, json.dumps(data).encode('utf-8'))
        try:
            load('files').make_private(self.path)
        except OSError:
            pass  # a file system without permissions; the key itself is sealed anyway

    def paired(self) -> bool:
        data = self.read()
        return isinstance(data.get('id'), str) and len(data['id']) == 16 and bool(data.get('key'))

    def credentials(self) -> tuple[bytes, bytes] | None:
        """(device id, key), or None when this laptop was never paired or the key cannot be unsealed."""
        data = self.read()
        if not self.paired():
            return None
        try:
            key = bytes.fromhex(secrets_store.unprotect(data['key']))
            device_id = bytes.fromhex(data['id'])
        except (OSError, ValueError):
            return None
        return (device_id, key) if len(key) == 32 and len(device_id) == 8 else None

    def new_pairing(self) -> tuple[bytes, bytes, str]:
        """A fresh id and key, and the key sealed for keep(). Nothing is stored until the panel has taken them."""
        device_id, key = noise_link.new_device_id(), noise_link.new_key()
        sealed = secrets_store.protect(key.hex())  # OSError on Linux without a keyring: nothing is stored in clear
        return device_id, key, sealed

    def keep(self, device_id: bytes, sealed: str) -> None:
        """Store a pairing the panel answered AD_LINK_PAIR OK to."""
        data = self.read()
        data.update(id=device_id.hex(), key=sealed)
        self.save(data)

    def forget(self) -> None:
        data = self.read()
        for name in ('id', 'key', 'address'):
            data.pop(name, None)
        self.save(data)

    def remember(self, address: str) -> None:
        data = self.read()
        if data.get('address') != address:
            data['address'] = address
            self.save(data)

    def set_manual(self, address: str) -> None:
        data = self.read()
        data['manual'] = address.strip()
        self.save(data)

    def addresses(self) -> list[str]:
        """Where to look, in order: the last address that worked, tessera.local, the typed one."""
        data = self.read()
        found = [data.get('address'), mdns_lookup(MDNS_NAME), data.get('manual')]
        out = []
        for item in found:
            if isinstance(item, str) and item and item not in out:
                out.append(item)
        return out


def mdns_lookup(name: str, seconds: float = MDNS_SECONDS) -> str | None:
    """One multicast DNS question for `name`'s IPv4 address (RFC 6762, a one-shot query). None when nobody answers."""
    labels = b''.join(bytes([len(part)]) + part.encode('ascii') for part in name.split('.')) + b'\0'
    query_id = random.randrange(1 << 16)
    # QU bit set: the answer may come straight back to this port instead of to the group.
    packet = struct.pack('>HHHHHH', query_id, 0, 1, 0, 0, 0) + labels + struct.pack('>HH', 1, 0x8001)
    try:
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
    except OSError:
        return None
    try:
        sock.settimeout(0.2)
        sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 255)
        sock.sendto(packet, ('224.0.0.251', 5353))
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            try:
                data, _ = sock.recvfrom(2048)
            except socket.timeout:
                continue
            address = _answer_address(data, labels)
            if address:
                return address
    except OSError:
        return None
    finally:
        sock.close()
    return None


def _read_name(data: bytes, at: int) -> tuple[bytes, int]:
    """A DNS name in wire form (pointers followed), lower-cased, and where the record goes on."""
    out, end, jumps = b'', None, 0
    while at < len(data):
        length = data[at]
        if length == 0:
            return out + b'\0', end if end is not None else at + 1
        if length & 0xC0 == 0xC0:
            if at + 1 >= len(data) or jumps > 10:
                break
            end = end if end is not None else at + 2
            at, jumps = ((length & 0x3F) << 8) | data[at + 1], jumps + 1
            continue
        out += bytes([length]) + data[at + 1:at + 1 + length].lower()
        at += 1 + length
    raise ValueError('bad name')


def _answer_address(data: bytes, labels: bytes) -> str | None:
    try:
        _, flags, questions, answers, authority, extra = struct.unpack('>HHHHHH', data[:12])
        if not flags & 0x8000:
            return None  # a question, not an answer
        at = 12
        for _ in range(questions):
            _, at = _read_name(data, at)
            at += 4
        for _ in range(answers + authority + extra):
            name, at = _read_name(data, at)
            kind, _, _, length = struct.unpack('>HHIH', data[at:at + 10])
            at += 10
            if kind == 1 and length == 4 and name == labels.lower():
                return socket.inet_ntoa(data[at:at + 4])
            at += length
    except (ValueError, struct.error, OSError):
        return None
    return None


class NoisePort:
    """An encrypted session with the panel, with the part of pyserial's Serial that PanelSerial uses."""

    def __init__(self, address: str, device_id: bytes, key: bytes, port: int = PORT):
        self.port = f'wifi:{address}'
        self.address = address
        self.timeout = 0.1
        self.write_timeout = 2
        self.sock = socket.create_connection((address, port), timeout=CONNECT_SECONDS)
        self.rx = bytearray()
        self.ready = threading.Condition()
        self.closed = False
        self.error: Exception | None = None
        self.send_lock = threading.Lock()
        try:
            self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            self.sock.settimeout(HANDSHAKE_SECONDS)
            initiator = noise_link.Initiator(key, PROLOGUE + device_id)
            message1 = initiator.message1()
            self.sock.sendall(b'TSL1' + device_id + struct.pack('>H', len(message1)) + message1)
            header = self._recv_exact(2)
            message2 = self._recv_exact(struct.unpack('>H', header)[0])
            self.send_cipher, self.recv_cipher = initiator.finish(message2)
        except (OSError, noise_link.NoiseError, struct.error) as exc:
            self.sock.close()
            if isinstance(exc, (ConnectionError, socket.timeout)) or isinstance(exc, noise_link.NoiseError):
                raise ConnectionRefusedError(f'The panel at {address} did not accept this computer\'s key; pair it '
                                             'again over USB') from exc
            raise
        self.sock.settimeout(None)
        threading.Thread(target=self._reader, name=f'wifi {address}', daemon=True).start()

    def _recv_exact(self, count: int) -> bytes:
        data = bytearray()
        while len(data) < count:
            chunk = self.sock.recv(count - len(data))
            if not chunk:
                raise ConnectionResetError('The panel closed the connection')
            data.extend(chunk)
        return bytes(data)

    def _reader(self) -> None:
        try:
            while not self.closed:
                length = struct.unpack('>H', self._recv_exact(2))[0]
                plain = self.recv_cipher.decrypt(self._recv_exact(length))
                with self.ready:
                    self.rx.extend(plain)
                    self.ready.notify_all()
        except Exception as exc:  # noqa: BLE001 - whatever ended it, the next read reports it
            with self.ready:
                self.error = exc if not self.closed else None
                self.closed = True
                self.ready.notify_all()

    # --- what PanelSerial uses -------------------------------------------------------------------------------------

    @property
    def in_waiting(self) -> int:
        return len(self.rx)

    def read(self, size: int = 1) -> bytes:
        with self.ready:
            if not self.rx and not self.closed:
                self.ready.wait(self.timeout)
            if not self.rx and self.closed:
                raise ConnectionResetError(f'Wi-Fi link to the panel lost: {self.error or "closed"}')
            data = bytes(self.rx[:size])
            del self.rx[:size]
            return data

    def write(self, data: bytes) -> int:
        if self.closed:
            raise ConnectionResetError(f'Wi-Fi link to the panel lost: {self.error or "closed"}')
        with self.send_lock:
            for at in range(0, len(data), FRAME_MAX):
                sealed = self.send_cipher.encrypt(data[at:at + FRAME_MAX])
                self.sock.sendall(struct.pack('>H', len(sealed)) + sealed)
        return len(data)

    def reset_input_buffer(self) -> None:
        with self.ready:
            self.rx.clear()

    def close(self) -> None:
        self.closed = True
        try:
            self.sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.sock.close()


class PanelLink(PanelSerial):
    """PanelSerial over Wi-Fi."""

    carries_binary = True

    def __init__(self, address, log, device_id: bytes, key: bytes, port: int = PORT):
        from collections import OrderedDict
        self.log = log
        self.write_lock = threading.RLock()
        self.rx = bytearray()
        self.cfg_done = threading.Event()
        self.cfg_reply = ''
        self.grid_done = threading.Event()
        self.grid_reply = ''
        self.asset_done = threading.Event()
        self.asset_reply = ''
        self.assets_sent = OrderedDict()
        self.answers = queue.Queue(maxsize=32)
        self.ser = NoisePort(address, device_id, key, port)
        self.info = {}
        try:
            self.verify()
        except BaseException:
            self.ser.close()
            raise

    def resets_on_open(self):
        return False  # no DTR/RTS over Wi-Fi


def open_wifi(folder: Path, log, port: int = PORT):
    """(PanelLink, 'wifi:<address>') for the first address that answers with this laptop's key. OSError otherwise."""
    settings = LinkSettings(folder)
    credentials = settings.credentials()
    if credentials is None:
        raise OSError('Wi-Fi: this computer is not paired with the panel')
    failures = []
    override = os.environ.get('TESSERA_PANEL_ADDRESS', '')  # tests, and a panel on another network
    for address in ([override] if override else settings.addresses()):
        host, _, number = address.partition(':')
        try:
            panel = PanelLink(host, log, *credentials, port=int(number) if number else port)
        except (OSError, ValueError) as exc:
            failures.append(f'{address}: {exc}')
            continue
        settings.remember(address)
        return panel, panel.ser.port
    raise OSError('Wi-Fi: ' + ('; '.join(failures) if failures else 'the panel was not found on the network'))
