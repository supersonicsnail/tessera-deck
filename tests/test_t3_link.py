"""The T3 screen's bridge (host/t3_link.py): T3 Code's MCP answers in, panel lines out.

The fake T3 below answers with the shapes the real T3 Code 0.1.15 gave on 2026-12-10 (a thread waiting on an
AskUserQuestion shows status 'running' in the list; only the pending-request list tells it is waiting)."""
from __future__ import annotations

import base64
import io
import json
from pathlib import Path
import subprocess
import sys
import unittest
from unittest.mock import patch
import urllib.error

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'host'))
import t3_link  # noqa: E402

NOW = 1_796_868_000.0  # 2026-12-10T02:00:00Z


def stamp(seconds_ago: float) -> str:
    from datetime import datetime, timezone
    return datetime.fromtimestamp(NOW - seconds_ago, timezone.utc).isoformat().replace('+00:00', 'Z')


def thread(tid, title, status, ago=10, project='p1', parent=None, **extra):
    return {'threadId': tid, 'projectId': project, 'title': title, 'status': status, 'updatedAt': stamp(ago),
            'parentThreadId': parent, 'archived': False, **extra}


REQUEST_ID = 'runtime-request:provider:claudeAgent:' + 'x' * 260
REQUEST = {'requestId': REQUEST_ID, 'questions': [{
    'id': 'Which port should the panel use?', 'header': 'Port', 'question': 'Which port should the panel use?',
    'options': [{'label': '5000', 'description': 'default port'}, {'label': '5001', 'description': 'spare port'}],
    'multiSelect': False}]}


class FakeT3:
    def __init__(self, threads, pending=None, texts=None, settled_pages=None):
        self.threads, self.pending, self.texts = threads, pending or {}, texts or {}
        self.settled_pages = settled_pages or {}
        self.calls = []

    def call(self, tool, arguments):
        self.calls.append((tool, arguments))
        if tool == 't3_project_list':
            return {'projects': [{'id': 'p1', 'title': 'tessera-deck mods'}, {'id': 'p2', 'title': 'Background Setup'}],
                    'nextCursor': None}
        if tool == 't3_thread_list':
            if arguments.get('settled'):
                cursor = arguments.get('cursor', 0)
                return self.settled_pages.get(cursor, {'threads': [], 'nextCursor': None})
            wanted = arguments.get('statuses')
            return {'threads': [t for t in self.threads if not wanted or t['status'] in wanted]}
        if tool == 't3_pending_request':
            tid = arguments['threadId']
            if arguments['action'] == 'list':
                return {'requestIds': [self.pending[tid]['requestId']] if tid in self.pending else []}
            if arguments['action'] == 'read':
                return self.pending[tid]
            self.pending.pop(tid, None)
            return {'sequence': 1}
        if tool == 't3_thread_read':
            text = self.texts.get(arguments['threadId'], '')
            return {'items': [{'position': 3, 'type': 'assistant_message', 'createdBy': 'agent', 'text': text}]
                    if text else []}
        return {}


def link_with(fake):
    sent = []
    link = t3_link.T3Link(fake, lambda command, line: sent.append((command, json.loads(line))), clock=lambda: NOW)
    return link, sent


