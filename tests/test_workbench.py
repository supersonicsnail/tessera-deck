"""The Workbench on the host: its files, its own start, and trying a key. The page's content is not looked at."""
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
from platform_linux import editor_window
import tessera_app
import workbench

COPY = [{'type': 'hotkey', 'keys': 'ctrl+c'}]


class ServerTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.path = Path(folder.name) / 'profiles.json'
        self.path.write_text(json.dumps({'default_profile': 'Main', 'profiles': {'Main': {'match': [], 'pages': {'main': []}}}}))
        self.editor = idle_editor(self.path)
        self.server = tessera_app.make_server(self.editor)
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.server.shutdown)
        self.session, _ = self.server.keys.redeem(self.server.keys.launch_code())
        self.window = self.editor.key_tester.window = Mock()
        wait = patch.object(workbench.time, 'sleep')
        wait.start()
        self.addCleanup(wait.stop)

    def get(self, path, data=None, **headers):
        request = urllib.request.Request(f'http://127.0.0.1:{self.server.server_port}{path}',
                                         None if data is None else json.dumps(data).encode(), headers)
        try:
            with urllib.request.urlopen(request, timeout=5) as answer:
                return answer.status, answer.read(), answer.headers
        except urllib.error.HTTPError as error:
            with error:
                return error.code, error.read(), error.headers

    def command(self, name, data):
        code, raw, _ = self.get('/api/command/' + name, data, **{
            'X-Deck-Session': self.session, 'X-Deck-Request': '1', 'Content-Type': 'application/json'})
        return code, json.loads(raw)

    def test_the_page_and_every_file_it_loads(self):
        code, body, headers = self.get('/bench/')
        self.assertEqual((code, headers['Content-Type']), (200, 'text/html; charset=utf-8'))
        self.assertIn(b'start.js', body)
        self.assertIn("default-src 'self'", headers['Content-Security-Policy'])
        types_of = {'.js': 'text/javascript; charset=utf-8', '.css': 'text/css; charset=utf-8', '.woff2': 'font/woff2'}
        for file in (tessera_app.WEB / 'bench').iterdir():
            if file.suffix in types_of:
                code, _, headers = self.get('/bench/' + file.name)
                self.assertEqual((code, headers['Content-Type']), (200, types_of[file.suffix]), file.name)

    def test_no_other_files(self):
        for path in ('/bench', '/bench/package.json', '/bench/../core.js', '/bench/..%5Ccore.js', '/bench/..\\core.js', '/bench/gone.js'):
            self.assertEqual(self.get(path)[0], 404, path)

    def test_trying_a_key_hides_the_window_and_says_what_went_wrong(self):
        with patch.object(self.editor, 'host_call') as call:
            self.assertEqual(self.command('try-key', {'key': {'actions': COPY}}), (200, {'message': 'Done.'}))
            self.assertEqual(call.call_args[0][:2], ('run-actions', {'actions': COPY}))
            self.assertEqual([call[0] for call in self.window.method_calls], ['hide', 'show'])
            call.side_effect = ValueError('Discord is not open')
            self.assertEqual(self.command('try-key', {'key': {'actions': COPY}}), (400, {'error': 'Discord is not open'}))
        self.assertEqual(self.window.show.call_count, 2)
        self.assertEqual(self.command('try-key', {'key': {}})[0], 400)
        self.assertEqual(self.get('/api/command/try-key', {'key': {'actions': COPY}})[0], 403)

    def test_a_key_never_types_into_the_page_itself(self):
        self.editor.key_tester.window = None  # a browser tab, or Linux
        steps = {'hotkey': {'keys': 'ctrl+z'}, 'text': {'text': 'hi'}, 'window': {'op': 'close'}, 'mouse': {'op': 'left'},
                 'clipboard': {'text': 'hi', 'paste': True}}
        with patch.object(self.editor, 'host_call') as call:
            for kind, more in steps.items():
                with self.subTest(kind):
                    code, answer = self.command('try-key', {'key': {'actions': [{'type': 'open', 'target': 'a.exe'}, {'type': kind, **more}]}})
                    self.assertEqual(code, 400)
                    self.assertIn('Try it on the panel', answer['error'])
            call.assert_not_called()
            for step in ({'type': 'hotkey', 'keys': 'playpause'}, {'type': 'open', 'target': 'a.exe'}, {'type': 'clipboard', 'text': 'hi'}):
                self.assertEqual(self.command('try-key', {'key': {'actions': [step]}})[0], 200)
            self.assertEqual(call.call_count, 3)

    def test_a_key_that_could_reach_another_key_or_come_too_late_only_runs_on_the_panel(self):
        shortcut, press = {'type': 'hotkey', 'keys': 'ctrl+z'}, {'type': 'press', 'id': 1}
        timer = {'type': 'timer', 'name': 't', 'op': 'toggle', 'seconds': 2}
        refused = {'another key': [press], 'the look of another key': [{'type': 'state', 'button': 1}],
                   'a timer that types': [{**timer, 'actions': [shortcut]}], 'a timer that presses a key': [{**timer, 'actions': [press]}],
                   'a timer in a timer': [{**timer, 'actions': [{**timer, 'actions': [shortcut]}]}],
                   'a long wait': [{'type': 'delay', 'ms': 60000}, shortcut], 'slow typing': [{'type': 'text', 'text': 'a' * 100, 'delay_ms': 500}],
                   'slow typing of the clipboard': [{'type': 'text', 'text': '$(clipboard)', 'delay_ms': 1}],
                   'a program without a time limit': [{'type': 'shell', 'command': 'x'}, shortcut],
                   'a script without a time limit': [{'type': 'script', 'path': 'C:\\a.ps1'}, shortcut],
                   'a slow program': [{'type': 'shell', 'command': 'x', 'timeout': 300}, shortcut]}
        allowed = {'a plain timer': [timer], 'fast typing of the clipboard': [{'type': 'text', 'text': '$(clipboard)'}],
                   'a timer that opens': [{**timer, 'actions': [{'type': 'open', 'target': 'a.exe'}]}],
                   'a short wait': [{'type': 'delay', 'ms': 2000}, shortcut], 'a long wait that types nothing': [{'type': 'delay', 'ms': 60000}]}
        with patch.object(self.editor, 'host_call') as call:
            for name, actions in refused.items():
                with self.subTest(name):
                    code, answer = self.command('try-key', {'key': {'actions': actions}})
                    self.assertEqual(code, 400)
                    self.assertIn('Try it on the panel', answer['error'])
            call.assert_not_called()
            self.window.hide.assert_not_called()
            for name, actions in allowed.items():
                with self.subTest(name):
                    self.assertEqual(self.command('try-key', {'key': {'actions': actions}})[0], 200)

    def test_a_key_with_states_runs_what_the_panel_would(self):
        def states(*lists):
            return {'states': [{'label': 'x', **({} if steps is None else {'actions': steps})} for steps in lists]}
        mute, lock = [{'type': 'audio', 'target': 'mic', 'op': 'toggle'}], [{'type': 'open', 'target': 'a.exe'}]
        with patch.object(self.editor, 'host_call') as call:
            for key in (states(mute, mute), {'actions': lock, **states(mute, mute)}, {'actions': mute, **states(None, mute)}):
                self.assertEqual(self.command('try-key', {'key': key})[0], 200)
                self.assertEqual(call.call_args[0][:2], ('run-actions', {'actions': mute}))
            call.reset_mock()
            for key, reason in ((states(mute, lock), 'Try it on the panel'), (states([], []), 'does nothing yet'), (states(None, None), 'does nothing yet')):
                code, answer = self.command('try-key', {'key': key})
                self.assertEqual(code, 400)
                self.assertIn(reason, answer['error'])
            call.assert_not_called()

    def test_picking_a_file_or_a_program(self):
        with patch.object(self.editor, 'pick_file', return_value={'path': 'C:\\a.txt'}) as pick, \
                patch.object(self.editor, 'program_details', return_value={'target': 'C:\\b.exe'}):
            self.assertEqual(self.command('pick-to-open', {})[1], {'path': 'C:\\a.txt'})
            pick.return_value = {'path': 'C:\\b.EXE'}
            self.assertEqual(self.command('pick-to-open', {})[1], {'target': 'C:\\b.exe'})

    def test_the_host_checks_the_steps_and_runs_them(self):
        daemon = Mock(profile='p', config={'profiles': {'p': {'pages': {'main': []}}}}, state_lock=threading.RLock())
        api = ControlServer(daemon, self.path.parent / 'api.json')
        api.run_actions({'actions': COPY})
        daemon.try_actions.assert_called_once_with(COPY)
        with self.assertRaises(ValueError):
            api.run_actions({'actions': [{'type': 'nonsense'}]})


class StartTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        (self.root / 'host').mkdir()
        self.system, self.editor, self.server = Mock(), Mock(), Mock()
        self.server.launch_url.return_value = 'http://127.0.0.1:5/#code'
        for name, value in (('load', Mock(return_value=self.system)), ('webbrowser', Mock())):
            fake = patch.object(workbench, name, value)
            fake.start()
            self.addCleanup(fake.stop)

    def run_it(self):
        workbench.run(self.editor, Mock(return_value=self.server), self.root)

    def test_a_window(self):
        self.system.open_page_window.return_value = True
        self.run_it()
        url, opened, size, root = self.system.open_page_window.call_args[0]
        self.assertEqual((url, size, root), ('http://127.0.0.1:5/bench/#code', (1366, 768), self.root))
        window = Mock()
        opened(window)
        self.assertIs(self.editor.key_tester.window, window)
        self.server.server_close.assert_called_once()
        workbench.webbrowser.open.assert_not_called()

    def test_a_second_start_only_says_so(self):
        lock = workbench.InstanceLock(self.root / 'host/bench.local.lock')
        self.assertTrue(lock.acquire())
        self.addCleanup(lock.release)
        self.run_it()
        self.system.open_page_window.assert_not_called()
        self.system.tell.assert_called_once()

    def test_the_browser_is_the_fallback(self):
        self.system.open_page_window.return_value = False
        self.run_it()
        workbench.webbrowser.open.assert_called_once_with('http://127.0.0.1:5/bench/#code')

    def test_the_command_line(self):
        with patch('sys.argv', ['tessera_app.py', '--bench']), patch.object(workbench, 'run') as run, \
                patch.object(tessera_app, 'Editor') as editor, patch.object(tessera_app, 'Controller'):
            tessera_app.main()
        run.assert_called_once_with(editor.return_value, tessera_app.make_server, tessera_app.ROOT)

    def test_linux_centres_the_window(self):
        with patch.object(editor_window, 'open_native_window', return_value=True) as opened:
            self.assertTrue(editor_window.open_page_window('u', None, (1366, 768), Path('.')))
        screen = types.SimpleNamespace(x=0, y=40, width=1920, height=1040)
        self.assertEqual(opened.call_args[0][1](screen), (1366, 768, 277, 176))


if __name__ == '__main__':
    unittest.main()
