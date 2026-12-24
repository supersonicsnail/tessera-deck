"""The editor's T3 Code page end to end, against a stand-in T3 Code server (tests/fake_t3_server.py).

The editor signs in from its own process and writes t3.local.json; a separate T3Service, as the host runs it, sees
the changed file and starts showing threads. On Windows the token is sealed with the real DPAPI; elsewhere (CI has
no Secret Service) the keyring is replaced by a reversible stand-in.
"""
from __future__ import annotations

import json
from pathlib import Path
import re
import sys
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.request
from contextlib import ExitStack
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'host'))
from fake_t3_server import FakeT3Server  # noqa: E402
from platform_marks import IS_WINDOWS  # noqa: E402
import secrets_store  # noqa: E402
import t3_service  # noqa: E402
from tessera_app import Editor, make_server  # noqa: E402

# Nothing here may go through a proxy that HTTP_PROXY names
DIRECT = urllib.request.build_opener(urllib.request.ProxyHandler({}))
SEALED = '$(keyring:{})'


def until(check, seconds=10.0):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        value = check()
        if value:
            return value
        time.sleep(0.05)
    raise AssertionError('timed out')


class T3DesktopTest(unittest.TestCase):
    def setUp(self):
        stack = ExitStack()
        self.addCleanup(stack.close)
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        if not IS_WINDOWS:  # a stand-in keyring: CI's Linux has no Secret Service
            vault = {}

            def seal(text):
                key = str(len(vault))
                vault[key] = text
                return SEALED.format(key)
            stack.enter_context(patch.object(secrets_store, 'protect', side_effect=seal))
            stack.enter_context(patch.object(secrets_store, 'unprotect',
                                             side_effect=lambda value: vault.get(value[len('$(keyring:'):-1], '')))
            self.vault = vault
        # urllib in t3_link would use a proxy from the environment: the stand-in is on this PC
        stack.enter_context(patch('urllib.request.urlopen', DIRECT.open))
        self.t3 = FakeT3Server().start()
        self.addCleanup(self.t3.stop)
        # The host's own T3 Code thread, as tesserad runs it, but it looks at its file and its stop flag more often
        stack.enter_context(patch.object(t3_service, 'TICK_SECONDS', 0.05))
        self.host = t3_service.T3Service(self.folder, log=lambda text: None)
        self.host.start()
        self.addCleanup(self.host.stop, wait=10)
        self.running = True
        (self.folder / 'profiles.json').write_text(json.dumps({'default_profile': 'Main', 'profiles': {
            'Main': {'match': [], 'pages': {'First': []}}}}))
        self.editor = Editor(self.folder / 'profiles.json', dashboard=self.dashboard)
        self.opened = []
        self.editor.open_url = self.opened.append
        self.server = make_server(self.editor, token='t3-test')
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.server.shutdown)
        self.url = f'http://127.0.0.1:{self.server.server_port}'
        self.session = ''
        launch = self.server.launch_url().split('#', 1)[1]
        self.session = self.post('/api/session', {}, {'X-Deck-Launch': launch})['session']

    def dashboard(self):
        """What tesserad writes to its runtime file (Daemon.t3_status), or nothing while the host is stopped."""
        if not self.running:
            return {'running': False, 'device': {}}
        state = self.host.state
        return {'running': True, 'device': {}, 't3': {'url': self.host.url(), 'signed_in': self.host.signed_in(),
                'connected': state['connected'], 'problem': state['problem'], 'waiting': state['waiting'],
                'working': state['working'], 'lanes': state['lanes']}}

    def post(self, path, data, headers=None):
        request = urllib.request.Request(self.url + path, json.dumps(data).encode(), {
            'Content-Type': 'application/json', 'X-Deck-Request': '1', 'X-Deck-Session': self.session, **(headers or {})})
        with DIRECT.open(request) as reply:
            return json.load(reply)

    def command(self, name, data=None):
        return self.post('/api/command/' + name, data or {})

    def refused(self, name, data=None):
        with self.assertRaises(urllib.error.HTTPError) as caught:
            self.command(name, data)
        message = json.load(caught.exception)['error']
        caught.exception.close()
        return message

    def status(self):
        request = urllib.request.Request(self.url + '/api/status', headers={'X-Deck-Session': self.session})
        with DIRECT.open(request) as reply:
            return json.load(reply)

    def approve(self):
        """Open the approval page the editor opened, as the browser would, and return the address it lands on."""
        self.assertEqual(len(self.opened), 1)
        with DIRECT.open(self.opened.pop()) as page:  # T3 approves and sends the browser to the editor's page
            landed, html = page.geturl(), page.read().decode()
        self.assertTrue(landed.startswith(self.url + '/t3-callback?'), landed)
        shown = re.search(r'<textarea[^>]*>([^<]*)</textarea>', html).group(1).replace('&amp;', '&')
        self.assertEqual(shown, landed, 'the page shows the address to copy')
        return landed

    def sign_in(self):
        self.command('t3-address', {'url': self.t3.url})
        state = self.command('t3-sign-in')
        self.assertTrue(state['pending'])
        self.assertTrue(state['address'].startswith(self.t3.url + '/oauth/mcp/authorize?'))
        return self.command('t3-finish', {'address': self.approve()})

    def test_sign_in_then_the_host_shows_the_threads_and_sign_out_clears_them(self):
        self.assertEqual(self.status()['t3']['signed_in'], False)
        state = self.sign_in()
        self.assertEqual(state, {'url': self.t3.url, 'signed_in': True, 'pending': False})
        saved = (self.folder / t3_service.FILE_NAME).read_text('utf-8')
        token = next(iter(self.t3.tokens))
        self.assertNotIn(token, saved, 'the token is sealed on disk')
        if IS_WINDOWS:
            self.assertIn('$(dpapi:', saved)
        # The host saw the new file and lists the threads: waiting first, then working, then done; no delegates
        t3 = until(lambda: (lambda s: s['t3'] if s['t3']['connected'] and len(s['t3']['lanes']) == 3 else None)(self.status()))
        self.assertEqual([lane['n'] for lane in t3['lanes']], ['Fix the Wi-Fi link', 'Port the renderer', 'Docs pass'])
        self.assertEqual([lane['s'] for lane in t3['lanes']], ['w', 'r', 'd'])
        self.assertEqual((t3['waiting'], t3['working']), (1, 1))
        self.assertNotIn(token, json.dumps(self.status()), 'the token never reaches the page')
        # Signing out in the editor empties the host's list
        self.command('t3-sign-out')
        t3 = until(lambda: (lambda s: s['t3'] if not s['t3']['lanes'] else None)(self.status()))
        self.assertEqual((t3['signed_in'], t3['connected'], t3['waiting']), (False, False, 0))
        self.assertEqual(json.loads((self.folder / t3_service.FILE_NAME).read_text('utf-8')), {'url': self.t3.url})

    def test_sign_in_works_while_the_host_is_stopped(self):
        self.running = False
        self.sign_in()
        t3 = self.status()['t3']
        self.assertEqual((t3['signed_in'], t3['connected'], t3['lanes']), (True, False, []))

    def test_a_revoked_sign_in_shows_as_a_problem(self):
        self.sign_in()
        until(lambda: self.status()['t3']['connected'])
        self.t3.revoke()
        problem = until(lambda: self.status()['t3']['problem'])
        self.assertIn('approved again', problem)

    def test_a_wrong_pasted_address_is_refused_and_the_sign_in_stays_open(self):
        self.command('t3-address', {'url': self.t3.url})
        self.command('t3-sign-in')
        landed = self.approve()
        for wrong, why in ((landed.replace('state=', 'state=x'), 'different sign-in'),
                           (landed.replace('/t3-callback', '/elsewhere'), 'not the address'),
                           (landed.replace('127.0.0.1', 'evil.example'), 'not the address'),
                           ('', 'Paste the whole address'), ('x' * 5000, 'Paste the whole address')):
            self.assertIn(why, self.refused('t3-finish', {'address': wrong}))
        self.assertTrue(self.status()['t3']['pending'])
        self.assertTrue(self.command('t3-finish', {'address': landed})['signed_in'])
        # The code worked once: the same address again is refused (no sign-in is waiting any more)
        self.assertIn('start it again', self.refused('t3-finish', {'address': landed}))

    def test_a_refused_approval_says_so(self):
        self.t3.deny = True
        self.command('t3-address', {'url': self.t3.url})
        self.command('t3-sign-in')
        with DIRECT.open(self.opened.pop()) as page:
            landed, html = page.geturl(), page.read().decode()
        self.assertIn('did not approve', html)
        self.assertIn('The user refused', self.refused('t3-finish', {'address': landed}))
        self.assertFalse(self.status()['t3']['signed_in'])

    def test_the_address_is_checked_and_a_new_one_drops_the_sign_in(self):
        for bad in ('ftp://zima', 'http://user:pw@zima:3773', 'http://zima:3773/?x=1', 'http://zima:port', 'http:// zima'):
            self.assertIn('T3 Code address', self.refused('t3-address', {'url': bad}))
        self.assertEqual(self.command('t3-address', {'url': 'zima:3773/'})['url'], 'http://zima:3773')
        self.sign_in()
        self.command('t3-sign-in')  # an approval started, then the address changed: it can't finish
        changed = self.command('t3-address', {'url': 'http://other:3773'})
        self.assertEqual(changed, {'url': 'http://other:3773', 'signed_in': False, 'pending': False})
        self.assertEqual(self.command('t3-address', {'url': ''})['url'], '')
        self.assertIn('Enter the T3 Code address first', self.refused('t3-sign-in'))

    def test_an_unreachable_server_is_a_plain_message(self):
        self.command('t3-address', {'url': 'http://127.0.0.1:9'})
        self.assertIn('could not be reached', self.refused('t3-sign-in'))
        self.assertFalse(self.status()['t3']['pending'])

    def test_the_callback_page_changes_nothing_and_needs_no_session(self):
        request = urllib.request.Request(self.url + '/t3-callback?code=<b>x</b>&state=y')
        with DIRECT.open(request) as page:
            html = page.read().decode()
            self.assertIn("frame-ancestors 'none'", page.headers['Content-Security-Policy'])
        self.assertNotIn('<b>x</b>', html, 'the address is escaped')
        self.assertIn('&lt;b&gt;x&lt;/b&gt;', html)
        self.assertFalse(self.status()['t3']['signed_in'])


    def test_saving_the_same_address_changes_nothing_and_another_forgets_the_old_token(self):
        self.sign_in()
        path = self.folder / t3_service.FILE_NAME
        before, sealed = path.stat().st_mtime_ns, json.loads(path.read_text('utf-8'))['token']
        time.sleep(0.02)
        self.assertTrue(self.command('t3-address', {'url': self.t3.url + '/'})['signed_in'])
        self.assertEqual(path.stat().st_mtime_ns, before, 'the host is not restarted for nothing')
        with patch.object(t3_service.T3Service, '_forget') as forget:
            self.command('t3-address', {'url': 'http://other:3773'})
        forget.assert_called_once_with(sealed)

    def test_an_old_approval_is_dropped_and_shows_sign_in_again(self):
        self.command('t3-address', {'url': self.t3.url})
        self.command('t3-sign-in')
        self.editor.t3.pending_login['started'] -= t3_service.LOGIN_SECONDS + 1
        self.assertFalse(self.status()['t3']['pending'])
        self.assertIn('start it again', self.refused('t3-finish', {'address': self.approve()}))

    def test_a_sign_in_cancelled_while_its_token_is_fetched_is_not_saved(self):
        self.command('t3-address', {'url': self.t3.url})
        self.command('t3-sign-in')
        landed = self.approve()
        real = t3_service.t3_link.finish_login

        def slow(pending, address):
            token = real(pending, address)
            self.command('t3-cancel')  # the user pressed Cancel while T3 Code answered
            return token
        with patch.object(t3_service.t3_link, 'finish_login', side_effect=slow):
            self.assertIn('cancelled', self.refused('t3-finish', {'address': landed}))
        self.assertFalse(self.status()['t3']['signed_in'])

    def test_a_token_that_looks_sealed_already_is_refused(self):
        self.t3.token_form = '$(dpapi:{})'
        self.command('t3-address', {'url': self.t3.url})
        self.command('t3-sign-in')
        self.assertIn('does not accept', self.refused('t3-finish', {'address': self.approve()}))
        self.assertFalse(self.status()['t3']['signed_in'])

    def test_a_file_the_host_cannot_read_for_a_moment_is_read_again(self):
        self.sign_in()
        until(lambda: self.status()['t3']['connected'])
        real, calls = self.host._read, []

        def flaky():
            if threading.current_thread() is not self.host.thread:
                return real()  # dashboard polling also reads the host settings
            calls.append(1)
            if len(calls) == 1:
                raise PermissionError('being replaced')
            return real()
        with patch.object(self.host, '_read', flaky):  # editor reads must not consume the simulated failure
            self.command('t3-sign-out')
            until(lambda: not self.status()['t3']['lanes'])
        self.assertGreaterEqual(len(calls), 2, 'read again on the next tick')


if __name__ == '__main__':
    unittest.main()
