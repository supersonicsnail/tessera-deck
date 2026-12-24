"""The to-do screen inside the PC host (host/todo_service.py, host/google_tasks.py): the Google sign-in, the list sent to
the panel in pieces, and the panel's ticks reaching Google in order, acknowledged, and sent again when they did not."""
from __future__ import annotations

import json
from pathlib import Path
import sys
import tempfile
import unittest
import urllib.parse
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'host'))
import cockpit  # noqa: E402
import google_tasks  # noqa: E402
import todo_service  # noqa: E402

CLIENT = '1234-abc.apps.googleusercontent.com'


class FakeGoogle:
    """Google's token and Tasks endpoints, enough for the service."""

    def __init__(self):
        self.tasks = {}
        self.down = False
        self.reads_fail = False
        self.refuse = None  # (status, body, headers) for every Tasks call
        self.revoked = False
        self.calls = []

    def add(self, task_id, title, status='needsAction', due=None, position=None, completed=None, parent=None):
        self.tasks[task_id] = {'id': task_id, 'title': title, 'status': status, 'position': position or f'{len(self.tasks):08d}',
                               **({'due': due} if due else {}), **({'completed': completed} if completed else {}),
                               **({'parent': parent} if parent else {})}

    def __call__(self, method, url, body=None, headers=None):
        if self.down:
            raise google_tasks.GoogleError('Google could not be reached: offline')
        self.calls.append((method, url.split('?')[0]))
        form = dict(urllib.parse.parse_qsl(body.decode('ascii'))) if body and method == 'POST' and 'googleapis.com/token' in url else {}
        if url == google_tasks.TOKEN_URL:
            if form.get('grant_type') == 'authorization_code':
                return 200, json.dumps({'refresh_token': 'refresh-1', 'access_token': 'access-1'}).encode()
            if self.revoked:
                return 400, b'{"error":"invalid_grant"}'
            return 200, b'{"access_token":"access-1"}'
        if url.startswith(google_tasks.REVOKE_URL):
            self.revoked = True
            return 200, b'{}'
        if headers.get('Authorization') != 'Bearer access-1':
            return 401, b'{}'
        if self.refuse:
            return self.refuse
        path = url.split('?')[0].removeprefix(google_tasks.API)
        if method == 'GET' and path == '/lists/%40default/tasks':
            if self.reads_fail:
                return 503, b'{}'
            return 200, json.dumps({'items': [task for task in self.tasks.values() if not task.get('hidden')]}).encode()
        if method == 'POST' and path == '/lists/%40default/clear':
            for task in self.tasks.values():
                if task['status'] == 'completed':
                    task['hidden'] = True
            return 204, b''
        if method == 'PATCH' and path.startswith('/lists/%40default/tasks/'):
            task = self.tasks.get(urllib.parse.unquote(path.rsplit('/', 1)[1]))
            if task is None:
                return 404, b'{}'
            change = json.loads(body)
            task['status'] = change['status']
            if change['status'] == 'completed':
                task['completed'] = '2026-12-12T10:00:00.000Z'
            else:
                task.pop('completed', None)
            return 200, json.dumps(task).encode()
        return 404, b'{}'


def sealed(text):
    return f'S:{text}'


def unsealed(value):
    return value[2:] if isinstance(value, str) and value.startswith('S:') else value


class ServiceTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        for name, fake in (('protect', sealed), ('unprotect', unsealed)):
            patcher = patch.object(todo_service.secrets_store, name, side_effect=fake)
            patcher.start()
            self.addCleanup(patcher.stop)
        self.google = FakeGoogle()
        self.now = 1000.0
        self.service = todo_service.TodoService(self.folder, log=lambda text: None, fetch=self.google, clock=lambda: self.now)
        self.lines = []
        self.addCleanup(self.service.stop)

    def sign_in(self):
        self.service.set_client(CLIENT, 'client-secret')
        address = self.service.begin_login('http://127.0.0.1:5000/todo-callback')
        query = urllib.parse.parse_qs(urllib.parse.urlsplit(address).query)
        self.assertEqual(query['redirect_uri'], ['http://127.0.0.1:5000/todo-callback'])
        self.assertEqual(query['code_challenge_method'], ['S256'])
        self.service.finish_login(f'?state={query["state"][0]}&code=the-code')

    def attach(self):
        self.lines.clear()
        self.service.attach(self.lines.append)

    def sent(self):
        """The last list the panel got, its pieces joined."""
        pieces = [json.loads(line.removeprefix('AD_TODO ')) for line in self.lines]
        last = [piece for piece in pieces if piece['i'] == 0][-1]
        tail = pieces[pieces.index(last):pieces.index(last) + last['n']]
        return dict(last, items=[item for piece in tail for item in piece.get('items', [])]) if 'keep' not in last else last

    def test_the_sign_in_is_kept_sealed_and_a_foreign_answer_is_refused(self):
        self.service.set_client(CLIENT, 'client-secret')
        self.service.begin_login('http://127.0.0.1:5000/todo-callback')
        with self.assertRaises(google_tasks.GoogleAuthError):
            self.service.finish_login('?state=not-ours&code=x')
        self.sign_in()
        saved = (self.folder / todo_service.FILE_NAME).read_text('utf-8')
        self.assertNotIn('"refresh-1"', saved)
        self.assertNotIn('"client-secret"', saved)
        self.assertTrue(self.service.signed_in())
        self.service.set_client('other.apps.googleusercontent.com', 'x')  # another client: the old sign-in is gone
        self.assertFalse(self.service.signed_in())
        with self.assertRaises(ValueError):
            self.service.set_client('not-a-client-id', 'x')

    def test_signed_out_the_panel_keeps_its_own_list(self):
        self.attach()
        self.service.tick()
        self.assertEqual(self.sent(), {'i': 0, 'n': 1, 'keep': 1, 'ack': 0, 'e': 'Google Tasks is not set up on the PC', 'auth': 1})

    def test_the_list_reaches_the_panel_and_ticks_reach_google(self):
        self.google.add('t1', 'Water the plants', due='2026-12-12T00:00:00.000Z')
        self.google.add('t2', '! Pay the bill')
        self.google.add('t3', 'Send the photos', status='completed', completed='2026-12-11T09:00:00.000Z')
        self.sign_in()
        self.attach()
        self.service.tick()
        first = self.sent()
        self.assertEqual(first['ack'], 0)
        tag = {item['t']: item['id'] for item in first['items']}
        self.assertEqual(first['items'], [{'id': tag['Water the plants'], 't': 'Water the plants', 'd': 20261212},
                                          {'id': tag['Pay the bill'], 't': 'Pay the bill', 's': 1},
                                          {'id': tag['Send the photos'], 't': 'Send the photos', 'x': 1}])
        # A tick: Google has it, and the next list says so.
        self.service.act({'type': 'todo', 'do': 'done', 'id': tag['Water the plants'], 'n': 1})
        self.service.tick(self.service.jobs.get_nowait())
        self.assertEqual(self.google.tasks['t1']['status'], 'completed')
        self.assertEqual(self.sent()['ack'], 1)
        # The same tick sent again (the panel did not see the ack yet): nothing happens twice.
        self.google.tasks['t1']['status'] = 'needsAction'
        self.service.tick({'do': 'done', 'id': tag['Water the plants'], 'n': 1})
        self.assertEqual(self.google.tasks['t1']['status'], 'needsAction')
        # Clear done hides the done ones at Google.
        self.service.tick({'do': 'clear', 'n': 2})
        self.assertNotIn('Send the photos', [item['t'] for item in self.sent()['items']])
        self.assertEqual(self.sent()['ack'], 2)

    def test_a_new_panel_connection_starts_the_numbers_over(self):
        self.google.add('t1', 'Water the plants')
        self.sign_in()
        self.attach()
        self.service.tick({'do': 'done', 'id': todo_service.handle('t1'), 'n': 5})
        self.assertEqual(self.sent()['ack'], 5)
        self.attach()  # the panel restarted: its numbers start over, and it hears the whole list again
        self.service.tick()
        self.assertEqual(self.sent()['ack'], 0)
        self.service.tick({'do': 'undo', 'id': todo_service.handle('t1'), 'n': 1})
        self.assertEqual(self.google.tasks['t1']['status'], 'needsAction')

    def test_ticks_wait_while_google_is_away(self):
        self.google.add('t1', 'Water the plants')
        self.sign_in()
        self.attach()
        self.service.tick()
        self.google.down = True
        self.service.tick({'do': 'done', 'id': todo_service.handle('t1'), 'n': 1})
        sent = self.sent()
        self.assertEqual(sent['ack'], 0)
        self.assertIn('could not be reached', sent['e'])
        self.assertEqual(len(sent['items']), 1)  # the last list Google gave is still the panel's
        self.google.down = False
        self.now += todo_service.RETRY_SECONDS
        self.service.tick()
        self.assertEqual(self.google.tasks['t1']['status'], 'completed')
        self.assertEqual(self.sent()['ack'], 1)
        self.assertNotIn('e', self.sent())

    def test_google_asking_to_slow_down_is_obeyed_and_is_no_lost_sign_in(self):
        self.google.add('t1', 'Water the plants')
        self.sign_in()
        self.attach()
        self.service.tick()
        old = json.dumps({'error': {'code': 403, 'message': 'Rate Limit Exceeded', 'errors': [{'reason': 'rateLimitExceeded'}]}}).encode()
        new = json.dumps({'error': {'code': 429, 'status': 'RESOURCE_EXHAUSTED'}}).encode()
        for number, (answer, wait) in enumerate((((429, new, {'retry-after': '120'}), 120), ((403, old, {}), google_tasks.RATE_SECONDS),
                                                 ((429, new, {'Retry-After': '99999999'}), 900)), 1):
            with self.subTest(answer=answer):
                self.google.refuse = answer
                self.service.tick({'do': 'done', 'id': todo_service.handle('t1'), 'n': number})
                self.assertFalse(self.service.state['auth'])
                self.assertIn('slow down', self.sent()['e'])
                calls = len(self.google.calls)
                self.now += wait - 1
                self.service.tick()
                self.service.tick()
                self.assertEqual(len(self.google.calls), calls, 'nothing is asked during the pause')
                self.google.refuse = None
                self.now += 1
                self.service.tick()
                self.assertEqual(self.sent()['ack'], number)

    def test_a_403_for_a_missing_permission_still_asks_for_a_new_sign_in(self):
        self.sign_in()
        self.attach()
        self.google.refuse = 403, b'{"error":{"status":"PERMISSION_DENIED","message":"no scope"}}', {}
        self.service.tick()
        self.assertTrue(self.service.state['auth'])

    def test_clearing_a_list_that_is_gone_does_not_hold_up_the_ticks_after_it(self):
        self.google.add('t1', 'Water the plants')
        self.sign_in()
        self.attach()
        self.service.tick()
        with patch.object(self.service.tasks, 'clear', side_effect=LookupError('gone')):
            self.service.tick({'do': 'clear', 'n': 1})
        self.service.tick({'do': 'done', 'id': todo_service.handle('t1'), 'n': 2})
        self.assertEqual(self.google.tasks['t1']['status'], 'completed')
        self.assertEqual(self.sent()['ack'], 2)

    def test_a_tick_is_acknowledged_only_with_a_list_that_shows_it(self):
        self.google.add('t1', 'Water the plants')
        self.sign_in()
        self.attach()
        self.service.tick()
        self.google.reads_fail = True  # the tick reaches Google, the read after it does not
        self.service.tick({'do': 'done', 'id': todo_service.handle('t1'), 'n': 1})
        self.assertEqual(self.google.tasks['t1']['status'], 'completed')
        self.assertEqual(self.sent()['ack'], 0)  # an ack with the old list would undo the tick on the panel
        self.google.reads_fail = False
        self.now += todo_service.RETRY_SECONDS
        self.service.tick()
        self.assertEqual(self.sent()['ack'], 1)
        self.assertEqual(self.sent()['items'][0].get('x'), 1)

    def test_ticks_saved_while_the_pc_was_off_take_one_read(self):
        for i in range(10):
            self.google.add(f't{i}', f'Task {i}')
        self.sign_in()
        self.attach()
        self.service.tick()
        reads = sum(call == ('GET', google_tasks.API + '/lists/%40default/tasks') for call in self.google.calls)
        for i in range(10):
            self.service.act({'type': 'todo', 'do': 'done', 'id': todo_service.handle(f't{i}'), 'n': i + 1})
        self.service.tick(self.service.jobs.get_nowait())
        self.assertEqual(sum(call == ('GET', google_tasks.API + '/lists/%40default/tasks') for call in self.google.calls), reads + 1)
        self.assertEqual(self.sent()['ack'], 10)

    def test_every_read_sends_the_list_again(self):
        self.google.add('t1', 'Water the plants')
        self.sign_in()
        self.attach()
        self.service.tick()
        count = len(self.lines)
        self.now += todo_service.POLL_SECONDS
        self.service.tick()
        self.assertEqual(len(self.lines), count + 1)  # a piece the panel lost is not lost for good

    def test_a_withdrawn_sign_in_asks_for_a_new_one(self):
        self.google.add('t1', 'Water the plants')
        self.sign_in()
        self.attach()
        self.google.revoked = True
        self.service.tick()
        sent = self.sent()
        self.assertEqual(sent.get('keep'), 1)
        self.assertEqual(sent.get('auth'), 1)
        self.assertTrue(self.service.status()['auth'])

    def test_sign_out_withdraws_the_token_at_google(self):
        self.sign_in()
        self.service.sign_out()
        self.assertTrue(self.google.revoked)
        self.assertFalse(self.service.signed_in())
        self.assertEqual(self.service.client_id(), CLIENT)  # the client stays for the next sign-in

    def test_sign_out_reads_and_removes_one_token_under_lock_then_revokes_outside(self):
        self.sign_in()
        settings = self.service.settings

        def read_locked():
            self.assertTrue(self.service.login_lock.locked())
            return settings()

        def revoke(token, fetch):
            self.assertFalse(self.service.login_lock.locked())
            self.assertEqual(token, 'refresh-1')
            self.assertNotIn('token', settings())

        with patch.object(self.service, 'settings', side_effect=read_locked) as read, \
                patch.object(google_tasks, 'revoke', side_effect=revoke) as revoked:
            self.service.sign_out()
        read.assert_called_once()
        revoked.assert_called_once()

    def test_bad_ticks_from_the_panel_are_dropped(self):
        for message in ({'do': 'done', 'id': 'short', 'n': 1}, {'do': 'delete', 'id': '12345678', 'n': 1},
                        {'do': 'done', 'id': '12345678', 'n': 0}, {'do': 'done', 'id': '12345678', 'n': '1'}):
            self.service.act(message)
        self.assertTrue(self.service.jobs.empty())


