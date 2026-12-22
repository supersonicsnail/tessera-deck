"""The Zima server's T3 bridge (docker/t3-bridge/bridge.py): its setup line, its sign-in, and the T3 screen over Wi-Fi.

The end-to-end test runs the real firmware (the virtual panel, listening on TCP like the board does), pairs the bridge
over USB as a `server` device, signs it in to a stand-in T3 Code, and checks the panel shows the threads and sends
its taps back to the bridge rather than to the USB host.
"""
from __future__ import annotations

import json
import os
import socket
import sys
import tempfile
import threading
import time
import unittest
import urllib.request
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'host'), str(ROOT / 'docker' / 't3-bridge'), str(Path(__file__).parent)]

import bridge  # noqa: E402
import noise_link  # noqa: E402
from fake_t3_server import FakeT3Server  # noqa: E402

if sys.platform == 'linux':  # the virtual panel needs pty, so it runs on Linux only
    import virtual_panel as vp
    EXE = vp.find_exe()
else:
    vp = EXE = None

DIRECT = urllib.request.build_opener(urllib.request.ProxyHandler({}))


def free_port():
    with socket.socket() as probe:
        probe.bind(('127.0.0.1', 0))
        return probe.getsockname()[1]


def setup_line(panel='192.168.1.40', device_id=None, key=None):
    data = {'panel': panel, 'id': (device_id or bytes(range(8))).hex(), 'key': (key or bytes(range(32))).hex()}
    return 'tessera-link:' + json.dumps(data)


class SnoozeTest(unittest.TestCase):
    def test_all_firmware_snoozes_reach_t3_over_host_and_bridge(self):
        from unittest.mock import Mock
        import tesserad
        import t3_link
        from test_t3_link import FakeT3, NOW, link_with, thread

        choices = ('1h', '3h', 'morning')
        lines = [json.dumps({'type': 't3', 'do': 'snooze', 'id': t3_link.handle('d'), 'for': choice},
                            separators=(',', ':')) for choice in choices]
        for route in ('host', 'bridge'):
            with self.subTest(route=route):
                fake = FakeT3([thread('d', 'Done', 'completed')])
                link, _ = link_with(fake)
                link.tick()
                stop = threading.Event()
                panel = Mock()

                def read(stop=stop):
                    stop.set()
                    return lines

                panel.read_lines.side_effect = read
                if route == 'host':
                    daemon = Mock(panel=panel, stop=stop, t3=link)
                    daemon.note_answer.return_value = False
                    tesserad.Daemon.reader_loop(daemon, panel)
                else:
                    service = Mock(act=link.act)
                    bridge.serve_panel(panel, service, stop)
                self.assertEqual([args for tool, args in fake.calls if tool == 't3_thread_organize'],
                                 [{'threadId': 'd', 'action': 'snooze', 'snoozedUntil': t3_link.snooze_until(c, NOW)}
                                  for c in choices])


class SetupLine(unittest.TestCase):
    def test_the_editors_line_is_read_and_a_damaged_one_refused(self):
        self.assertEqual(bridge.parse_setup(setup_line())['panel'], '192.168.1.40')
        for line in ('', 'tessera-link:', 'tessera-link:{"id":"00","key":"11"}', setup_line()[:-3],
                     setup_line().replace('192.168.1.40', 'a b'), 'link:' + setup_line()[13:]):
            with self.subTest(line=line):
                with self.assertRaises(ValueError):
                    bridge.parse_setup(line)

    def test_the_setup_is_kept_private(self):
        with tempfile.TemporaryDirectory() as folder, patch.dict(os.environ, {'TESSERA_DATA': folder}):
            os.environ.pop('TESSERA_LINK', None)
            self.assertEqual(bridge.main(['setup', setup_line()]), 0)
            stored = Path(folder) / bridge.SETUP_FILE
            self.assertEqual(bridge.read_setup(Path(folder))['panel'], '192.168.1.40')
            if os.name == 'posix':
                self.assertEqual(stored.stat().st_mode & 0o777, 0o600)
            self.assertEqual(bridge.main(['setup', 'not a line']), 2)

    def test_serve_panel_forwards_width_and_snooze_duration(self):
        seen = []

        class FakePanel:
            def __init__(self):
                self.lines = [
                    json.dumps({'type': 't3', 'do': 'open', 'id': '0000000a', 'w': 626}, separators=(',', ':')),
                    json.dumps({'type': 't3', 'do': 'snooze', 'id': '0000000a', 'for': '3h'}, separators=(',', ':')),
                ]
                self.closed = False

            def read_lines(self):
                if self.lines:
                    return [self.lines.pop(0)]
                stop.set()
                return []

            def send_line(self, line):
                pass

            def close(self):
                self.closed = True

        class FakeService:
            def attach(self, sink):
                pass

            def detach(self):
                pass

            def act(self, msg):
                seen.append(msg)

        stop = threading.Event()
        panel = FakePanel()
        bridge.serve_panel(panel, FakeService(), stop)
        self.assertTrue(panel.closed)
        self.assertEqual(seen, [
            {'do': 'open', 'id': '0000000a', 'w': 626},
            {'do': 'snooze', 'id': '0000000a', 'for': '3h'},
        ])