class LanesTest(unittest.TestCase):
    def test_waiting_first_then_working_then_recent_and_old_or_child_threads_left_out(self):
        fake = FakeT3([thread('a', 'Old finished', 'completed', ago=5 * 3600),
                       thread('b', 'Recent finished', 'completed', ago=600),
                       thread('c', 'Working', 'running', ago=30),
                       thread('d', 'Asks a question', 'running', ago=60),
                       thread('e', 'Judge', 'running', parent='c'),
                       thread('f', 'Failed lately', 'failed', ago=120, project='p2')],
                      pending={'d': REQUEST}, texts={'c': '**Running the host tests**\nmore', 'd': 'Which port?'})
        link, sent = link_with(fake)
        link.tick()
        command, payload = sent[-1]
        self.assertEqual(command, 'AD_T3')
        lanes = payload['t3']
        self.assertEqual([lane['n'] for lane in lanes], ['Asks a question', 'Working', 'Failed lately', 'Recent finished'])
        self.assertEqual([lane['s'] for lane in lanes], ['w', 'r', 'f', 'd'])
        self.assertEqual(lanes[1]['x'], 'Running the host tests')
        self.assertEqual(lanes[2]['p'], 'Background Setup')
        self.assertTrue(all(len(lane['id']) == 8 for lane in lanes))

    def test_settled_and_snoozed_threads_are_left_out_but_a_settled_one_still_working_stays(self):
        fake = FakeT3([thread('a', 'Settled done', 'completed', settled=True),
                       thread('b', 'Snoozed', 'completed', snoozed=True),
                       thread('c', 'Settled, still working', 'running', settled=True),
                       thread('d', 'Plain done', 'completed')])
        link, sent = link_with(fake)
        link.tick()
        self.assertEqual([lane['n'] for lane in sent[-1][1]['t3']], ['Settled, still working', 'Plain done'])

    def test_at_most_six_lanes_and_every_line_fits_the_panel(self):
        fake = FakeT3([thread(f't{i}', 'é' * 200, 'running', ago=i) for i in range(10)],
                      texts={f't{i}': '中' * 500 for i in range(10)})
        link, sent = link_with(fake)
        link.tick()
        line = json.dumps(sent[-1][1], separators=(',', ':'))
        self.assertEqual(len(sent[-1][1]['t3']), t3_link.MAX_LANES)
        self.assertLessEqual(len(line), t3_link.MAX_LINE)

    def test_nothing_is_sent_again_when_nothing_changed(self):
        fake = FakeT3([thread('c', 'Working', 'running')], texts={'c': 'Busy'})
        clock = [NOW]
        link = t3_link.T3Link(fake, lambda *a: sent.append(a), clock=lambda: clock[0])
        sent = []
        link.tick()
        reads = sum(1 for tool, _ in fake.calls if tool == 't3_thread_read')
        clock[0] += t3_link.LIST_EVERY
        link.tick()
        self.assertEqual(len(sent), 1)
        self.assertEqual(sum(1 for tool, _ in fake.calls if tool == 't3_thread_read'), reads)  # updatedAt unchanged

    def test_list_polls_are_spaced(self):
        fake = FakeT3([])
        link, _ = link_with(fake)
        link.tick()
        link.tick()
        self.assertEqual(sum(1 for tool, _ in fake.calls if tool == 't3_thread_list'), 2)  # one poll: working + recent

    def test_an_expired_sign_in_is_shown_once(self):
        class Refusing:
            def call(self, tool, arguments):
                raise t3_link.T3AuthError('T3 Code needs Tessera approved again')
        clock = [NOW]
        sent = []
        link = t3_link.T3Link(Refusing(), lambda c, line: sent.append(json.loads(line)), clock=lambda: clock[0])
        link.tick()
        clock[0] += 10
        link.tick()
        self.assertEqual(sent, [{'t3': [], 'e': 'T3 Code needs Tessera approved again', 'auth': 1}])


