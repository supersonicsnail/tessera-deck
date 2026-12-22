"""The T3 screen inside the PC host (host/t3_service.py): settings, the sign-in, and the thread that talks to T3."""
from __future__ import annotations

import json
from pathlib import Path
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'host'))
import t3_link  # noqa: E402
import t3_service  # noqa: E402


class ServiceTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        self.notices = []
        self.service = t3_service.T3Service(self.folder, log=lambda text: None,
                                            notify=lambda title, text: self.notices.append((title, text)))
        self.addCleanup(self.service.stop, wait=10)

    def test_the_address_is_tidied_and_another_server_forgets_the_sign_in(self):
        self.service.set_url('zima:3773/')
        self.assertEqual(self.service.url(), 'http://zima:3773')
        self.service._save({'url': 'http://zima:3773', 'token': 'sealed', 'expires_at': time.time() + 60})
        self.assertTrue(self.service.signed_in())
        self.service.set_url('http://zima:3773')  # the same server: still signed in
        self.assertTrue(self.service.signed_in())
        self.service.set_url('http://other:3773')
        self.assertFalse(self.service.signed_in())
        self.service._save({'url': 'http://zima:3773', 'token': 'sealed', 'expires_at': time.time() - 1})
        self.assertFalse(self.service.signed_in())  # expired

    def test_app_session_is_used_only_for_its_configured_server(self):
        self.service._save({'url': 'https://zima', 'token': 'sealed'})
        with patch('secrets_store.unprotect', return_value='mcp'), patch.dict(
                'os.environ', TESSERA_T3_APP_URL='https://zima/', TESSERA_T3_APP_TOKEN='app'):
            link = self.service._make_link()
            self.assertEqual(link.client.token, 'mcp')
            self.assertEqual(link.feed.token, 'app')
            self.assertEqual(link.feed.url, 'wss://zima/ws?orchestrationProtocol=2')
            self.service._save({'url': 'https://other', 'token': 'sealed'})
            self.assertIsNone(self.service._make_link().feed)

    def test_the_token_is_sealed_on_disk(self):
        self.service.set_url('http://zima:3773')
        self.service.pending_login = {'base': 'http://zima:3773', 'started': time.time()}
        with patch.object(t3_link, 'finish_login', return_value={'token': 'secret-token', 'expires_at': None}), \
                patch.object(t3_service.secrets_store, 'protect', side_effect=lambda text: f'$(sealed:{text[::-1]})'):
            self.service.finish_login('http://127.0.0.1/cb?code=x&state=y')
        saved = json.loads((self.folder / t3_service.FILE_NAME).read_text('utf-8'))
        self.assertNotIn('secret-token', json.dumps(saved))
        self.assertTrue(self.service.signed_in())

    def test_a_cancelled_sign_in_cannot_finish(self):
        self.service.set_url('http://zima:3773')
        self.service.pending_login = {'base': 'http://zima:3773', 'started': time.time()}
        self.service.cancel_login()
        self.assertFalse(self.service.login_waiting())
        with self.assertRaises(t3_link.T3AuthError):
            self.service.finish_login('http://127.0.0.1/cb?code=x&state=y')

    def test_stop_ends_the_thread(self):
        self.service.start()
        self.service.stop(wait=5)
        self.assertFalse(self.service.thread.is_alive())

    def test_without_notify_a_waiting_thread_is_only_shown(self):
        quiet = t3_service.T3Service(self.folder, log=lambda text: None)
        quiet._note({'t3': [{'id': 'a', 's': 'w', 'n': 'Port'}]})
        self.assertEqual(quiet.state['waiting'], 1)

    def test_history_payload_does_not_overwrite_active_lanes_or_notify(self):
        self.service._note({'t3': [{'id': 'a1', 's': 'r', 'n': 'Active'}]})
        self.service._note({'t3': [{'id': 'h1', 's': 'w', 'n': 'Settled'}], 'history': True, 'prev': False, 'more': True})
        self.assertEqual([lane['id'] for lane in self.service.state['lanes']], ['a1'])
        self.assertEqual(self.service.state['waiting'], 0)
        self.assertEqual(self.notices, [])

    def test_an_old_approval_page_does_not_sign_in(self):
        self.service.pending_login = {'base': 'http://zima:3773', 'started': time.time() - t3_service.LOGIN_SECONDS - 1}
        with self.assertRaises(t3_link.T3AuthError):
            self.service.finish_login('http://127.0.0.1/cb?code=x&state=y')

    def test_a_thread_that_starts_waiting_is_announced_once(self):
        sent = []
        self.service.attach(sent.append)
        lanes = {'t3': [{'id': 'a1', 'n': 'Wi-Fi link', 's': 'w'}, {'id': 'b2', 'n': '60 fps', 's': 'r'}]}
        self.service._send('AD_T3', json.dumps(lanes))
        self.service._send('AD_T3', json.dumps(lanes))
        self.assertEqual(self.notices, [('T3: waiting for you', 'Wi-Fi link')])
        self.assertEqual(self.service.state['waiting'], 1)
        self.assertEqual(sent[0], 'AD_T3 ' + json.dumps(lanes))
        self.service.detach()
        self.service._send('AD_T3', json.dumps(lanes))
        self.assertEqual(len(sent), 2)  # nothing goes out without a panel

    def test_the_thread_answers_a_tap_and_shows_what_went_wrong(self):
        calls = []

        class Client:
            def __init__(self, url, token):
                calls.append(('client', url, token))

            def call(self, tool, arguments):
                calls.append((tool, arguments))
                if tool == 't3_thread_list':
                    return {'threads': []}
                return {}
        self.service.client_factory = Client
        self.service._save({'url': 'http://zima:3773', 'token': 'plain'})
        sent = []
        self.service.attach(sent.append)
        with patch.object(t3_service.secrets_store, 'unprotect', side_effect=lambda value: value):
            self.service.act({'do': 'stop', 'id': 'ffffffff'})
            self.service.start()
            deadline = time.time() + 5
            while time.time() < deadline and not any(line.startswith('AD_NOTIFY') for line in sent):
                time.sleep(0.05)
        self.assertEqual(calls[0], ('client', 'http://zima:3773/mcp', 'plain'))
        self.assertIn('AD_NOTIFY warn 4 That thread is gone', sent)

    def test_without_a_sign_in_a_tap_says_so(self):
        self.service._save({'url': 'http://zima:3773'})
        sent = []
        self.service.attach(sent.append)
        self.service.act({'do': 'open', 'id': 'a1'})
        self.service.start()
        deadline = time.time() + 5
        while time.time() < deadline and not sent:
            time.sleep(0.05)
        self.assertEqual(json.loads(sent[0].split(' ', 1)[1]), {'t3': [], 'e': 'Sign in to T3 Code', 'auth': 1})


    def test_a_panel_hears_about_a_missing_sign_in_without_a_tap(self):
        self.service._save({'url': 'http://zima:3773'})
        sent = []
        self.service.attach(sent.append)
        self.service.start()
        deadline = time.time() + 5
        while time.time() < deadline and not sent:
            time.sleep(0.05)
        self.assertEqual(json.loads(sent[0].split(' ', 1)[1]), {'t3': [], 'e': 'Sign in to T3 Code', 'auth': 1})
        time.sleep(t3_service.TICK_SECONDS * 1.5)
        self.assertEqual(len(sent), 1)  # told once, not on every tick
    def test_attach_leaves_the_link_to_the_t3_thread(self):
        # attach runs on the reader thread: it must not touch the link while the T3 thread is in a tick with it
        link = t3_link.T3Link(None, self.service._send)
        link.last_line, link.opened, link.listed_at, link.problem = 'old', 'a1', 5.0, 'x'
        self.service.link = link
        self.service.attach(lambda line: None)
        self.assertEqual((link.last_line, link.opened, link.listed_at, link.problem), ('old', 'a1', 5.0, 'x'))
        self.assertTrue(self.service.fresh_panel.is_set())
        ticked = []
        link.tick = lambda: ticked.append((link.last_line, link.opened, link.listed_at, link.problem))
        self.service.start()
        deadline = time.time() + 5
        while time.time() < deadline and not ticked:
            time.sleep(0.02)
        self.assertEqual(ticked[0], ('', '', 0.0, ''))  # reset on the T3 thread, before its next tick
        self.assertFalse(self.service.fresh_panel.is_set())


if __name__ == '__main__':
    unittest.main()
