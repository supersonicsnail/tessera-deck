"""The Wi-Fi link (docs/WIFI.md): the Noise handshake, the encrypted port, pairing, roles and routing.

The first tests run everywhere (Windows too). The VirtualPanelWifi tests run the real firmware on this PC
(tests/sim) and connect to it over TCP exactly as the laptop connects to the board.
"""
import calendar
import json
import zlib
import queue
from pathlib import Path
import socket
import struct
import sys
import threading
import time
import unittest
from types import SimpleNamespace
from unittest.mock import patch

from cryptography.exceptions import InvalidTag

from fakes import free_port
from repo import ROOT, temp_folder
import daemon_wifi
import noise_link
import panel_link

PSK = bytes(range(32))
PROLOGUE = b'tessera-link 1ABCDEFGH'
E_HOST = bytes(0x40 + i for i in range(32))
# Made by esp/main/link/noise.c (Monocypher) with the same inputs and the panel's ephemeral key 0x80..0x9f. The C and
# the Python side (the `cryptography` package, RFC 8439) must agree byte for byte.
C_MESSAGE1 = '79a631eede1bf9c98f12032cdeadd0e7a079398fc786b88cc846ec89af85a51aa06ff729d5940d4bf5a028b5377ee7cb'
C_MESSAGE2 = '493e82fc74464a59268817623d2053c5eb8e2cc4a988b4fee179ec6b010d531da1b3a7552f6b328339177087cb7203cb'
C_HELLO = 'f9436dcc1ff31542e4250727c386324577af0fff1c'  # "hello", the host's first transport message


class Responder:
    """The panel's half, for tests without the firmware: the same steps as noise_respond in noise.c."""

    def __init__(self, psk, prologue, ephemeral=None):
        from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey
        self.state = noise_link.Initiator.__new__(noise_link.Initiator)
        self.state.h = noise_link.PROTOCOL_NAME.ljust(64, b'\0')
        self.state.ck, self.state.k, self.state.n = self.state.h, None, 0
        self.state._mix_hash(prologue)
        self.state._mix_key_and_hash(psk)
        self.e = X25519PrivateKey.from_private_bytes(ephemeral) if ephemeral else X25519PrivateKey.generate()

    def respond(self, message1):
        from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PublicKey
        from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305
        from cryptography.hazmat.primitives.serialization import Encoding, PublicFormat
        s = self.state
        remote, tag = message1[:32], message1[32:]
        s._mix_hash(remote)
        s._mix_key(remote)
        ChaCha20Poly1305(s.k).decrypt(noise_link._nonce(s.n), tag, s.h)  # raises on a wrong key
        s.n += 1
        s._mix_hash(tag)
        public = self.e.public_key().public_bytes(Encoding.Raw, PublicFormat.Raw)
        s._mix_hash(public)
        s._mix_key(public)
        s._mix_key(self.e.exchange(X25519PublicKey.from_public_bytes(remote)))
        tag2 = ChaCha20Poly1305(s.k).encrypt(noise_link._nonce(s.n), b'', s.h)
        s._mix_hash(tag2)
        first, second = noise_link._hkdf(s.ck, b'', 2)
        return public + tag2, noise_link.CipherState(second[:32]), noise_link.CipherState(first[:32])


class HandshakeTests(unittest.TestCase):
    def test_python_matches_the_firmware_byte_for_byte(self):
        initiator = noise_link.Initiator(PSK, PROLOGUE, E_HOST)
        self.assertEqual(initiator.message1().hex(), C_MESSAGE1)
        send, _ = initiator.finish(bytes.fromhex(C_MESSAGE2))
        self.assertEqual(send.encrypt(b'hello').hex(), C_HELLO)

    def test_both_halves_agree_and_a_wrong_key_fails(self):
        initiator = noise_link.Initiator(PSK, PROLOGUE)
        message2, panel_send, panel_recv = Responder(PSK, PROLOGUE).respond(initiator.message1())
        send, recv = initiator.finish(message2)
        self.assertEqual(panel_recv.decrypt(send.encrypt(b'AD_PING\n')), b'AD_PING\n')
        self.assertEqual(recv.decrypt(panel_send.encrypt(b'{"type":"info"}\n')), b'{"type":"info"}\n')
        with self.assertRaises(InvalidTag):
            Responder(bytes(32), PROLOGUE).respond(noise_link.Initiator(PSK, PROLOGUE).message1())

    def test_a_replayed_or_changed_message_is_refused(self):
        initiator = noise_link.Initiator(PSK, PROLOGUE)
        message2, _, panel_recv = Responder(PSK, PROLOGUE).respond(initiator.message1())
        send, _ = initiator.finish(message2)
        sealed = send.encrypt(b'AD_PING\n')
        panel_recv.decrypt(sealed)
        with self.assertRaises(noise_link.NoiseError):
            panel_recv.decrypt(sealed)  # the nonce moved on
        with self.assertRaises(noise_link.NoiseError):
            panel_recv.decrypt(bytes([sealed[0] ^ 1]) + sealed[1:])


