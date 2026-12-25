"""The routes and commands behind "Make keys from Windows", with a fake desktop, window and host."""
import json
from pathlib import Path
import tempfile
import threading
import types
import unittest
import urllib.error
import urllib.request
from unittest.mock import Mock, patch

import repo  # noqa: F401  (puts host/ on the path)
from host_support import idle_editor
from control_api import ControlServer
import grab_app
import tessera_app

SCAN = {'image': b'\x89PNG fake', 'width': 1920, 'height': 1080, 'things': [{'id': 'a', 'name': 'Mute'}]}
COPY = [{'type': 'hotkey', 'keys': 'ctrl+c'}]


class GrabTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.path = Path(folder.name) / 'profiles.json'
        self.path.write_text(json.dumps({'default_profile': 'Main', 'profiles': {'Main': {'match': [], 'pages': {'main': [
            {'id': 3, 'label': 'Gone', 'actions': [{'type': 'open', 'target': 'C:\\Nowhere\\Chrome.exe'}]},
            {'id': 4, 'label': 'Web', 'actions': [{'type': 'open', 'target': 'https://example.com'}]}]}}}}))
        self.editor = idle_editor(self.path)
        self.server = tessera_app.make_server(self.editor)
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.server.shutdown)
        self.session, self.cookie = self.server.keys.redeem(self.server.keys.launch_code())
        self.window = self.editor.grab.window = Mock()
        fake = patch.object(grab_app, 'load', return_value=types.SimpleNamespace(scan=lambda: SCAN, locate=lambda target: None))
        fake.start()
        self.addCleanup(fake.stop)
        wait = patch.object(grab_app.time, 'sleep')
        wait.start()
        self.addCleanup(wait.stop)

    def get(self, path, data=None, **headers):
        request = urllib.request.Request(f'http://127.0.0.1:{self.server.server_port}{path}',
                                         None if data is None else json.dumps(data).encode(), headers)
        try:
            with urllib.request.urlopen(request, timeout=5) as answer:
                return answer.status, answer.read()
        except urllib.error.HTTPError as error:
            with error:
                return error.code, error.read()

    def command(self, name, data=None):
        code, raw = self.get('/api/command/' + name, data or {}, **{
            'X-Deck-Session': self.session, 'X-Deck-Request': '1', 'Content-Type': 'application/json'})
        return code, json.loads(raw)

    def test_files(self):
        self.assertEqual(self.get('/grab/desktop-api.js')[0], 200)
        self.assertEqual(self.get('/grab/commissioner.woff2')[0], 200)
        self.assertEqual(self.get('/grab/../core.js')[0], 404)

    def test_scan_hides_the_window_and_the_picture_needs_a_session(self):
        code, scan = self.command('grab-scan')
        self.assertEqual((code, scan['things'], scan['width']), (200, SCAN['things'], 1920))
        self.assertEqual([call[0] for call in self.window.method_calls], ['hide', 'show'])
        for path in ('/api/grab', scan['picture']):
            self.assertEqual(self.get(path)[0], 401)
            self.assertEqual(self.get(path, **{'X-Deck-Session': self.session})[0], 200)
        cookie = f'deck_preview_{self.server.server_port}={self.cookie}'
        self.assertEqual(self.get(scan['picture'], Cookie=cookie), (200, SCAN['image']))
        self.assertEqual(self.get('/api/command/grab-scan', {})[0], 403)
        self.assertEqual([file.name for file in self.path.parent.rglob('*') if file.is_file()
                          and SCAN['image'] in file.read_bytes()], [])

    def test_run_goes_to_the_host_and_its_reason_comes_back(self):
        with patch.object(self.editor, 'host_call') as call:
            self.assertEqual(self.command('grab-run', {'key': {'actions': COPY}})[0], 200)
            self.assertEqual(call.call_args[0][:2], ('run-actions', {'actions': COPY}))
            call.side_effect = ValueError('Discord is not open')
            self.assertEqual(self.command('grab-run', {'key': {'actions': COPY}}), (400, {'error': 'Discord is not open'}))
        self.assertEqual(self.window.show.call_count, 2)
        self.assertEqual(self.command('grab-run', {'key': {}})[0], 400)

    def test_problems_pick_and_close(self):
        self.assertEqual(self.command('grab-problems')[1], {'problems': {'main/3': 'Chrome is not on this PC any more'}})
        with patch.object(self.editor, 'pick_file', return_value={'path': 'C:\\a.txt'}):
            self.assertEqual(self.command('grab-pick')[1], {'path': 'C:\\a.txt'})
        self.assertEqual(self.command('grab-close')[0], 400)
        closed = threading.Event()
        self.editor.grab.finish = closed.set
        self.assertEqual(self.command('grab-close')[0], 200)
        self.assertTrue(closed.wait(3))

    def test_the_host_route_checks_and_runs_the_steps(self):
        daemon = Mock(profile='p', config={'profiles': {'p': {'pages': {'main': []}}}}, state_lock=threading.RLock())
        api = ControlServer(daemon, self.path.parent / 'api.json')
        api.run_actions({'actions': COPY})
        daemon.try_actions.assert_called_once_with(COPY)
        with self.assertRaises(ValueError):
            api.run_actions({'actions': [{'type': 'nonsense'}]})


if __name__ == '__main__':
    unittest.main()
