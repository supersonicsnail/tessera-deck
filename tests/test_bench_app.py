"""The Workbench: its files on the server, its own start and its tray entry. The page's content is not looked at."""
from pathlib import Path
import tempfile
import threading
import types
import unittest
import urllib.error
import urllib.request
from unittest.mock import Mock, patch

import repo  # noqa: F401  (puts host/ on the path)
import tessera_app
from platform_linux import editor_window


class BenchFilesTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        web = Path(folder.name)
        for name in ('bench/index.html', 'bench/rubik.woff2', 'bench/notes.txt', 'bench/model.js', 'grab/model.js', 'grab/grab.js'):
            (web / name).parent.mkdir(exist_ok=True)
            (web / name).write_text(name)
        fake = patch.object(tessera_app, 'WEB', web)
        fake.start()
        self.addCleanup(fake.stop)
        self.server = tessera_app.make_server(Mock())
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.server.shutdown)

    def get(self, path):
        try:
            with urllib.request.urlopen(f'http://127.0.0.1:{self.server.server_port}{path}', timeout=5) as answer:
                return answer.status, answer.read().decode(), answer.headers
        except urllib.error.HTTPError as error:
            with error:
                return error.code, '', error.headers

    def test_only_the_listed_files_and_the_shared_ones_from_grab(self):
        code, body, headers = self.get('/bench/')
        self.assertEqual((code, body, headers['Content-Type']), (200, 'bench/index.html', 'text/html; charset=utf-8'))
        self.assertIn("default-src 'self'", headers['Content-Security-Policy'])
        self.assertEqual(self.get('/bench/rubik.woff2')[2]['Content-Type'], 'font/woff2')
        self.assertEqual(self.get('/bench/model.js')[1], 'grab/model.js')
        for path in ('/bench/notes.txt', '/bench/grab.js', '/bench/../grab/model.js', '/bench/gl.js', '/bench'):
            self.assertEqual(self.get(path)[0], 404, path)


class BenchStartTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        (self.root / 'host').mkdir()
        self.window, self.editor = Mock(), Mock()
        self.server = Mock()
        self.server.launch_url.return_value = 'http://127.0.0.1:5/#code'
        for name, value in (('ROOT', self.root), ('Editor', Mock(return_value=self.editor)), ('Controller', Mock()),
                            ('make_server', Mock(return_value=self.server)), ('webbrowser', Mock()),
                            ('load', Mock(return_value=self.window))):
            fake = patch.object(tessera_app, name, value)
            fake.start()
            self.addCleanup(fake.stop)

    def test_a_normal_window_without_a_scan(self):
        self.window.open_page_window.return_value = True
        with patch('sys.argv', ['tessera_app.py', '--bench']):
            tessera_app.main()
        url, _, root, size = self.window.open_page_window.call_args[0]
        self.assertEqual((url, root, size), ('http://127.0.0.1:5/bench/#code', self.root, (1366, 768)))
        self.editor.grab.scan.assert_not_called()
        self.server.server_close.assert_called_once()
        tessera_app.webbrowser.open.assert_not_called()

    def test_a_second_start_opens_nothing(self):
        lock = tessera_app.InstanceLock(self.root / 'host/bench.local.lock')
        self.assertTrue(lock.acquire())
        self.addCleanup(lock.release)
        tessera_app.run_bench(None)
        self.window.open_page_window.assert_not_called()

    def test_the_browser_is_the_fallback(self):
        self.window.open_page_window.return_value = False
        tessera_app.run_bench(None)
        tessera_app.webbrowser.open.assert_called_once_with('http://127.0.0.1:5/bench/#code')

    def test_grab_still_scans_and_covers_the_screen(self):
        self.window.open_page_window.return_value = True
        tessera_app.run_grab(None)
        self.editor.grab.scan.assert_called_once()
        self.assertIsNone(self.window.open_page_window.call_args[0][3])


class LinuxWindowTests(unittest.TestCase):
    def test_a_size_gives_a_centred_window_and_none_gives_the_browser(self):
        with patch.object(editor_window, 'open_native_window', return_value=True) as opened:
            self.assertFalse(editor_window.open_page_window('u', None, Path('.')))
            opened.assert_not_called()
            self.assertTrue(editor_window.open_page_window('u', None, Path('.'), (1366, 768)))
        screen = types.SimpleNamespace(x=0, y=40, width=1920, height=1040)
        self.assertEqual(opened.call_args[0][1](screen), (1366, 768, 277, 176))


if __name__ == '__main__':
    unittest.main()