class FakePanel:
    """A TCP server that speaks the link's hello, handshake and framing, and echoes `{"type":"info"}` to get_info."""

    def __init__(self, device_id, key):
        self.device_id, self.key = device_id, key
        self.server = socket.socket()
        self.server.bind(('127.0.0.1', 0))
        self.server.listen(2)
        self.port = self.server.getsockname()[1]
        self.received = []
        threading.Thread(target=self.serve, daemon=True).start()

    def serve(self):
        while True:
            try:
                conn, _ = self.server.accept()
            except OSError:
                return
            threading.Thread(target=self.session, args=(conn,), daemon=True).start()

    def session(self, conn):
        def exact(count):
            data = b''
            while len(data) < count:
                chunk = conn.recv(count - len(data))
                if not chunk:
                    raise ConnectionError
                data += chunk
            return data
        try:
            hello = exact(14)
            if hello[:4] != b'TSL1' or hello[4:12] != self.device_id:
                return
            message1 = exact(struct.unpack('>H', hello[12:])[0])
            message2, send, recv = Responder(self.key, b'tessera-link 1' + self.device_id).respond(message1)
            conn.sendall(struct.pack('>H', len(message2)) + message2)
            buffer = b''
            while True:
                plain = recv.decrypt(exact(struct.unpack('>H', exact(2))[0]))
                buffer += plain
                while b'\n' in buffer:
                    line, _, buffer = buffer.partition(b'\n')
                    self.received.append(line.decode())
                    if line == b'{"cmd":"get_info"}':
                        info = {'type': 'info', 'boardId': 'tessera-p4-ws10', 'protocol': 6, 'cols': 7, 'rows': 4,
                                'grids': [[7, 4]], 'bootId': 1}
                        sealed = send.encrypt(json.dumps(info).encode() + b'\n')
                        conn.sendall(struct.pack('>H', len(sealed)) + sealed)
        except Exception:
            pass
        finally:
            conn.close()

    def close(self):
        self.server.close()


class PanelLinkTests(unittest.TestCase):
    def setUp(self):
        self.device_id, self.key = noise_link.new_device_id(), noise_link.new_key()
        self.fake = FakePanel(self.device_id, self.key)
        self.addCleanup(self.fake.close)

    def test_the_link_identifies_the_panel_like_usb(self):
        panel = panel_link.PanelLink('127.0.0.1', print, self.device_id, self.key, port=self.fake.port)
        self.addCleanup(panel.close)
        self.assertEqual(panel.info['protocol'], 6)
        self.assertEqual(str(panel.grid), '7x4')
        panel.send_line('AD_PING')
        deadline = time.monotonic() + 3
        while 'AD_PING' not in self.fake.received and time.monotonic() < deadline:
            time.sleep(0.02)
        self.assertIn('AD_PING', self.fake.received)

    def test_a_wrong_key_says_to_pair_again(self):
        with self.assertRaises(ConnectionRefusedError) as caught:
            panel_link.PanelLink('127.0.0.1', print, self.device_id, bytes(32), port=self.fake.port)
        self.assertIn('pair it again', str(caught.exception))

    def test_settings_keep_the_key_sealed_and_try_the_last_address_first(self):
        folder = temp_folder(self)
        settings = panel_link.LinkSettings(folder)
        with patch.object(panel_link.secrets_store, 'protect', side_effect=lambda text: f'$(sealed:{text[::-1]})'), \
                patch.object(panel_link.secrets_store, 'unprotect', side_effect=lambda text: text[9:-1][::-1]):
            device_id, key, sealed = settings.new_pairing()
            self.assertFalse(settings.paired())  # stored only once the panel took it
            settings.keep(device_id, sealed)
            self.assertNotIn(key.hex(), (folder / panel_link.FILE_NAME).read_text())
            self.assertEqual(settings.credentials(), (device_id, key))
            settings.remember('192.168.1.40')
            settings.set_manual('10.0.0.9')
            with patch.object(panel_link, 'mdns_lookup', return_value='192.168.1.41'):
                self.assertEqual(settings.addresses(), ['192.168.1.40', '192.168.1.41', '10.0.0.9'])
            settings.forget()
            self.assertIsNone(settings.credentials())

    def test_settings_that_cannot_be_read_now_are_never_stored_over(self):
        folder = temp_folder(self)
        settings = panel_link.LinkSettings(folder)
        settings.keep(self.device_id, 'sealed')
        with patch.object(Path, 'read_text', side_effect=PermissionError('in use')):  # another program has it open
            self.assertEqual(settings.read(), {})
            with self.assertRaises(PermissionError):
                settings.remember('192.168.1.40')
        self.assertTrue(settings.paired(), 'the key is still there')

    def test_settings_changed_from_several_threads_are_all_kept(self):
        folder = temp_folder(self)
        load = panel_link.LinkSettings._load

        def slow(settings):
            data = load(settings)
            time.sleep(0.05)
            return data
        with patch.object(panel_link.LinkSettings, '_load', slow):
            threads = [threading.Thread(target=change, args=(panel_link.LinkSettings(folder),)) for change in (
                lambda s: s.keep(self.device_id, 'sealed'), lambda s: s.remember('a'), lambda s: s.set_manual('b'))]
            for thread in threads:
                thread.start()
            for thread in threads:
                thread.join(5)
        self.assertEqual(panel_link.LinkSettings(folder).read(),
                         {'id': self.device_id.hex(), 'key': 'sealed', 'address': 'a', 'manual': 'b'})

    def test_an_address_that_cannot_be_kept_does_not_lose_the_open_panel(self):
        opened = SimpleNamespace(ser=SimpleNamespace(port='wifi:10.0.0.9'))
        with patch.object(panel_link.LinkSettings, 'credentials', return_value=(self.device_id, self.key)), \
                patch.object(panel_link.LinkSettings, 'addresses', return_value=['10.0.0.9']), \
                patch.object(panel_link.LinkSettings, 'remember', side_effect=OSError('disk full')), \
                patch.object(panel_link, 'PanelLink', return_value=opened):
            self.assertEqual(panel_link.open_wifi(Path('unused'), print), (opened, 'wifi:10.0.0.9'))

    def test_a_quiet_panel_outlasts_the_write_timeout(self):
        with patch.object(panel_link, 'WRITE_SECONDS', 0.05):
            panel = panel_link.PanelLink('127.0.0.1', print, self.device_id, self.key, port=self.fake.port)
        self.addCleanup(panel.close)
        time.sleep(0.3)
        panel.send_line('{"cmd":"get_info"}')
        deadline, lines = time.monotonic() + 3, []
        while not lines and time.monotonic() < deadline:
            lines = panel.read_lines()
        self.assertIn('"type": "info"', lines[0])

    def test_a_panel_that_takes_no_data_ends_the_link_instead_of_blocking_for_good(self):
        ours, theirs = socket.socketpair()
        self.addCleanup(theirs.close)
        ours.settimeout(0.1)
        port = panel_link.NoisePort.__new__(panel_link.NoisePort)
        port.sock, port.closed, port.error, port.rx, port.timeout = ours, False, None, bytearray(), 0.1
        port.ready, port.send_lock = threading.Condition(), threading.Lock()
        port.send_cipher = SimpleNamespace(encrypt=lambda data: data)
        with self.assertRaisesRegex(ConnectionResetError, 'timed out'):
            port.write(bytes(64 * 1024 * 1024))  # far more than the system's buffers hold
        with self.assertRaisesRegex(ConnectionResetError, 'timed out'):
            port.read()  # the reader of the host hears why
        with self.assertRaises(ConnectionResetError):
            port.write(b'AD_PING')

    def test_an_mdns_answer_is_read(self):
        labels = b'\x07tessera\x05local\x00'
        answer = struct.pack('>HHHHHH', 0, 0x8400, 0, 1, 0, 0) + labels + struct.pack('>HHIH', 1, 0x8001, 120, 4)
        self.assertEqual(panel_link._answer_address(answer + bytes([192, 168, 1, 40]), labels), '192.168.1.40')
        self.assertIsNone(panel_link._answer_address(answer[:20], labels))