class DetailTest(unittest.TestCase):
    def setUp(self):
        self.fake = FakeT3([thread('d', 'Asks a question', 'running')], pending={'d': dict(REQUEST)},
                           texts={'d': 'Line one\n' + 'word ' * 600})
        self.link, self.sent = link_with(self.fake)
        self.link.tick()
        self.tag = t3_link.handle('d')

    def test_open_sends_the_question_options_no_replies_and_text_in_pieces(self):
        self.assertEqual(self.link.act({'do': 'open', 'id': self.tag}), '')
        detail = next(p for c, p in self.sent if c == 'AD_T3_DETAIL')
        self.assertEqual(detail['q'], [{'h': 'Port', 't': 'Which port should the panel use?', 'o': ['5000', '5001']}])
        self.assertEqual(detail['r'], [])  # no canned replies; only T3's own suggestion, when it has one
        self.assertNotIn(REQUEST_ID, json.dumps(detail))  # the panel never holds T3's long ids
        pieces = [p for c, p in self.sent if c == 'AD_T3_TEXT']
        self.assertGreater(len(pieces), 1)
        self.assertEqual({p['n'] for p in pieces}, {len(pieces)})
        self.assertEqual(''.join(p['t'] for p in pieces), ('Line one\n' + 'word ' * 600).strip())

    def open_key(self):
        self.assertEqual(self.link.act({'do': 'open', 'id': self.tag}), '')
        return [p['k'] for c, p in self.sent if c == 'AD_T3_DETAIL'][-1]

    def test_stale_tap_cannot_answer_a_replacement_question(self):
        old = self.open_key()
        self.fake.pending['d'] = dict(REQUEST, requestId='new')
        for key in (old, None):
            self.assertIn('changed', self.link.act({'do': 'answer', 'id': self.tag, 'k': key, 'a': [1]}))
        self.assertFalse(any(args.get('action') == 'respond' for _, args in self.fake.calls))
        self.link._poll(NOW + 5)
        new = [p['k'] for c, p in self.sent if c == 'AD_T3_DETAIL'][-1]
        self.assertNotEqual(old, new)
        self.assertEqual(self.link.act({'do': 'answer', 'id': self.tag, 'k': new, 'a': [1]}), '')
        self.assertEqual(self.fake.calls[-1][1]['requestId'], 'new')

    def test_failed_reads_retry_without_a_thread_update(self):
        call = self.fake.call

        def fail_read(tool, args):
            if tool == 't3_thread_read':
                raise t3_link.T3Error('offline')
            return call(tool, args)

        self.link.read_at.clear()
        self.fake.call = fail_read
        self.link.listed_at = 0
        self.link.tick()
        self.assertEqual(self.link.problem, 'offline')
        self.assertNotIn('d', self.link.read_at)
        self.fake.call = call
        self.link.listed_at = 0
        self.link.tick()
        self.assertEqual(self.link.read_at['d'], self.fake.threads[0]['updatedAt'])
        self.fake.call = fail_read
        self.assertEqual(self.link.act({'do': 'open', 'id': self.tag}), 'offline')
        self.assertIsNone(self.link.opened_key)
        self.fake.call = call
        self.link.listed_at = 0
        self.link.tick()
        self.assertTrue(any(c == 'AD_T3_TEXT' for c, _ in self.sent))

    def test_answer_looks_the_question_up_again_and_answers_by_label(self):
        self.assertEqual(self.link.act({'do': 'answer', 'id': self.tag, 'k': self.open_key(), 'a': [1]}), '')
        tool, arguments = self.fake.calls[-1]
        self.assertEqual(tool, 't3_pending_request')
        self.assertEqual(arguments['action'], 'respond')
        self.assertEqual(arguments['requestId'], REQUEST_ID)
        self.assertEqual(arguments['answers'], {'Which port should the panel use?': '5001'})

    def test_a_second_tap_after_the_answer_does_nothing(self):
        self.link.act({'do': 'answer', 'id': self.tag, 'k': self.open_key(), 'a': [0]})
        self.assertEqual(self.link.act({'do': 'answer', 'id': self.tag, 'a': [0]}), 'The question was already answered')

    def test_a_bad_pick_is_refused(self):
        self.assertEqual(self.link.act({'do': 'answer', 'id': self.tag, 'k': self.open_key(), 'a': [7]}), 'no option picked for question 1')
        self.assertIn('d', self.fake.pending)

    def test_reply_stop_and_unknown_thread(self):
        self.assertEqual(self.link.act({'do': 'reply', 'id': self.tag, 'r': 0}), 'Nothing to send')  # nothing offered
        self.assertEqual(self.link.act({'do': 'reply', 'id': self.tag, 't': 'Carry on'}), '')
        self.assertEqual(self.fake.calls[-1], ('t3_thread_send', {'threadId': 'd', 'message': 'Carry on', 'mode': 'auto'}))
        self.assertEqual(self.link.act({'do': 'stop', 'id': self.tag}), '')
        self.assertEqual(self.fake.calls[-1][0], 't3_thread_interrupt')
        self.assertEqual(self.link.act({'do': 'stop', 'id': 'ffffffff'}), 'That thread is gone')

    def test_a_host_that_just_started_finds_the_thread_the_panel_has_open(self):
        link, sent = link_with(self.fake)  # never ticked: it has not listed the threads yet
        self.assertEqual(link.act({'do': 'open', 'id': self.tag}), '')
        self.assertTrue(any(c == 'AD_T3_DETAIL' for c, _ in sent))

    def test_a_long_non_ascii_question_still_fits_a_panel_line(self):
        wide = 'ü😀' * 200
        request = {'requestId': 'r', 'questions': [
            {'header': wide, 'question': wide, 'options': [{'label': wide}] * 4, 'multiSelect': True}] * 3}
        line = t3_link.detail_payload(dict(thread('d', wide, 'running'), _state='waiting'), {'p1': wide}, request)
        self.assertLessEqual(len(line), t3_link.MAX_LINE)
        self.assertEqual(len(json.loads(line)['q']), 3)

    def test_settle_and_snooze_go_to_t3(self):
        self.assertEqual(self.link.act({'do': 'settle', 'id': self.tag}), '')
        self.assertEqual(self.fake.calls[-1], ('t3_thread_organize', {'threadId': 'd', 'action': 'settle'}))
        self.assertEqual(self.link.act({'do': 'snooze', 'id': self.tag, 'for': '3h'}), '')
        tool, arguments = self.fake.calls[-1]
        self.assertEqual((tool, arguments['action']), ('t3_thread_organize', 'snooze'))
        self.assertEqual(arguments['snoozedUntil'], t3_link.snooze_until('3h', NOW))
        self.assertEqual(self.link.act({'do': 'snooze', 'id': self.tag, 'for': 'forever'}), 'Unknown snooze time')

    def test_snooze_times(self):
        from datetime import datetime
        self.assertEqual(datetime.fromisoformat(t3_link.snooze_until('1h', NOW).replace('Z', '+00:00')).timestamp(), NOW + 3600)
        morning = datetime.fromisoformat(t3_link.snooze_until('morning', NOW).replace('Z', '+00:00')).astimezone()
        self.assertEqual((morning.hour, morning.minute), (t3_link.MORNING_HOUR, 0))
        self.assertTrue(0 < morning.timestamp() - NOW <= 24 * 3600)
        self.assertIsNone(t3_link.snooze_until('', NOW))

    def test_the_suggestion_is_offered_after_a_turn_and_sent_in_full(self):
        fake = FakeT3([thread('s', 'Finished', 'completed')], texts={'s': 'All done.'})
        link, sent = link_with(fake)
        link.tick()
        full = 'Now open a pull request for this and run the Windows checks ' * 2
        from unittest.mock import Mock
        link.feed = Mock()
        link.feed.watch.return_value = full
        link.act({'do': 'open', 'id': t3_link.handle('s')})
        detail = [p for c, p in sent if c == 'AD_T3_DETAIL'][-1]
        self.assertEqual(len(detail['r']), 1)
        self.assertTrue(full.startswith(detail['r'][0].rstrip('…')))
        tap = {'do': 'reply', 'id': t3_link.handle('s'), 'r': 0, 'k': detail['k']}
        link.feed.watch.return_value = 'A different suggestion'
        self.assertIn('changed', link.act(tap))
        link.feed.watch.return_value = full
        self.assertEqual(link.act(tap), '')
        self.assertEqual(fake.calls[-1][1]['message'], full.strip())

    def test_live_suggestion_stream_updates_and_clears_the_open_thread(self):
        from websockets.sync.server import serve
        import threading
        import time

        received = []
        clear = threading.Event()

        def server(ws):
            received.extend([ws.request.path, ws.request.headers['Authorization'], json.loads(ws.recv())])
            for value in ({'runId': 'run', 'text': 'Check the results'}, None):
                ws.send(json.dumps({'_tag': 'Chunk', 'requestId': '1', 'values': [value]}))
                received.append(json.loads(ws.recv()))
                clear.wait(5)
            ws.wait_closed()

        with serve(server, '127.0.0.1', 0) as listener:
            threading.Thread(target=listener.serve_forever, daemon=True).start()
            self.addCleanup(listener.shutdown)
            link, sent = link_with(FakeT3([thread('s', 'Finished', 'completed')]))
            link.feed = t3_link.PromptFeed(f'http://127.0.0.1:{listener.socket.getsockname()[1]}', 'app-session')
            self.addCleanup(link.close)
            link.tick()
            link.act({'do': 'open', 'id': t3_link.handle('s')})
            for expected in (['Check the results'], []):
                deadline = time.monotonic() + 5
                while time.monotonic() < deadline:
                    link._poll(NOW)
                    replies = [p['r'] for c, p in sent if c == 'AD_T3_DETAIL'][-1]
                    if replies == expected:
                        break
                    time.sleep(0.02)
                self.assertEqual(replies, expected)
                clear.set()
            self.assertEqual(received[:2], ['/ws?orchestrationProtocol=2', 'Bearer app-session'])
            self.assertEqual(received[2]['tag'], 'orchestration.subscribePromptSuggestion')
            self.assertEqual(received[2]['payload'], {'threadId': 's'})
            self.assertEqual(received[3], {'_tag': 'Ack', 'requestId': '1'})
            active = link.feed.stop
            link.act({'do': 'close'})
            self.assertTrue(active.is_set())

    def test_start_uses_the_project_defaults(self):
        self.assertEqual(self.link.start('p1', 'Fix the clock date size'), '')
        tool, arguments = self.fake.calls[-1]
        self.assertEqual(tool, 't3_thread_launch')
        self.assertEqual(arguments['projectId'], 'p1')
        self.assertNotIn('modelSelection', arguments)


