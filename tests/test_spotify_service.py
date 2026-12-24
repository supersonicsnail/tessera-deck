"""The Spotify screen inside the PC host (host/spotify_service.py, host/spotify_api.py), against a stand-in Spotify that
keeps the Personal tier's limits: PKCE without a secret, 50 rows a request, 10 search results, 403 for foreign lists."""
import json
import sys
import tempfile
import unittest
import urllib.parse
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'host'))
import spotify_api  # noqa: E402
import spotify_service  # noqa: E402

CLIENT = '0123456789abcdef0123456789abcdef'


def track(number, name=None):
    return {'type': 'track', 'uri': f'spotify:track:{number}', 'name': name or f'Song {number}', 'duration_ms': 185_000,
            'artists': [{'name': 'Band'}, {'name': 'Guest'}]}


class FakeSpotify:
    def __init__(self):
        self.calls, self.commands, self.saved = [], [], set()
        self.playing, self.on, self.refuse, self.token_error = track(1), True, {}, ''
        self.devices = [{'id': 'pc', 'name': 'Laptop', 'type': 'Computer', 'is_active': True, 'is_restricted': False, 'volume_percent': 40, 'supports_volume': True},
                        {'id': 'tv', 'name': 'TV', 'type': 'TV', 'is_active': False, 'is_restricted': False, 'volume_percent': 20}]

    def __call__(self, method, url, body=None, headers=None):
        parts = urllib.parse.urlsplit(url)
        query = {key: value[0] for key, value in urllib.parse.parse_qs(parts.query).items()}
        if url == spotify_api.TOKEN_URL:
            fields = {key: value[0] for key, value in urllib.parse.parse_qs(body.decode()).items()}
            assert 'client_secret' not in fields and fields['client_id'] == CLIENT
            self.calls.append(('TOKEN', fields['grant_type'], fields))
            if self.token_error:
                return 400, json.dumps({'error': self.token_error}).encode(), {}
            return 200, json.dumps({'access_token': 'access', 'refresh_token': 'refresh', 'expires_in': 3600}).encode(), {}
        assert headers['Authorization'] == 'Bearer access'
        path = parts.path.removeprefix('/v1')
        self.calls.append((method, path, query))
        if path in self.refuse:
            status, error, extra = self.refuse[path]
            return status, json.dumps({'error': {'status': status, **error}}).encode(), extra
        if method != 'GET':
            self.commands.append((method, path, query, json.loads(body) if body else None))
            if path == '/me/library':
                (self.saved.add if method == 'PUT' else self.saved.discard)(query['uris'])
            return 204, b'', {}
        return 200, json.dumps(self.get(path, query)).encode(), {}

    def get(self, path, query):
        limit, offset = int(query.get('limit', 20)), int(query.get('offset', 0))
        assert limit <= (10 if path == '/search' else 50)
        window = range(offset, offset + limit)
        if path == '/me/player':
            return {'device': self.devices[0], 'item': self.playing, 'is_playing': self.on, 'shuffle_state': False, 'progress_ms': 61_000}
        if path == '/me/library/contains':
            return [query['uris'] in self.saved]
        if path == '/me/player/devices':
            return {'devices': self.devices}
        if path == '/me/playlists':
            return {'total': 100, 'items': [{'id': f'p{i}', 'uri': f'spotify:playlist:p{i}', 'name': f'List {i}', 'owner': {'display_name': 'Me'},
                                             'items': {'total': i}} for i in window if i < 100]}
        if path == '/me/tracks':
            return {'total': 60, 'items': [{'track': track(i)} for i in window if i < 60]}
        if path == '/me/player/recently-played':
            return {'items': [{'track': track(i)} for i in (3, 3, 4)]}
        if path.startswith('/playlists/'):
            return {'total': 3, 'items': [{'item': track(11)}, {'item': None}, {'item': track(13)}]}
        if path == '/search':
            return {'tracks': {'items': [track(i, f'{query["q"]} {i}') for i in range(10)]},
                    'playlists': {'items': [None, {'id': 'x', 'uri': 'spotify:playlist:x', 'name': 'Mix', 'owner': {'display_name': 'Ann'}}]},
                    'albums': {'items': [{'id': 'a', 'uri': 'spotify:album:a', 'name': 'Album', 'artists': [{'name': 'Band'}], 'release_date': '1999-01-01'}]}}
        raise AssertionError(path)


class SpotifyServiceTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        for name, fake in (('protect', lambda text: f'S:{text}'), ('unprotect', lambda value: value[2:])):
            patcher = patch.object(spotify_service.secrets_store, name, side_effect=fake)
            patcher.start()
            self.addCleanup(patcher.stop)
        self.spotify, self.now, self.lines = FakeSpotify(), 1000.0, []
        self.service = spotify_service.SpotifyService(self.folder, log=lambda text: None, fetch=self.spotify, clock=lambda: self.now)

    def sign_in(self):
        self.service.set_client(CLIENT)
        address = self.service.begin_login('http://127.0.0.1:5000/spotify-callback')
        state = urllib.parse.parse_qs(urllib.parse.urlsplit(address).query)['state'][0]
        self.service.finish_login(f'?state={state}&code=the-code')

    def open(self):
        self.sign_in()
        self.service.attach(self.lines.append)
        self.do('view', on=True)

    def do(self, what, **fields):
        self.service.tick({'do': what, **fields})

    def last(self, name):
        found = [text for text in self.lines if text.startswith(f'AD_SPOTIFY_{name} ')]
        for text in found:
            self.assertLessEqual(len(text.encode('utf-8')), 1090)
        return json.loads(found[-1].split(' ', 1)[1])

    def tap(self, index, what='row'):
        self.do(what, i=index, rev=self.last('LIST')['rev'])

    def test_the_sign_in_uses_pkce_and_is_kept_sealed(self):
        with self.assertRaisesRegex(ValueError, '32 letters'):
            self.service.set_client('nope')
        self.service.set_client(CLIENT)
        address = self.service.begin_login('http://127.0.0.1:5000/spotify-callback')
        query = urllib.parse.parse_qs(urllib.parse.urlsplit(address).query)
        self.assertEqual(query['code_challenge_method'], ['S256'])
        self.assertNotIn('streaming', query['scope'][0])
        with self.assertRaises(spotify_api.SpotifyAuthError):
            self.service.finish_login('?state=ö&code=x')
        self.service.finish_login(f'?state={query["state"][0]}&code=the-code')
        self.assertTrue(self.service.signed_in())
        self.assertEqual(json.loads(self.service.path.read_text('utf-8'))['token'], 'S:refresh')
        self.service.set_client('f' * 32)  # another app: that sign-in is not its own
        self.assertFalse(self.service.signed_in())

    def test_nothing_is_asked_while_the_screen_is_not_showing(self):
        self.sign_in()
        self.service.attach(self.lines.append)
        self.spotify.calls.clear()
        for _ in range(20):
            self.now += 5
            self.service.tick()
        self.assertEqual(self.spotify.calls, [])

    def test_playlists_by_pages_and_a_tap_that_comes_late(self):
        self.open()
        shown = self.last('LIST')
        self.assertEqual([row['t'] for row in shown['rows']], [f'List {i}' for i in range(6)])
        self.assertEqual((shown['page'], shown['pages'], shown['rows'][3]['r'], shown['rows'][0]['p']), (1, 17, '3 songs', 1))
        self.assertEqual(self.last('NOW')['t'], 'Song 1')
        old = shown['rev']
        before = len(self.spotify.calls)
        self.do('page', i=1)
        self.assertEqual(self.last('LIST')['rows'][0]['t'], 'List 6')
        self.assertEqual([call for call in self.spotify.calls[before:] if call[1] == '/me/playlists'], [], 'the block was read already')
        self.do('row', i=0, rev=old)
        self.assertEqual(self.last('LIST')['open'], 0, 'a tap on the page before opened something')
        for _ in range(7):
            self.do('page', i=1)
        self.assertEqual(self.last('LIST')['rows'][0]['t'], 'List 48')

    def test_open_a_playlist_play_from_a_song_and_go_back_to_the_same_page(self):
        self.open()
        self.do('page', i=1)
        self.tap(2)
        shown = self.last('LIST')
        self.assertEqual((shown['open'], shown['head'], [row['t'] for row in shown['rows']]), (1, 'List 8', ['Song 11', 'Not available', 'Song 13']))
        self.tap(1)
        self.assertEqual(self.spotify.commands, [], 'a song that is gone cannot be played')
        self.tap(2)
        self.assertEqual(self.spotify.commands[-1], ('PUT', '/me/player/play', {}, {'context_uri': 'spotify:playlist:p8', 'offset': {'uri': 'spotify:track:13'}}))
        self.do('all')
        self.assertEqual(self.spotify.commands[-1][3], {'context_uri': 'spotify:playlist:p8'})
        self.do('back')
        self.assertEqual((self.last('LIST')['page'], self.last('LIST')['open']), (2, 0))
        self.tap(0, 'play')
        self.assertEqual(self.spotify.commands[-1][3], {'context_uri': 'spotify:playlist:p6'})

    def test_a_list_spotify_does_not_share_can_still_be_played(self):
        self.open()
        self.spotify.refuse['/playlists/p1/items'] = (403, {'message': 'Forbidden'}, {})
        self.tap(1)
        self.assertIn('Play works', self.last('LIST')['note'])
        self.do('all')
        self.assertEqual(self.spotify.commands[-1][3], {'context_uri': 'spotify:playlist:p1'})

    def test_liked_songs_play_on_from_the_song(self):
        self.open()
        self.do('tab', i=2)
        self.tap(4)
        uris = self.spotify.commands[-1][3]['uris']
        self.assertEqual((uris[0], len(uris)), ('spotify:track:4', 44))
        self.do('tab', i=3)
        self.assertEqual([row['t'] for row in self.last('LIST')['rows']], ['Song 3', 'Song 4'], 'a song on repeat is one row')

    def test_search_waits_for_the_typing_and_mixes_the_best(self):
        self.open()
        self.do('tab', i=4)
        for text in ('d', 'da', 'daft'):
            self.do('search', q=text)
        self.assertFalse([call for call in self.spotify.calls if call[1] == '/search'])
        self.now += 0.6
        self.service.tick()
        searches = [call for call in self.spotify.calls if call[1] == '/search']
        self.assertEqual([call[2]['q'] for call in searches], ['daft'])
        rows = self.last('LIST')['rows']
        self.assertEqual([row['s'] for row in rows], ['Band, Guest'] * 3 + ['Playlist · Ann', 'Album · Band', 'Band, Guest'])

    def test_devices_and_nothing_playing(self):
        self.open()
        self.do('tab', i=5)
        self.assertEqual([(row['t'], row.get('on', 0)) for row in self.last('LIST')['rows']], [('Laptop', 1), ('TV', 0)])
        self.tap(1)
        self.assertEqual(self.spotify.commands[-1], ('PUT', '/me/player', {}, {'device_ids': ['tv'], 'play': True}))
        # No active device: the command goes to one that is ready, else the panel says what to do.
        fetch, refused = self.service.api.fetch, []

        def idle(method, url, body=None, headers=None):
            if url.endswith('/me/player/next') and not refused:
                refused.append(url)
                return 404, b'{"error":{"status":404,"reason":"NO_ACTIVE_DEVICE"}}', {}
            return fetch(method, url, body, headers)
        self.service.api.fetch = idle
        self.do('next')
        self.assertEqual(self.spotify.commands[-1][:3], ('POST', '/me/player/next', {'device_id': 'pc'}))
        refused.clear()
        self.spotify.devices = []
        self.do('next')
        self.assertEqual(self.last('NOW')['e'], 'Open Spotify on a device first')

    def test_controls_like_and_only_the_last_volume(self):
        self.open()
        self.do('toggle')
        self.assertEqual((self.spotify.commands[-1][1], self.last('NOW')['on']), ('/me/player/pause', 0))
        self.do('like')
        self.assertEqual(self.spotify.commands[-1][:3], ('PUT', '/me/library', {'uris': 'spotify:track:1'}))
        self.assertEqual(self.last('NOW')['lk'], 1)
        for level in (20, 30, 77):
            self.service.act({'do': 'volume', 'i': level})
        self.do('volume', i=10)
        self.assertEqual([command[2] for command in self.spotify.commands if command[1] == '/me/player/volume'], [{'volume_percent': '77'}])

    def test_spotify_asking_to_slow_down_is_obeyed(self):
        self.open()
        self.spotify.refuse['/me/player/next'] = (429, {'message': 'Too many'}, {'Retry-After': '30'})
        self.do('next')
        before = len(self.spotify.calls)
        for _ in range(9):
            self.now += 3
            self.do('next')
        self.assertEqual(len(self.spotify.calls), before)
        self.spotify.refuse.clear()
        self.now += 10
        self.do('next')
        self.assertEqual(self.spotify.commands[-1][1], '/me/player/next')

    def test_a_pause_is_capped_and_a_strange_one_is_not_an_error(self):
        for asked, wait in (('99999999', 900.0), ('9' * 400, 900.0), ('0', 1.0), ('\u00b2', 5.0), ('Fri, 01 Jan 2027 00:00:00 GMT', 5.0)):
            for headers in ({'Retry-After': asked}, {'retry-after': asked}):
                with self.subTest(headers), self.assertRaises(spotify_api.SpotifyError) as caught:
                    spotify_api.Spotify(CLIENT, 'refresh', fetch=lambda *_, headers=headers: (429, b'{}', headers)).call('GET', '/me/player')
                # the token request is the first one: it is slowed down like any other call
                self.assertEqual((caught.exception.status, caught.exception.wait), (429, wait))

    def test_a_sign_in_that_is_over_says_so_and_stops_asking(self):
        self.sign_in()
        self.spotify.token_error = 'invalid_grant'
        self.service.attach(self.lines.append)
        self.do('view', on=True)
        self.assertEqual((self.last('NOW')['ok'], self.service.state['auth']), (0, True))
        before = len(self.spotify.calls)
        for _ in range(10):
            self.now += 60
            self.service.tick()
        self.assertEqual(len(self.spotify.calls), before)
        self.spotify.token_error = ''
        self.sign_in()
        self.service.seen_file = None  # the editor's process wrote the file
        self.service.tick()
        self.assertEqual(self.last('NOW')['ok'], 1)

    def test_long_names_in_any_alphabet_fit_a_panel_line(self):
        self.spotify.get = lambda path, query, get=self.spotify.get: get(path, query) if path != '/me/playlists' else {
            'total': 6, 'items': [{'id': f'p{i}', 'uri': f'spotify:playlist:p{i}', 'name': '長い名前' * 30, 'owner': {'display_name': '😀' * 40}, 'items': {'total': 1}} for i in range(6)]}
        self.open()
        self.assertEqual(len(self.last('LIST')['rows']), 6)
        self.assertTrue(self.last('LIST')['rows'][0]['t'].endswith('…'))


if __name__ == '__main__':
    unittest.main()