if sys.platform == 'linux':
    import virtual_panel as vp
    EXE = vp.find_exe()
else:
    vp = EXE = None


class PairingPanel:
    """A connected panel for WifiMixin: answers the lines it is sent, as the reader thread would pass them on."""

    def __init__(self, pair_answer='AD_LINK_PAIR OK'):
        self.answers, self.sent, self.pair_answer = queue.Queue(), [], pair_answer

    def send_line(self, line):
        self.sent.append(line)
        verb = line.split(' ', 1)[0]
        reply = {'AD_WIFI_SET': 'AD_WIFI_SET OK', 'AD_LINK_PAIR': self.pair_answer,
                 'AD_WIFI_STATUS': '{"type":"wifi","state":"connected","ssid":"Home","ip":"192.168.1.40","rssi":-50}',
                 'AD_LINK_LIST': '{"type":"devices","devices":[]}'}[verb]
        self.answers.put(reply)


class PairingDaemon(daemon_wifi.WifiMixin):
    def __init__(self, folder, panel):
        self.args = SimpleNamespace(profiles=str(Path(folder) / 'profiles.json'))
        self.panel, self.port, self.device_info = panel, 'COM5', {'linkPort': 5747}
        self.connection_failed, self.logged = threading.Event(), []
        self.log = self.logged.append


class WifiPairing(unittest.TestCase):
    def setUp(self):
        self.folder = temp_folder(self)
        sealing = (patch.object(panel_link.secrets_store, 'protect', side_effect=lambda text: f'$(sealed:{text[::-1]})'),
                   patch.object(panel_link.secrets_store, 'unprotect', side_effect=lambda text: text[9:-1][::-1]))
        for patcher in sealing:
            self.enterContext(patcher)

    def test_pairing_gives_the_panel_the_network_and_keeps_the_key_sealed(self):
        panel = PairingPanel()
        daemon = PairingDaemon(self.folder, panel)
        status = daemon.wifi_pair('Home', 'secret-pass', 'Laptop')
        self.assertTrue(status['paired'])
        self.assertEqual(status['panel']['ip'], '192.168.1.40')
        pair = json.loads(panel.sent[1].split(' ', 1)[1])
        self.assertEqual((pair['name'], pair['role']), ('Laptop', 'pc'))
        self.assertEqual(daemon.link_settings().credentials(), (bytes.fromhex(pair['id']), bytes.fromhex(pair['key'])))
        stored = (Path(self.folder) / panel_link.FILE_NAME).read_text()
        self.assertNotIn(pair['key'], stored)
        self.assertNotIn('secret-pass', stored + ''.join(daemon.logged))
        daemon.wifi_pair('Home', 'secret-pass', 'Laptop')  # pairing again keeps this computer's id and key
        self.assertEqual(json.loads(panel.sent[-3].split(' ', 1)[1])['id'], pair['id'])

    def test_a_scan_waits_for_the_panel_and_drops_names_that_cannot_be_sent_back(self):
        daemon = PairingDaemon(self.folder, PairingPanel())
        home, broken = {'ssid': 'Home', 'rssi': -48}, {'ssid': 'Caf\ufffd', 'rssi': -60}
        answers = ['AD_WIFI_SCAN OK', '{"type":"wifi_networks","state":"running","networks":[]}',
                   json.dumps({'type': 'wifi_networks', 'state': 'done', 'networks': [home, broken]})]
        with patch.object(daemon_wifi, 'SCAN_POLL_SECONDS', 0), \
                patch.object(daemon, 'wifi_ask', side_effect=lambda *_: answers.pop(0)):
            daemon.device_info = {'linkPort': 5747}
            with self.assertRaisesRegex(OSError, 'cannot look'):
                daemon.wifi_scan()
            daemon.device_info = {'linkPort': 5747, 'wifiScan': 1}
            self.assertEqual(daemon.wifi_scan(), {'networks': [home]})
            answers[:] = ['AD_WIFI_SCAN OK', '{"type":"wifi_networks","state":"failed","networks":[]}']
            with self.assertRaisesRegex(OSError, 'Try again'):
                daemon.wifi_scan()

    def test_pairing_stops_before_contacting_the_panel_if_the_key_file_is_unreadable(self):
        panel = PairingPanel()
        daemon = PairingDaemon(self.folder, panel)
        with patch.object(panel_link.LinkSettings, '_load', side_effect=PermissionError('busy')):
            with self.assertRaises(PermissionError):
                daemon.wifi_pair('Home', 'secret-pass', 'Laptop')
        self.assertEqual(panel.sent, [])

    def test_a_refused_key_is_not_kept(self):
        daemon = PairingDaemon(self.folder, PairingPanel('AD_LINK_PAIR FULL'))
        with self.assertRaisesRegex(ValueError, 'forget one first'):
            daemon.wifi_pair('Home', 'secret-pass')
        self.assertFalse(daemon.link_settings().paired())

    def test_a_server_gets_a_setup_string_with_its_own_key(self):
        panel = PairingPanel()
        daemon = PairingDaemon(self.folder, panel)
        setup = daemon.wifi_add_server('Zima')
        self.assertTrue(setup['setup'].startswith('tessera-link:'))
        given = json.loads(setup['setup'].removeprefix('tessera-link:'))
        pair = json.loads(panel.sent[0].split(' ', 1)[1])
        self.assertEqual((pair['role'], pair['key'], given['panel']), ('server', given['key'], '192.168.1.40'))
        self.assertFalse(daemon.link_settings().paired())  # the server's key is not this computer's

    def test_every_question_is_asked_under_the_lock(self):
        panel = PairingPanel()
        daemon = PairingDaemon(self.folder, panel)
        send, held = panel.send_line, []

        def checked(line):
            held.append(daemon.wifi_lock.locked())
            send(line)
        panel.send_line = checked
        daemon.wifi_add_server('Zima')
        daemon.wifi_status()
        self.assertEqual(held, [True] * 4)

    def test_a_wait_for_an_answer_ends_soon_after_the_panel_goes(self):
        panel = PairingPanel()
        panel.send_line = lambda line: daemon.connection_failed.set()
        daemon = PairingDaemon(self.folder, panel)
        started = time.monotonic()
        with self.assertRaisesRegex(OSError, 'disconnected'):
            daemon.wifi_ask('AD_WIFI_STATUS', '{"type":"wifi"', seconds=30)
        self.assertLess(time.monotonic() - started, 5)

    def test_other_answers_do_not_start_the_wait_again(self):
        panel = PairingPanel()
        daemon = PairingDaemon(self.folder, panel)
        stop = threading.Event()

        def chatter():
            while not stop.wait(0.02):
                panel.answers.put('AD_WIFI_SCAN OK')
        panel.send_line = lambda line: threading.Thread(target=chatter, daemon=True).start()
        self.addCleanup(stop.set)
        started = time.monotonic()
        with self.assertRaises(TimeoutError):
            daemon.wifi_ask('AD_WIFI_STATUS', '{"type":"wifi"', seconds=0.2)
        self.assertLess(time.monotonic() - started, 5)

    def test_an_old_firmware_is_told_to_update(self):
        daemon = PairingDaemon(self.folder, PairingPanel())
        daemon.device_info = {}
        with self.assertRaisesRegex(OSError, 'update the firmware'):
            daemon.wifi_pair('Home', 'secret-pass')