class AnswersTest(unittest.TestCase):
    def test_multi_select_gives_a_list(self):
        request = {'questions': [{'id': 'q', 'options': [{'label': 'A'}, {'label': 'B'}, {'label': 'C'}], 'multiSelect': True}]}
        self.assertEqual(t3_link.answers_for(request, [[0, 2]]), {'q': ['A', 'C']})

    def test_booleans_are_not_option_numbers(self):
        with self.assertRaises(ValueError):
            t3_link.answers_for(REQUEST, [True])


class TextTest(unittest.TestCase):
    def test_a_huge_message_is_capped_and_every_piece_fits(self):
        lines = t3_link.text_payloads('d', '"é\\' * 5000)
        self.assertTrue(all(len(line) <= t3_link.MAX_LINE for line in lines))
        text = ''.join(json.loads(line)['t'] for line in lines)
        self.assertTrue(text.endswith('the rest is in T3 Code'))

    def test_a_message_of_emoji_stays_within_the_pieces_the_panel_takes(self):
        lines = t3_link.text_payloads('d', '\U0001F680' * 6000)
        self.assertTrue(all(len(line) <= t3_link.MAX_LINE for line in lines))
        pieces = [json.loads(line) for line in lines]
        self.assertEqual(len(pieces), t3_link.TEXT_PIECES)
        self.assertEqual({piece['n'] for piece in pieces}, {t3_link.TEXT_PIECES})
        self.assertTrue(pieces[-1]['t'].endswith('the rest is in T3 Code'))

    def test_a_question_without_options_is_left_out_so_the_thread_still_opens(self):
        waiting = dict(thread('a', 'Port', 'running'), _state='waiting')
        free = {'requestId': 'r', 'questions': [*REQUEST['questions'], {'header': 'Name', 'question': 'Which name?', 'options': []}]}
        payload = json.loads(t3_link.detail_payload(waiting, {}, free))
        self.assertNotIn('q', payload)
        self.assertNotIn('k', payload)
        self.assertIn('q', json.loads(t3_link.detail_payload(waiting, {}, REQUEST)))

    def test_an_empty_message_still_tells_the_panel(self):
        self.assertEqual([json.loads(line) for line in t3_link.text_payloads('d', '')],
                         [{'id': t3_link.handle('d'), 'i': 0, 'n': 1, 't': ''}])