@unittest.skipUnless(EXE, 'build/sim/virtual_panel is missing (run `.local/devenv/dev sim-build`)')
class BridgeOverWifi(unittest.TestCase):
    def setUp(self):
        from test_virtual_panel import Link
        self.folder = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.enterContext(patch('urllib.request.urlopen', DIRECT.open))  # t3_link: no proxy for the stand-in
        self.enterContext(patch.object(bridge.secrets_store, 'protect', bridge.secrets_store.protect))
        self.enterContext(patch.object(bridge.panel_link, 'mdns_lookup', return_value=None))
        self.t3 = FakeT3Server().start()
        self.addCleanup(self.t3.stop)
        self.port = free_port()
        self.panel = vp.VirtualPanel(env={'SIM_LINK_PORT': str(self.port)})
        self.panel.start()
        self.addCleanup(self.panel.cleanup)
        self.panel.wait_booted(20)
        self.usb = Link(self.panel)
        self.addCleanup(self.usb.close)

    def pair_server(self):
        device_id, key = noise_link.new_device_id(), noise_link.new_key()
        self.assertEqual(self.usb.request('AD_WIFI_SET {"ssid":"Home","password":"secret-pass"}', 'AD_WIFI_SET'),
                         'AD_WIFI_SET OK')
        pair = json.dumps({'id': device_id.hex(), 'name': 'Zima', 'role': 'server', 'key': key.hex()})
        self.assertEqual(self.usb.request('AD_LINK_PAIR ' + pair, 'AD_LINK_PAIR'), 'AD_LINK_PAIR OK')
        return setup_line(f'127.0.0.1:{self.port}', device_id, key)

    def sign_in(self):
        self.assertEqual(bridge.main(['t3', self.t3.url]), 0)
        callback = free_port()
        landed = []

        def browser(address):  # the person approves; T3 Code sends the browser to the bridge's callback
            def approve():
                with DIRECT.open(address) as page:
                    landed.append((page.geturl(), page.read().decode()))
            threading.Thread(target=approve, daemon=True).start()
        self.assertEqual(bridge.sign_in(self.folder, f'http://127.0.0.1:{callback}', opened=browser), 0)
        self.assertIn('Signed in', landed[0][1])
        stored = json.loads((self.folder / 't3.local.json').read_text())
        self.assertTrue(stored['token'])

    def start_bridge(self):
        line = self.pair_server()
        with patch.dict(os.environ, {'TESSERA_DATA': str(self.folder)}):
            os.environ.pop('TESSERA_LINK', None)
            self.assertEqual(bridge.main(['setup', line]), 0)
            self.sign_in()
        stop = threading.Event()
        runner = threading.Thread(target=bridge.run, args=(self.folder, stop), daemon=True)
        runner.start()
        self.addCleanup(runner.join, 5)
        self.addCleanup(stop.set)
        # The USB host keeps its heartbeat (it is the PC); the T3 screen is the bridge's.
        self.usb.heartbeat()
        self.usb.send('AD_VIEW t3')
        self.panel.wait_for(lambda _: 'Fix the Wi-Fi link' in self.panel.texts(), 15, 'the threads from T3 Code')

    def test_the_bridge_signs_in_and_drives_the_t3_screen(self):
        self.start_bridge()
        calls = len(self.t3.calls)
        self.panel.tap_text('Fix the Wi-Fi link')
        deadline = time.monotonic() + 10
        while 't3_thread_read' not in self.t3.calls[calls:] and time.monotonic() < deadline:
            self.usb.heartbeat()
            time.sleep(0.2)
        self.assertIn('t3_thread_read', self.t3.calls[calls:], 'the tap reached the bridge, which opened the thread')

    def test_live_suggestion_round_trip_through_the_panel(self):
        from websockets.sync.client import connect
        from websockets.sync.server import serve

        def suggest(ws):
            request = json.loads(ws.recv())
            if request['payload']['threadId'] == 'thread-done-3':
                ws.send(json.dumps({'_tag': 'Chunk', 'requestId': request['id'],
                                    'values': [{'text': 'Check the docs'}]}))
                ws.wait_closed()

        # The stand-in serves MCP and the app socket on separate ephemeral ports.
        listener = self.enterContext(serve(suggest, '127.0.0.1', 0))
        threading.Thread(target=listener.serve_forever, daemon=True).start()
        self.addCleanup(listener.shutdown)
        port = listener.socket.getsockname()[1]
        self.enterContext(patch('websockets.sync.client.connect',
                                side_effect=lambda url, **kw: connect(url.replace(str(self.t3.server_port), str(port)), **kw)))
        self.enterContext(patch.dict(os.environ, TESSERA_T3_APP_URL=self.t3.url, TESSERA_T3_APP_TOKEN='app'))
        tool = self.enterContext(patch.object(self.t3, 'tool', wraps=self.t3.tool))
        self.start_bridge()
        self.panel.tap_text('Docs pass')
        self.panel.wait_for(lambda _: 'Check the docs' in self.panel.texts(), 15, 'live suggestion')
        self.usb.heartbeat()
        self.panel.tap_text('Send')
        self.panel.wait_for(lambda _: 't3_thread_send' in self.t3.calls, 10, 'suggested reply')
        tool.assert_any_call('t3_thread_send', {'threadId': 'thread-done-3', 'message': 'Check the docs', 'mode': 'auto'})

    def test_a_server_key_cannot_change_the_keys(self):
        setup = bridge.parse_setup(self.pair_server())
        panel = bridge.connect(setup)
        self.addCleanup(panel.close)
        panel.send_line('AD_CFG_BEGIN')
        deadline = time.monotonic() + 5
        seen = []
        while time.monotonic() < deadline and 'AD_CFG_BEGIN DENIED' not in seen:
            seen += panel.read_lines()
        self.assertIn('AD_CFG_BEGIN DENIED', seen)


if __name__ == '__main__':
    unittest.main()