@unittest.skipUnless(EXE, 'build/sim/virtual_panel is missing (run `.local/devenv/dev sim-build`)')
class VirtualPanelWifi(unittest.TestCase):
    """The firmware's own link code, reached over TCP after pairing over the USB line."""

    def setUp(self):
        from test_virtual_panel import Link
        self.port = free_port()
        self.panel = vp.VirtualPanel(env={'SIM_LINK_PORT': str(self.port)})
        self.panel.start()
        self.panel.wait_booted(20)
        self.usb = Link(self.panel)
        self.addCleanup(self.finish)

    def finish(self):
        self.usb.close()
        self.panel.cleanup()

    def pair(self, role='pc', name='Laptop'):
        device_id, key = noise_link.new_device_id(), noise_link.new_key()
        self.assertEqual(self.usb.request('AD_WIFI_SET {"ssid":"Home","password":"secret-pass"}', 'AD_WIFI_SET'),
                         'AD_WIFI_SET OK')
        line = json.dumps({'id': device_id.hex(), 'name': name, 'role': role, 'key': key.hex()})
        self.assertEqual(self.usb.request('AD_LINK_PAIR ' + line, 'AD_LINK_PAIR'), 'AD_LINK_PAIR OK')
        return device_id, key

    def connect(self, device_id, key):
        deadline = time.monotonic() + 5
        while True:  # the server starts listening once Wi-Fi is "connected"
            try:
                panel = panel_link.PanelLink('127.0.0.1', print, device_id, key, port=self.port)
                self.addCleanup(panel.close)
                return panel
            except ConnectionRefusedError:
                if time.monotonic() > deadline:
                    raise
                time.sleep(0.1)

    def answer(self, panel, line, prefix, seconds=5):
        panel.send_line(line)
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            for got in panel.read_lines():
                if got.startswith(prefix):
                    return got
        raise TimeoutError(f'no answer to {line!r}')

    def test_pair_over_usb_then_talk_over_wifi(self):
        device_id, key = self.pair()
        status = json.loads(self.usb.request('AD_WIFI_STATUS', '{"type":"wifi"'))
        self.assertEqual((status['state'], status['ssid']), ('connected', 'Home'))
        self.assertNotIn('secret-pass', json.dumps(status))
        panel = self.connect(device_id, key)
        self.assertEqual(panel.info['protocol'], 6)
        self.assertEqual(panel.info['wifi']['state'], 'connected')
        self.assertEqual(panel.info['devices'], 1)
        listed = json.loads(self.answer(panel, 'AD_LINK_LIST', '{"type":"devices"'))
        self.assertEqual(listed['devices'], [{'id': device_id.hex(), 'name': 'Laptop', 'role': 'pc', 'online': True}])
        self.assertNotIn(key.hex(), json.dumps(listed))
        # a layout over Wi-Fi: the same lines as over USB
        payload = json.dumps({'grid': [7, 4], 'buttons': [{'id': 1, 'label': 'Wi-Fi'}]}, separators=(',', ':'))
        panel.send_line('AD_CFG_BEGIN')
        panel.send_line('AD_CFG_DATA ' + payload)
        self.assertEqual(self.answer(panel, 'AD_CFG_END', 'AD_CFG_END'), 'AD_CFG_END OK 1')

    def test_a_stray_byte_on_usb_does_not_silence_wifi(self):
        """Pulling the cable leaves noise: half a line on USB used to keep every Wi-Fi line waiting for good."""
        device_id, key = self.pair()
        for stray in (b'x', b'\0', b'x' * 2000):  # the last is longer than a line may be
            with self.subTest(stray=stray[:4]):
                self.usb.ser.write(stray)
                time.sleep(0.2)
                panel = self.connect(device_id, key)
                self.assertEqual(self.answer(panel, 'AD_LINK_LIST', '{"type":"devices"')[:17], '{"type":"devices"')
                panel.close()

    def test_the_about_sheet_shows_the_network_and_the_link(self):
        self.panel.tap(52, 50, hold_ms=900)  # a long press on the logo
        self.panel.wait_for(lambda _: any('Wi-Fi off' in text for text in self.panel.texts()), 5, 'the Wi-Fi line')
        self.panel.tap(1200, 760)  # outside the card closes it
        device_id, key = self.pair()
        self.connect(device_id, key)
        self.panel.tap(52, 50, hold_ms=900)
        self.panel.wait_for(lambda _: 'On Wi-Fi 127.0.0.1 \u00b7 Home' in self.panel.texts(), 5, 'the network')
        self.assertFalse(any('secret-pass' in text for text in self.panel.texts()))

    def test_without_its_computer_a_wifi_panel_shows_the_clock_then_goes_dark(self):
        away = 'Laptop not connected'
        time.sleep(7)  # USB only, nothing paired: the keys stay, with NO PC, as before
        self.assertNotIn(away, self.panel.texts())
        keys = self.panel.state()['backlight']
        power_before = self.panel.state()['panel_power']
        self.pair()  # pairing over USB was the computer speaking; then it goes quiet
        self.panel.wait_for(lambda _: away in self.panel.texts(), 10, 'the away clock')
        lit = 4  # gamma 2.2(15 %) == 4, under the keys' level
        self.panel.wait_for(lambda state: state['backlight'] == lit, 5, 'the clock at 15 %')
        self.panel.advance(10 * 60 * 1000 + 500)
        self.panel.wait_for(lambda state: state['backlight'] == 0 and not state['panel_on'], 5, 'dark and panel sleep-in')
        self.assertEqual(self.panel.state()['panel_power'], power_before)  # 0x95 power register left untouched
        self.panel.tap(640, 400)  # a touch wakes the panel (sleep-out) and lights the clock again; it does not leave it
        self.panel.wait_for(lambda state: state['panel_on'] and state['backlight'] == lit, 5, 'the clock lit again')
        self.assertIn(away, self.panel.texts())
        self.panel.advance(31 * 1000)
        self.panel.wait_for(lambda state: state['backlight'] == 0 and not state['panel_on'], 5, 'dark again after 30 s')
        self.usb.heartbeat()  # the computer is back: sleep-out and keys lit
        self.panel.wait_for(lambda state: state['panel_on'] and state['backlight'] == keys and away not in self.panel.texts(), 5, 'the keys')

    def test_the_away_clock_uses_the_night_level_inside_the_night_hours(self):
        self.assertEqual(self.usb.request('AD_TIME 2026-12-11T23:15:00 24h +60', 'AD_TIME '), 'AD_TIME OK')
        start, end = '23:00', '01:00'  # across midnight
        self.assertEqual(self.usb.request(f'AD_NIGHT {start} {end} 5', 'AD_NIGHT '), 'AD_NIGHT OK')
        self.assertEqual(self.usb.request('AD_NIGHT 25:00 07:00 5', 'AD_NIGHT '), 'AD_NIGHT INVALID')
        self.pair()
        self.panel.wait_for(lambda state: state['backlight'] == 1, 15, 'the away clock at the night level (gamma 5% == 1)')

    def test_the_zone_from_the_computer_puts_the_panel_on_real_utc_and_is_kept(self):
        self.assertEqual(self.usb.request('AD_TIME 2026-12-11T15:00:00 24h +330', 'AD_TIME '), 'AD_TIME OK')
        utc = calendar.timegm((2026, 12, 11, 9, 30, 0))
        self.assertAlmostEqual(self.panel.state()['wall_us'] / 1e6, utc, delta=5)
        self.assertIn('time\tutc_off\t330', (self.panel.dir / 'nvs.txt').read_text())
        self.assertEqual(self.usb.request('AD_TIME 2026-12-11T15:00:00 24h +9999', 'AD_TIME '), 'AD_TIME INVALID')
        # an older host sends no offset: its local time is kept as it came, as before
        self.assertEqual(self.usb.request('AD_TIME 2026-12-11T15:00:00 24h', 'AD_TIME '), 'AD_TIME OK')
        self.assertAlmostEqual(self.panel.state()['wall_us'] / 1e6, calendar.timegm((2026, 12, 11, 15, 0, 0)), delta=5)

    def wait_line(self, panel, prefix, seconds=10):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            for got in panel.read_lines():
                if got.startswith(prefix):
                    return got
        raise TimeoutError(f'no {prefix!r}')

    @staticmethod
    def image(seed=1):
        """A 72 x 72 ADI1 image of about 26 KB (no runs), so it takes two binary pieces."""
        pixels = b''.join(bytes((1, (i * seed) % 256, i % 256, 40, 255)) for i in range(72 * 72))
        return b'ADI1' + bytes((72, 72, 1)) + struct.pack('<HI', 100, len(pixels)) + pixels

    def test_images_go_as_binary_pieces_over_wifi(self):
        panel = self.connect(*self.pair())
        self.assertEqual((panel.info['bin'], panel.binary_piece()), (16384, 16384))
        raw = self.image()
        panel.send_line(f'AD_IMG_BEGIN im:0123456789ab {len(raw)} {zlib.crc32(raw)} ack')
        panel.send_piece('AD_IMG_BIN', 0, raw[:16384])
        self.assertEqual(self.wait_line(panel, 'AD_IMG_DATA'), 'AD_IMG_DATA OK 16384')
        panel.send_piece('AD_IMG_BIN', 16384, raw[16384:])
        self.assertEqual(self.wait_line(panel, 'AD_IMG_DATA'), f'AD_IMG_DATA OK {len(raw)}')
        self.assertEqual(self.answer(panel, 'AD_IMG_END', 'AD_IMG_END'), 'AD_IMG_END OK im:0123456789ab')
        # a piece at the wrong offset is refused, and the line after it is read as a line again
        panel.send_line(f'AD_IMG_BEGIN im:0123456789ac {len(raw)} {zlib.crc32(raw)} ack')
        panel.send_piece('AD_IMG_BIN', 100, raw[:2000])
        self.assertEqual(self.wait_line(panel, 'AD_IMG_DATA'), 'AD_IMG_DATA INVALID')
        self.assertEqual(self.answer(panel, 'AD_IMG_END', 'AD_IMG_END'), 'AD_IMG_END INVALID')
        self.assertEqual(json.loads(self.answer(panel, '{"cmd":"get_info"}', '{"type":"info"'))['bin'], 16384)

    def test_the_usb_line_keeps_hex(self):
        import panel_serial
        usb = panel_serial.PanelSerial.__new__(panel_serial.PanelSerial)
        usb.info = {'bin': 16384}
        self.assertEqual(usb.binary_piece(), 0)

    def test_a_server_devices_piece_is_refused_and_its_bytes_are_not_read_as_lines(self):
        server = self.connect(*self.pair(role='server', name='Zima'))
        payload = b'AD_WIFI_CLEAR\n' * 100  # if these were read as lines, the panel would forget its network
        server.send_piece('AD_IMG_BIN', 0, payload)
        self.assertEqual(self.wait_line(server, 'AD_IMG_BIN'), 'AD_IMG_BIN DENIED')
        status = json.loads(self.usb.request('AD_WIFI_STATUS', '{"type":"wifi"'))
        self.assertEqual(status['ssid'], 'Home')

    def test_a_piece_that_stops_halfway_is_given_up_and_lines_work_again(self):
        panel = self.connect(*self.pair())
        raw = self.image()
        panel.send_line(f'AD_IMG_BEGIN im:0123456789ad {len(raw)} {zlib.crc32(raw)} ack')
        panel.ser.write(b'AD_IMG_BIN 0 16384\n' + raw[:5000])  # the rest never comes
        self.assertEqual(self.wait_line(panel, 'AD_IMG_DATA', seconds=10), 'AD_IMG_DATA INVALID')
        self.assertEqual(json.loads(self.answer(panel, '{"cmd":"get_info"}', '{"type":"info"'))['bin'], 16384)

    def test_a_firmware_update_goes_as_binary_pieces_over_wifi(self):
        image = ROOT / 'esp' / 'build' / 'idf6' / 'tessera.bin'
        if not image.exists():
            self.skipTest('no firmware image: run `.local/devenv/dev fw`')
        panel = self.connect(*self.pair())
        boots = len(self.panel.boots)
        progress = []
        panel.ota_upload(image.read_bytes(), progress.append)
        self.assertEqual(progress[-1], 100)
        self.assertLess(len(progress), len(image.read_bytes()) // 16384 + 3, 'not in 16 KB pieces')
        self.panel.wait_for(lambda _: len(self.panel.boots) > boots, 20, 'the restart into the new slot')
        # paired and with no computer talking, it shows the away clock rather than the keys
        self.panel.wait_for(lambda state: state['ota']['running'] == 1, 20, 'the new slot running')

    def editor_with_link(self, device_id, key):
        """The editor of a computer that is paired, with its host stopped and no cable."""
        from unittest.mock import Mock
        from tessera_app import Editor
        folder = temp_folder(self)
        (folder / 'profiles.json').write_text(json.dumps({'default_profile': 'Main', 'profiles': {'Main': {
            'match': [], 'pages': {'First': []}}}}))
        for patcher in (patch.object(panel_link.secrets_store, 'protect', lambda text: text),
                        patch.object(panel_link.secrets_store, 'unprotect', lambda text: text),
                        patch.dict('os.environ', {'TESSERA_PANEL_ADDRESS': f'127.0.0.1:{self.port}'}),
                        patch('tessera_app.FIRMWARE_FLAG_PATH', folder / 'flag.local.json'),
                        patch('host_runtime._installed_ports', return_value={}),
                        patch('host_runtime._espressif_ports', return_value=[])):
            self.enterContext(patcher)
        panel_link.LinkSettings(folder).keep(device_id, key.hex())
        controller = Mock()
        controller.processes.return_value = [object()]
        return Editor(folder / 'profiles.json', controller, dashboard=lambda: {'running': True, 'device': {}}), folder

    def test_the_editor_updates_the_panel_over_wifi_and_the_panel_keeps_the_new_firmware(self):
        import firmware_update
        from panel_serial import SUPPORTED_PROTOCOLS
        build = ROOT / 'esp' / 'build' / 'idf6'
        if not (build / 'tessera.bin').exists():
            self.skipTest('no firmware image: run `.local/devenv/dev fw`')
        editor, folder = self.editor_with_link(*self.pair())
        version = (ROOT / 'VERSION').read_text().strip()
        package = firmware_update.build_package(build, folder / 'dist', version, SUPPORTED_PROTOCOLS[-1])
        boots = len(self.panel.boots)
        self.usb.close()  # nobody on USB: only the network is left
        editor.command('firmware-install', {'package': str(package)})
        deadline = time.monotonic() + 100
        while editor.firmware_job['state'] == 'running' and time.monotonic() < deadline:
            time.sleep(0.1)
        job = editor.firmware_job
        self.assertEqual((job['state'], job.get('error')), ('done', None))
        self.assertEqual((job['result']['link'], job['result']['installed']), ('wifi', version))
        self.assertGreater(len(self.panel.boots), boots)
        ota = self.panel.state()['ota']
        self.assertEqual((ota['running'], ota['state']), (1, 'valid'), 'the answer over Wi-Fi keeps the new firmware')
        editor.controller.start.assert_called_once()

    def test_a_scan_lists_the_networks_and_only_a_computer_may_ask(self):
        self.assertEqual(json.loads(self.usb.request('AD_WIFI_NETWORKS', '{"type":"wifi_networks"'))['state'], 'idle')
        self.assertEqual(self.usb.request('AD_WIFI_SCAN', 'AD_WIFI_SCAN'), 'AD_WIFI_SCAN OK')
        self.assertEqual(json.loads(self.usb.request('AD_WIFI_NETWORKS', '{"type":"wifi_networks"')),
                         {'type': 'wifi_networks', 'state': 'running', 'networks': []})
        self.panel.advance(1100)
        answer = json.loads(self.usb.request('AD_WIFI_NETWORKS', '{"type":"wifi_networks"'))
        self.assertEqual(answer['state'], 'done')
        self.assertEqual([item['ssid'] for item in answer['networks']], ['Home', 'Caf\u00e9 "Guest"', 'Neighbour'])
        self.assertEqual(answer['networks'][0], {'ssid': 'Home', 'rssi': -48, 'locked': True, 'ghz5': True})
        status = json.loads(self.usb.request('AD_WIFI_STATUS', '{"type":"wifi"'))
        self.assertEqual(status['state'], 'off', 'looking around joins nothing')
        server = self.connect(*self.pair(role='server', name='Zima'))
        for line in ('AD_WIFI_SCAN', 'AD_WIFI_NETWORKS'):
            self.assertEqual(self.answer(server, line, line), f'{line} DENIED')

    def quiet(self, seconds=31):
        """Half a minute without a device, then the watchdog's next look."""
        self.panel.advance(seconds * 1000)
        time.sleep(1.5)

    def test_a_sleeping_laptop_never_resets_the_wifi_chip(self):
        self.connect(*self.pair()).close()
        for _ in range(4):
            self.quiet()
        self.assertGreaterEqual(len(self.panel.trace('router_answers')), 3)
        self.assertEqual(self.panel.trace('c5_reset'), [])

    def test_a_dead_link_resets_the_chip_three_times_and_then_restarts_the_panel(self):
        self.connect(*self.pair()).close()
        boots = len(self.panel.boots)
        self.panel.ctl('fault', name='wifi_dead', count=-1)
        for reset in (1, 2, 3):
            self.quiet()
            self.assertEqual(len(self.panel.trace('c5_reset')), reset)
            self.assertEqual(len(self.panel.boots), boots)
        self.quiet()
        self.panel.wait_for(lambda _: len(self.panel.boots) > boots, 10, 'the restart')

    def test_a_reset_that_helped_is_forgiven_and_a_panel_in_use_over_usb_is_not_restarted(self):
        self.connect(*self.pair()).close()
        boots = len(self.panel.boots)
        self.panel.ctl('fault', name='wifi_dead', count=2)
        for _ in range(3):  # two resets, then the router answers
            self.quiet()
        self.panel.ctl('fault', name='wifi_dead', count=-1)
        for _ in range(4):
            self.panel.advance(28 * 1000)
            self.usb.heartbeat()
            self.quiet(3)
        self.assertEqual([event['n'] for event in self.panel.trace('c5_reset')], [1, 2, 1, 2, 3])
        self.assertEqual(len(self.panel.trace('wifi_wait')), 1)
        self.assertEqual(len(self.panel.boots), boots, 'the panel restarted under a computer on USB')

    def test_an_unknown_device_or_wrong_key_gets_no_session(self):
        device_id, key = self.pair()
        self.connect(device_id, key).close()
        with self.assertRaises(ConnectionRefusedError):
            panel_link.PanelLink('127.0.0.1', print, device_id, bytes(32), port=self.port)
        with self.assertRaises(ConnectionRefusedError):
            panel_link.PanelLink('127.0.0.1', print, noise_link.new_device_id(), key, port=self.port)

    def test_a_server_device_may_only_drive_the_t3_screen(self):
        device_id, key = self.pair(role='server', name='Zima')
        server = self.connect(device_id, key)
        self.assertEqual(self.answer(server, 'AD_CFG_BEGIN', 'AD_CFG_BEGIN'), 'AD_CFG_BEGIN DENIED')
        self.assertEqual(self.answer(server, 'AD_WIFI_CLEAR', 'AD_WIFI_CLEAR'), 'AD_WIFI_CLEAR DENIED')
        self.assertTrue(self.answer(server, 'AD_T3 {"t3":[]}', 'AD_T3 ').startswith('AD_T3 '))
        self.assertNotIn('DENIED', self.answer(server, 'AD_T3 {"t3":[]}', 'AD_T3 '))

    def test_forgetting_a_device_ends_its_session(self):
        device_id, key = self.pair()
        panel = self.connect(device_id, key)
        self.assertEqual(self.usb.request(f'AD_LINK_FORGET {device_id.hex()}', 'AD_LINK_FORGET'), 'AD_LINK_FORGET OK')
        with self.assertRaises(OSError):
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline:
                panel.send_line('AD_PING')
                panel.read_lines()
                time.sleep(0.05)
        with self.assertRaises(ConnectionRefusedError):
            panel_link.PanelLink('127.0.0.1', print, device_id, key, port=self.port)

    def test_a_device_that_pairs_itself_again_hears_the_answer_and_then_loses_the_old_session(self):
        device_id, key = self.pair()
        panel = self.connect(device_id, key)
        new_key = noise_link.new_key()
        line = json.dumps({'id': device_id.hex(), 'name': 'Laptop', 'role': 'server', 'key': new_key.hex()})
        # AD_WIFI_CLEAR comes right behind, from a session that has ended by then: it must not be carried out
        panel.send_line('AD_LINK_PAIR ' + line + '\nAD_WIFI_CLEAR')
        self.assertEqual(self.wait_line(panel, 'AD_LINK_PAIR'), 'AD_LINK_PAIR OK')
        self.assertEqual(json.loads(self.usb.request('AD_WIFI_STATUS', '{"type":"wifi"'))['ssid'], 'Home')
        with self.assertRaises(ConnectionRefusedError):
            panel_link.PanelLink('127.0.0.1', print, device_id, key, port=self.port)
        again = self.connect(device_id, new_key)
        self.assertEqual(self.answer(again, 'AD_WIFI_CLEAR', 'AD_WIFI_CLEAR'), 'AD_WIFI_CLEAR DENIED')

    PAGE = json.dumps({'grid': [7, 4], 'buttons': [{'id': 1, 'label': 'Mine'}]}, separators=(',', ':'))

    def test_an_upload_belongs_to_the_connection_that_began_it(self):
        laptop, server_keys = self.pair(), self.pair(role='server', name='Zima')
        panel, server = self.connect(*laptop), self.connect(*server_keys)
        self.assertEqual(self.answer(panel, 'AD_CFG_BEGIN', 'AD_CFG_BEGIN'), 'AD_CFG_BEGIN OK')
        panel.send_line('AD_CFG_DATA ' + self.PAGE)
        self.answer(panel, 'AD_LINK_LIST', '{"type":"devices"')  # the data was read
        self.assertEqual(self.usb.request('AD_CFG_END', 'AD_CFG_END'), 'AD_CFG_END INVALID')
        self.assertEqual(self.answer(panel, 'AD_CFG_END', 'AD_CFG_END'), 'AD_CFG_END OK 1')
        raw = self.image()
        panel.send_line(f'AD_IMG_BEGIN im:0123456789ae {len(raw)} {zlib.crc32(raw)} ack')
        self.answer(panel, 'AD_LINK_LIST', '{"type":"devices"')
        self.assertEqual(self.usb.request('AD_IMG_END', 'AD_IMG_END'), 'AD_IMG_END INVALID')
        for at in range(0, len(raw), 16384):
            panel.send_piece('AD_IMG_BIN', at, raw[at:at + 16384])
            self.assertTrue(self.wait_line(panel, 'AD_IMG_DATA').startswith('AD_IMG_DATA OK'))
        self.assertEqual(self.answer(panel, 'AD_IMG_END', 'AD_IMG_END'), 'AD_IMG_END OK im:0123456789ae')
        # a firmware update: neither another computer's stray piece nor a server's malformed one ends it
        self.assertEqual(self.answer(panel, f'AD_OTA_BEGIN 8192 {"0" * 64}', 'AD_OTA_BEGIN'), 'AD_OTA_BEGIN OK')
        self.assertEqual(self.usb.request('AD_OTA_DATA 5 00', 'AD_OTA_DATA'), 'AD_OTA_DATA FAIL not_started')
        self.assertEqual(self.answer(server, 'AD_OTA_BIN x', 'AD_OTA_BIN'), 'AD_OTA_BIN DENIED')
        panel.send_piece('AD_OTA_BIN', 0, bytes(4096))
        self.assertEqual(self.wait_line(panel, 'AD_OTA_DATA'), 'AD_OTA_DATA OK 4096')
        self.assertEqual(self.answer(panel, 'AD_OTA_ABORT', 'AD_OTA_ABORT'), 'AD_OTA_ABORT OK')

    def test_uploads_end_with_their_connection(self):
        panel = self.connect(*self.pair())
        self.assertEqual(self.answer(panel, 'AD_CFG_BEGIN', 'AD_CFG_BEGIN'), 'AD_CFG_BEGIN OK')
        panel.send_line('AD_CFG_DATA ' + self.PAGE)
        self.assertEqual(self.answer(panel, f'AD_OTA_BEGIN 8192 {"0" * 64}', 'AD_OTA_BEGIN'), 'AD_OTA_BEGIN OK')
        panel.close()
        self.usb.wait(lambda text: 'its sender disconnected' in text, 5)
        self.assertEqual(self.usb.request('AD_CFG_END', 'AD_CFG_END'), 'AD_CFG_END INVALID')
        self.assertEqual(self.usb.request('AD_OTA_DATA 0 00', 'AD_OTA_DATA'), 'AD_OTA_DATA FAIL not_started')

    def test_key_presses_go_to_wifi_once_usb_is_quiet(self):
        device_id, key = self.pair()
        panel = self.connect(device_id, key)
        payload = json.dumps({'grid': [7, 4], 'buttons': [{'id': 1, 'label': 'Go'}]}, separators=(',', ':'))
        panel.send_line('AD_CFG_BEGIN')
        panel.send_line('AD_CFG_DATA ' + payload)
        self.answer(panel, 'AD_CFG_END', 'AD_CFG_END')
        quiet_until = time.monotonic() + 6.5  # the USB line stays quiet for longer than HOST_LINK_IDLE_US
        while time.monotonic() < quiet_until:  # while the laptop keeps its heartbeat, as the host does
            panel.send_line('{"cmd":"get_info","heartbeat":true}')
            panel.read_lines()
            time.sleep(0.5)
        self.assertEqual(json.loads(self.answer(panel, '{"cmd":"get_info"}', '{"type":"info"'))['link'], 'wifi')
        self.panel.tap_text('Go')
        event = json.loads(self.answer(panel, 'AD_PING', '{"type":"deck_event"'))
        self.assertEqual(event['button'], 1)
        self.answer(panel, 'AD_RAIL {"rail":[{"k":"keys"},{"k":"couch"}]}', 'AD_RAIL OK')
        self.panel.sleep(250)
        self.panel.tap_text('Couch')
        self.panel.sleep(350)
        self.panel.tap(550, 400)
        click = json.loads(self.answer(panel, 'AD_PING', '{"type":"couch"'))
        self.assertEqual(click['do'], 'left')