class HistoryAndTilesTest(unittest.TestCase):
    def test_a_history_page_of_emoji_fits_the_line_with_its_page_fields(self):
        rows = [thread(f's{i}', '\U0001F680' * 80, 'completed', settled=True) for i in range(t3_link.MAX_LANES)]
        link, sent = link_with(FakeT3([], settled_pages={0: {'threads': rows, 'nextCursor': 6}}))
        link.projects = {'p1': '\U0001F680' * 40}
        link.act({'do': 'settled', 'id': ''})
        cmd, payload = sent[-1]
        self.assertEqual((cmd, len(payload['t3']), payload['history'], payload['more']), ('AD_T3', 6, True, True))
        self.assertLessEqual(len(json.dumps(payload, separators=(',', ':'))), t3_link.MAX_LINE)

    def test_settled_history_paging_and_restore(self):
        page0 = [thread('s1', 'Old fix', 'completed', settled=True),
                 thread('s2', 'Older fix', 'completed', settled=True)]
        page1 = [thread('s3', 'Ancient fix', 'completed', settled=True)]
        fake = FakeT3([], settled_pages={0: {'threads': list(page0), 'nextCursor': 2},
                                         2: {'threads': list(page1), 'nextCursor': None}})
        link, sent = link_with(fake)

        self.assertEqual(link.act({'do': 'settled', 'id': ''}), '')
        cmd, payload = sent[-1]
        self.assertEqual(cmd, 'AD_T3')
        self.assertTrue(payload['history'])
        self.assertFalse(payload['prev'])
        self.assertTrue(payload['more'])
        self.assertEqual([lane['n'] for lane in payload['t3']], ['Old fix', 'Older fix'])

        self.assertEqual(link.act({'do': 'older', 'id': ''}), '')
        _, payload = sent[-1]
        self.assertTrue(payload['history'])
        self.assertTrue(payload['prev'])
        self.assertFalse(payload['more'])
        self.assertEqual([lane['n'] for lane in payload['t3']], ['Ancient fix'])

        self.assertEqual(link.act({'do': 'newer', 'id': ''}), '')
        _, payload = sent[-1]
        self.assertFalse(payload['prev'])
        self.assertTrue(payload['more'])

        self.assertEqual(link.act({'do': 'restore', 'id': 'deadbeef'}), 'Refresh settled threads')
        fake.settled_pages[0]['threads'] = [page0[1]]
        self.assertEqual(link.act({'do': 'restore', 'id': t3_link.handle('s1')}), '')
        self.assertIn(('t3_thread_organize', {'threadId': 's1', 'action': 'unsettle'}), fake.calls)
        self.assertEqual([lane['n'] for lane in sent[-1][1]['t3']], ['Older fix'])

    def test_image_payloads_chunks_valid_rle_and_ignores_invalid_or_failed_render(self):
        # 256 x 2 = 512 pixels -> three runs: 200 + 200 + 112
        runs = bytes([200, 0x18, 0xE3, 200, 0x18, 0xE3, 112, 0xFF, 0xFF])
        encoded = base64.b64encode(runs).decode('ascii')
        fake_proc = subprocess.CompletedProcess(['node'], 0, stdout=f'2:{encoded}'.encode('ascii'))
        with patch.object(t3_link.subprocess, 'run', return_value=fake_proc):
            lines = [json.loads(line) for line in t3_link.image_payloads('d', '# Hi', 256)]
        self.assertEqual(len(lines), 1)
        self.assertEqual(lines[0], {'id': t3_link.handle('d'), 'w': 256, 'h': 2, 'i': 0,
                                    'n': len(encoded), 'd': encoded})

        # Multi-chunk output (> 960 base64 chars)
        many_runs = bytes([1, 0x18, 0xE3]) * 512  # 512 pixels -> 1536 raw bytes -> 2048 base64 chars
        many_b64 = base64.b64encode(many_runs).decode('ascii')
        fake_proc_many = subprocess.CompletedProcess(['node'], 0, stdout=f'2:{many_b64}'.encode('ascii'))
        with patch.object(t3_link.subprocess, 'run', return_value=fake_proc_many):
            chunks = [json.loads(line) for line in t3_link.image_payloads('d', '# Hi', 256)]
        self.assertEqual(len(chunks), 3)
        self.assertTrue(all(len(c['d']) <= 960 and len(c['d']) % 4 == 0 for c in chunks))
        self.assertEqual(''.join(c['d'] for c in chunks), many_b64)

        # Bad pixel sum or failed process yields nothing
        bad_runs = base64.b64encode(bytes([10, 0, 0])).decode('ascii')
        with patch.object(t3_link.subprocess, 'run',
                          return_value=subprocess.CompletedProcess(['node'], 0, stdout=f'2:{bad_runs}'.encode('ascii'))):
            self.assertEqual(list(t3_link.image_payloads('d', '# Hi', 256)), [])
        with patch.object(t3_link.subprocess, 'run', side_effect=OSError('no node')):
            self.assertEqual(list(t3_link.image_payloads('d', '# Hi', 256)), [])
        self.assertEqual(list(t3_link.image_payloads('d', '# Hi', 100)), [])  # width out of bounds

    def test_open_with_width_emits_tiles_after_text(self):
        fake = FakeT3([thread('d', 'Rich msg', 'completed')], texts={'d': '**bold**'})
        link, sent = link_with(fake)
        link.tick()
        runs = base64.b64encode(bytes([200, 0x18, 0xE3, 200, 0x18, 0xE3, 112, 0x18, 0xE3])).decode('ascii')
        proc = subprocess.CompletedProcess(['node'], 0, stdout=f'2:{runs}'.encode('ascii'))
        with patch.object(t3_link.subprocess, 'run', return_value=proc):
            self.assertEqual(link.act({'do': 'open', 'id': t3_link.handle('d'), 'w': 256}), '')
        commands = [c for c, _ in sent]
        self.assertIn('AD_T3_TEXT', commands)
        self.assertIn('AD_T3_TILE', commands)
        self.assertLess(commands.index('AD_T3_TEXT'), commands.index('AD_T3_TILE'))


