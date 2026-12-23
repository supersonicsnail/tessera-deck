import json
import socket
import struct
import tempfile
import threading
import time
from pathlib import Path
from unittest.mock import Mock, call, patch

from host_support import HostCase
import discord_rpc as dc
import cockpit


class VoiceTests(HostCase):
    def setUp(self):
        super().setUp()
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        self.voice = dc.Discord(self.folder)
        self.voice.settings = dict(client_id='123', secret='$(dpapi:test)', channels=['Lobby 456'], generation='abc')
        self.voice.channel = dict(id='123', name='Games', voice_states=[
            dict(user=dict(id=str(i), username='Jane'), volume=110) for i in range(1, 10)])
        self.voice.me = '1'
        self.voice.ready = True

    def test_ipc_ping_dispatch_nonce_and_error(self):
        client, server = socket.socketpair()
        self.addCleanup(client.close)
        self.addCleanup(server.close)
        rpc = dc.RPC(client, self.voice.event)
        peer = dc.RPC(server, Mock())
        peer.send(3, {'ping': 1})
        peer.send(1, dict(evt='SPEAKING_START', data={'user_id': '2'}))
        peer.send(1, dict(nonce='wrong'))
        peer.send(1, dict(nonce='abc', data={'mute': True}))
        peer.send(1, dict(nonce='abc', evt='ERROR'))
        with patch.object(dc.uuid, 'uuid4', return_value=Mock(hex='abc')):
            self.assertTrue(rpc.call('GET_VOICE_SETTINGS')['mute'])
            self.assertEqual(peer.read(1)['cmd'], 'GET_VOICE_SETTINGS')
            pong_hdr = bytes(peer.buffer[:8]) if len(peer.buffer) >= 8 else server.recv(8)
            self.assertEqual(struct.unpack('<II', pong_hdr)[0], 4)
            self.assertIn('2', self.voice.speakers)
            with self.assertRaises(dc.Refused):
                rpc.call('SET_VOICE_SETTINGS')
        server.close()
        with self.assertRaises(ConnectionError):
            rpc.read(.5)

    def test_fragmented_and_oversize(self):
        client, server = socket.socketpair()
        with client, server:
            rpc = dc.RPC(client, Mock())
            server.sendall(struct.pack('<II', 1, 2) + b'{')
            self.assertIsNone(rpc.read(.01))
            server.sendall(b'}')
            self.assertEqual(rpc.read(.1), {})
            server.sendall(struct.pack('<II', 1, 2**21))
            with self.assertRaises(ConnectionError):
                rpc.read(.1)

    def test_editor_and_oauth_refresh(self):
        with patch.object(dc.secrets_store, 'protect', return_value='$(dpapi:test)'):
            state = dc.setup(self.folder, dict(client_id='123', secret='secret-value', channels='Lobby 456'))
            self.assertEqual(state, dict(client_id='123', channels='Lobby 456'))
            self.assertNotIn('secret-value', self.voice.path.read_text())
            self.voice.settings = dc.load(self.voice.path)
            rpc = Mock()
            rpc.read.return_value = {'evt': 'READY'}
            rpc.call.return_value = dict(code='code', user={'id': '1'})
            with patch.object(dc, 'exchange', return_value=dict(refresh_token='private', access_token='access')) as token:
                self.voice.login(rpc)
                self.assertEqual(token.call_args.kwargs['grant_type'], 'authorization_code')
                self.assertNotIn('private', self.voice.token_path.read_text())
                with patch.object(dc.secrets_store, 'unprotect', return_value='private'):
                    self.voice.login(rpc)
                self.assertEqual(token.call_args.kwargs['grant_type'], 'refresh_token')
            self.assertEqual(sum(c.args[0] == 'AUTHORIZE' for c in rpc.call.call_args_list), 1)
            with self.assertRaises(ValueError):
                dc.setup(self.folder, dict(client_id='123', channels='bad'))
            dc.setup(self.folder, {'disconnect': True})
            self.assertFalse(self.voice.token_path.exists())

    def test_reconnect_backoff(self):
        dc.save(self.voice.path, self.voice.settings)
        self.voice.stop.wait = Mock(side_effect=[False, False, lambda: None])
        def wait(delay):
            if delay == 4:
                self.voice.stop.set()
        self.voice.stop.wait.side_effect = wait
        with patch.object(dc, 'connect', side_effect=ConnectionError):
            self.voice.run()
        self.assertEqual(self.voice.stop.wait.call_args_list, [call(1), call(2), call(4)])
        self.assertFalse(self.voice.ready)

    def test_actions_and_latest_fader_sample(self):
        rpc = Mock()
        rpc.call.return_value = {}
        for action in ('mute', 'deaf', 'join', 'leave'):
            self.voice.execute(rpc, action, '', 0)
        for level in [1, 80, 200]:
            self.voice.act(dict(do='volume', id='2', level=level))
        self.assertEqual(len(self.voice.pending), 1)
        self.voice.execute(rpc, *self.voice.pending['2'])
        self.voice.execute(rpc, 'volume', '1', 25)
        self.voice.execute(rpc, 'volume', '2', 201)
        self.assertEqual(rpc.call.call_args_list, [
            call('SET_VOICE_SETTINGS', {'mute': True}), call('SET_VOICE_SETTINGS', {'deaf': True}),
            call('SELECT_VOICE_CHANNEL', {'channel_id': '456'}), call('SELECT_VOICE_CHANNEL', {'channel_id': None}),
            call('SET_USER_VOICE_SETTINGS', {'user_id': '2', 'volume': 200})])
        self.assertEqual(self.voice.members()['2']['volume'], 200)

    def browse(self, answers, server=None):
        rpc = Mock()
        rpc.call.side_effect = answers
        results = []

        def ask():
            try:
                results.append(self.voice.browse(server))
            except ValueError as error:
                results.append(str(error))
        asking = threading.Thread(target=ask)
        asking.start()
        while not self.voice.browsing:
            time.sleep(.001)
        try:
            self.voice.answer_browsing(rpc)
        finally:
            asking.join(5)
        return results[0], rpc

    def test_the_picker_lists_servers_and_only_voice_channels(self):
        got, _ = self.browse([{'guilds': [{'id': '2', 'name': 'zebra'}, {'id': '1', 'name': 'Apple'}, {'id': 'x', 'name': 'bad'}, None]}])
        self.assertEqual(got, {'servers': [{'id': '1', 'name': 'Apple'}, {'id': '2', 'name': 'zebra'}]})
        got, rpc = self.browse([{'channels': [{'id': '5', 'name': 'chat', 'type': 0}, {'id': '7', 'name': 'Raid', 'type': 2},
                                              {'id': '6', 'name': 'Stage', 'type': 13}]}], '2')
        self.assertEqual(got, {'channels': [{'id': '7', 'name': 'Raid'}, {'id': '6', 'name': 'Stage'}]})
        rpc.call.assert_called_once_with('GET_CHANNELS', {'guild_id': '2'})

    def test_the_picker_says_why_it_has_no_list(self):
        self.assertIn('did not give', self.browse([dc.Refused('GET_GUILDS')])[0])
        self.voice.ready = False
        with self.assertRaisesRegex(ValueError, 'not connected'):
            self.voice.browse()

    def test_a_lost_connection_lets_the_picker_go(self):
        with self.assertRaises(ConnectionError):
            self.browse([ConnectionError()])
        self.assertFalse(self.voice.browsing)

    def test_channel_handoff(self):
        rpc = Mock()
        rpc.call.return_value = {'id': '456'}
        self.voice.event(dict(evt='VOICE_CHANNEL_SELECT'))
        self.assertTrue(self.voice.dirty)
        self.voice.refresh(rpc)
        for event in dc.EVENTS:
            rpc.call.assert_any_call('UNSUBSCRIBE', {'channel_id': '123'}, event)
            rpc.call.assert_any_call('SUBSCRIBE', {'channel_id': '456'}, event)

    def test_speaking_paging_and_payload_limit(self):
        self.voice.event(dict(evt='SPEAKING_START', data={'user_id': '2'}))
        self.voice.publish()
        users = json.loads(self.voice.payload)['users']
        self.assertEqual(len(users), 6)
        self.assertTrue(users[0]['speaking'])
        self.voice.event(dict(evt='SPEAKING_STOP', data={'user_id': '2'}))
        self.voice.execute(Mock(), 'next', '', 0)
        self.voice.publish()
        self.assertEqual(len(json.loads(self.voice.payload)['users']), 2)
        self.voice.settings['channels'] = ['界'*22+' 123']*3
        self.voice.channel = dict(name='界'*40, voice_states=[
            dict(user=dict(id=str(10**19+i), username='x'*80), volume=200) for i in range(6)])
        self.voice.publish()
        self.assertLessEqual(len(self.voice.payload), cockpit.MAX_LINE)

    def test_panel_capability_and_dedup(self):
        host = self.daemon()
        host.config['panel'] = {'screens': ['keys', 'discord']}
        # Without cockpit protocol, AD_DISCORD is gated off.
        host.device_info = {'protocol': 3, 'discordMax': 6}
        host.cockpit_at = 10
        host.cockpit_tick(10)
        host.panel.send_line.assert_not_called()

        host.device_info = {'protocol': cockpit.PROTOCOL, 'discordMax': 6}
        host.cockpit_tick(10)
        host.cockpit_tick(10)
        host.panel.send_line.assert_called_once_with('AD_DISCORD ' + host.discord.payload)
        # Hidden view throttles subsequent changes to 5 s; visible Discord view updates after 100 ms.
        host.discord.payload = '{"title":"New","users":[]}'
        host.panel_view = 0
        host.cockpit_tick(10.5)
        self.assertEqual(host.panel.send_line.call_count, 1)
        host.panel_view = 5
        host.cockpit_tick(10.5)
        self.assertEqual(host.panel.send_line.call_count, 2)
        self.assertEqual(cockpit.rail_items(host.config['panel'], {}, discord=False), [{'k': 'keys'}])

    def test_hardening_edges(self):
        # Missing user_id in speaking events does not crash.
        self.voice.event(dict(evt='SPEAKING_START', data={}))
        self.voice.event(dict(evt='SPEAKING_STOP', data={}))
        self.assertEqual(self.voice.speakers, set())
        # setup() accepts channels=None cleanly.
        with patch.object(dc.secrets_store, 'protect', return_value='$(dpapi:test)'):
            state = dc.setup(self.folder, dict(client_id='123', secret='sec', channels=None))
            self.assertEqual(state, dict(client_id='123', channels=''))
        # Stable member ordering by nick/username then id.
        self.voice.channel = dict(id='1', name='Voice', voice_states=[
            dict(user=dict(id='9', username='Zoe'), volume=100),
            dict(user=dict(id='4', username='amy'), nick='Amy', volume=100),
            dict(user=dict(id='2', username='Bob'), volume=100),
        ])
        self.assertEqual(list(self.voice.members().keys()), ['4', '2', '9'])
        # stop event interrupts long AUTHORIZE wait promptly.
        client, server = socket.socketpair()
        self.addCleanup(client.close)
        self.addCleanup(server.close)
        stop = dc.threading.Event()
        rpc = dc.RPC(client, Mock(), stop=stop)
        dc.threading.Timer(0.05, stop.set).start()
        with self.assertRaises(ConnectionError):
            rpc.call('AUTHORIZE', {'client_id': '123'})