class ListTest(unittest.TestCase):
    def test_open_tasks_first_then_the_latest_done_and_subtasks_under_their_parent(self):
        tasks = [{'id': 'a', 'title': 'Old done', 'status': 'completed', 'completed': '2026-12-01T00:00:00.000Z'},
                 {'id': 'b', 'title': '⭐  Star', 'status': 'needsAction'},
                 {'id': 'c', 'title': 'New done', 'status': 'completed', 'completed': '2026-12-10T00:00:00.000Z'},
                 {'id': 'd', 'title': '', 'status': 'needsAction'},
                 {'id': 'e', 'title': 'Due', 'status': 'needsAction', 'due': '2026-12-24T00:00:00.000Z'}]
        items, ids = todo_service.panel_items(tasks)
        self.assertEqual([item['t'] for item in items], ['Star', 'Due', 'New done', 'Old done'])
        self.assertEqual(items[0]['s'], 1)
        self.assertEqual(items[1]['d'], 20261224)
        self.assertEqual(ids[items[0]['id']], 'b')
        many = [{'id': str(i), 'title': f'Task {i}', 'status': 'needsAction'} for i in range(60)]
        self.assertEqual(len(todo_service.panel_items(many)[0]), todo_service.MAX_ITEMS)

    def test_a_long_list_is_cut_into_pieces_that_fit_a_panel_line(self):
        items = [{'id': f'{i:08x}', 't': 'Ünïcödé task with a long title ' * 3, 'd': 20261224} for i in range(40)]
        lines = todo_service.list_lines(items, 7, '14:32', 'a problem')
        self.assertGreater(len(lines), 1)
        pieces = [json.loads(line) for line in lines]
        self.assertTrue(all(len(f'AD_TODO {line}'.encode('utf-8')) < 1100 for line in lines))
        self.assertEqual([piece['i'] for piece in pieces], list(range(len(lines))))
        self.assertEqual([item for piece in pieces for item in piece['items']], items)
        self.assertTrue(all(piece['ack'] == 7 and piece['n'] == len(lines) for piece in pieces))

    def test_titles_in_any_script_fit_in_bytes(self):
        tasks = [{'id': str(i), 'title': '買い物リストを確認する🛒' * 10, 'status': 'needsAction'} for i in range(40)]
        items = todo_service.panel_items(tasks)[0]
        self.assertTrue(all(len(item['t'].encode('utf-8')) <= todo_service.MAX_TITLE for item in items))
        lines = todo_service.list_lines(items, 0, '14:32')
        self.assertTrue(all(len(f'AD_TODO {line}'.encode('utf-8')) < 1100 for line in lines))
        self.assertEqual(sum(len(json.loads(line)['items']) for line in lines), 40)

    def test_titles_and_days(self):
        self.assertEqual(google_tasks.important_title('! Pay  the bill'), ('Pay the bill', True))
        self.assertEqual(google_tasks.important_title('★Star'), ('Star', True))
        self.assertEqual(google_tasks.important_title('Plain'), ('Plain', False))
        self.assertEqual(google_tasks.due_day({'due': '2026-02-03T00:00:00.000Z'}), 20260203)
        self.assertEqual(google_tasks.due_day({'due': 'soon'}), 0)
        self.assertEqual(google_tasks.due_day({}), 0)


class RailTest(unittest.TestCase):
    def test_the_to_do_screen_only_on_a_panel_that_has_it(self):
        choice = {'screens': ['keys', 'todo', 'status']}
        self.assertEqual([item['k'] for item in cockpit.rail_items(choice, {})], ['keys', 'todo', 'status'])
        self.assertEqual([item['k'] for item in cockpit.rail_items(choice, {}, todo=False)], ['keys', 'status'])
        self.assertNotIn('todo', [item['k'] for item in cockpit.rail_items({}, {})])  # not on a rail nobody chose


if __name__ == '__main__':
    unittest.main()