class FakeReply(io.BytesIO):
    def __init__(self, body: str, kind='application/json', session=''):
        super().__init__(body.encode())
        self.headers = {'Content-Type': kind, **({'Mcp-Session-Id': session} if session else {})}

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        return False


class McpClientTest(unittest.TestCase):
    def test_initialize_then_call_with_an_event_stream_reply(self):
        seen = []

        def opener(request, timeout):
            body = json.loads(request.data)
            seen.append((body.get('method'), request.headers.get('Mcp-session-id'), request.headers.get('Authorization')))
            if body.get('method') == 'initialize':
                return FakeReply(json.dumps({'jsonrpc': '2.0', 'id': body['id'], 'result': {}}), session='s1')
            if 'id' not in body:
                return FakeReply('', kind='text/plain')
            result = {'content': [{'type': 'text', 'text': json.dumps({'threads': []})}]}
            return FakeReply('event: message\ndata: ' + json.dumps({'jsonrpc': '2.0', 'id': body['id'], 'result': result}) + '\n\n',
                             kind='text/event-stream')

        client = t3_link.McpClient('http://t3/mcp', 'tok', opener=opener)
        self.assertEqual(client.call('t3_thread_list', {}), {'threads': []})
        self.assertEqual([m for m, *_ in seen], ['initialize', 'notifications/initialized', 'tools/call'])
        self.assertEqual(seen[-1][1:], ('s1', 'Bearer tok'))

    def test_401_is_an_auth_error_and_tool_errors_raise(self):
        def refusing(request, timeout):
            raise urllib.error.HTTPError('http://t3/mcp', 401, 'no', {}, None)
        with self.assertRaises(t3_link.T3AuthError):
            t3_link.McpClient('http://t3/mcp', 'tok', opener=refusing).call('t3_thread_list', {})

        def failing(request, timeout):
            body = json.loads(request.data)
            result = {'isError': True, 'content': [{'type': 'text', 'text': 'Thread not found'}]}
            return FakeReply(json.dumps({'jsonrpc': '2.0', 'id': body.get('id'), 'result': result}), session='s')
        with self.assertRaisesRegex(t3_link.T3Error, 'Thread not found'):
            t3_link.McpClient('http://t3/mcp', 'tok', opener=failing).call('t3_thread_read', {})

    def test_an_answer_without_end_is_refused(self):
        with patch.object(t3_link, 'MAX_ANSWER', 1000), self.assertRaisesRegex(t3_link.T3Error, 'sent more than'):
            t3_link.McpClient('http://t3/mcp', 'tok', opener=lambda request, timeout: FakeReply('x' * 2000)).call('t3_thread_list', {})

    def test_login_checks_the_state(self):
        def opener(request, timeout):
            if request.full_url.endswith('/register'):
                return FakeReply(json.dumps({'client_id': 'cid'}))
            form = dict(p.split('=', 1) for p in request.data.decode().split('&'))
            self.assertEqual(form['client_id'], 'cid')
            return FakeReply(json.dumps({'access_token': 'tok', 'expires_in': 3600}))
        url, pending = t3_link.begin_login('http://t3:3773/', 'http://127.0.0.1:9/cb', opener=opener)
        self.assertTrue(url.startswith('http://t3:3773/oauth/mcp/authorize?'))
        with self.assertRaises(t3_link.T3AuthError):
            t3_link.finish_login(pending, 'http://127.0.0.1:9/cb?code=c&state=wrong', opener=opener)
        token = t3_link.finish_login(pending, f"http://127.0.0.1:9/cb?code=c&state={pending['state']}", opener=opener)
        self.assertEqual(token['token'], 'tok')


if __name__ == '__main__':
    unittest.main()
