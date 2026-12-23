"""The panel's Spotify screen inside the PC host: what plays, the library, playlists, search and the devices, on its own
thread, so a slow Spotify never holds up a key press. Spotify is asked only while the screen shows.

Settings live next to profiles.json in spotify.local.json, readable by this user only:
  {"client_id": "<32 letters and digits>", "token": "<sealed refresh token>"}

To the panel (docs/PROTOCOL.md): AD_SPOTIFY_NOW, what plays, and AD_SPOTIFY_LIST, six rows of the open list. From the
panel: {"type":"spotify","do":...}. A list has a number, `rev`; a tap on a row names it, so a tap on a list that changed
under the finger does nothing.
"""
from __future__ import annotations

import json
import time
import urllib.parse
from pathlib import Path

import secrets_store
import spotify_api
from account_service import RETRY_SECONDS, AccountService
from spotify_api import SpotifyAuthError, SpotifyError

TABS = ('playlists', 'albums', 'liked', 'recent', 'search', 'devices')
VIEW = 6                 # the panel's number for this screen
ROWS = 6                 # DECK_SPOTIFY_ROWS in esp/main/deck_model.h
BLOCK = 48               # rows asked of Spotify at once (it allows 50): eight pages
SEARCH_LIMIT = 10        # the most Spotify's Personal tier gives for a type
KEEP_SECONDS = 120       # a list read this recently is shown again without asking
POLL_SECONDS = 3.0       # what plays, while the screen shows
SETTLE_SECONDS = 0.7     # Spotify's answer lags behind its own commands
TYPING_SECONDS = 0.5     # a search waits for a pause in the typing
MAX_LINE = 1050
MAX_QUERY = 60


def clip(text, size: int) -> str:
    """At most `size` UTF-8 bytes on one line, whole characters."""
    text = ' '.join(str(text or '').split())
    raw = text.encode('utf-8')
    return text if len(raw) <= size else raw[:size - 3].decode('utf-8', 'ignore').rstrip() + '…'


def line(payload: dict) -> str:
    return json.dumps(payload, ensure_ascii=False, separators=(',', ':'))


def clock(ms) -> str:
    seconds = int(ms or 0) // 1000
    return f'{seconds // 3600}:{seconds // 60 % 60:02d}:{seconds % 60:02d}' if seconds >= 3600 else f'{seconds // 60}:{seconds % 60:02d}'


def names(artists) -> str:
    return ', '.join(str(artist.get('name') or '') for artist in artists or [] if isinstance(artist, dict))


def track_row(track) -> dict | None:
    if not isinstance(track, dict) or not track.get('uri'):
        return None  # no longer on Spotify, or a local file without an address
    who = names(track.get('artists')) or (track.get('show') or {}).get('name') or ''
    return {'t': track.get('name') or 'No title', 's': who, 'r': clock(track.get('duration_ms')), 'kind': 'track', 'uri': track['uri']}


def playlist_row(item) -> dict | None:
    if not isinstance(item, dict) or not item.get('id'):
        return None
    held = item.get('items') if isinstance(item.get('items'), dict) else item.get('tracks')
    total = (held or {}).get('total')
    return {'t': item.get('name') or 'No name', 's': (item.get('owner') or {}).get('display_name') or '',
            'r': f'{total} songs' if type(total) is int else '', 'kind': 'playlist', 'uri': item.get('uri') or '', 'id': item['id']}


def album_row(item) -> dict | None:
    if not isinstance(item, dict) or not item.get('id'):
        return None
    return {'t': item.get('name') or 'No name', 's': names(item.get('artists')), 'r': str(item.get('release_date') or '')[:4],
            'kind': 'album', 'uri': item.get('uri') or '', 'id': item['id']}


class SpotifyService(AccountService):
    NAME, FILE_NAME, TICK_SECONDS = 'Spotify', 'spotify.local.json', 0.1

    def __init__(self, folder: Path, log=print, fetch=spotify_api.http_fetch, clock=time.monotonic):
        super().__init__(folder, log, fetch, clock)
        self.api: spotify_api.Spotify | None = None
        self.shown = False                  # the panel shows this screen
        self.tab, self.opened, self.page = 'playlists', None, 0
        self.query, self.search_at = '', None
        self.lists: dict = {}               # name -> {'rows', 'total', 'at', 'blocks'}
        self.now: dict = {}                 # what the panel shows of the playback
        self.track, self.liked, self.liked_for = None, None, ''
        self.device = {}
        self.wait_until = 0.0               # nothing is read before this: Spotify is away, or asked for a pause
        self.slow_until = 0.0               # Spotify asked for a pause: no commands either
        self.note, self.note_until = '', 0.0
        self.sent_now = self.sent_list = None
        self.rev, self.shown_rows = 0, []
        self.state = {'problem': '', 'auth': False}

    # --- setup, from the editor's process ------------------------------------------------------------------------------

    def set_client(self, client_id: str) -> None:
        client_id = spotify_api.clean_client(client_id)
        with self.login_lock:
            self.pending_login = None
            data = self.settings()
            if data.get('client_id') != client_id:  # a sign-in belongs to the app it was made with
                self._forget(data.get('token'))
                data = {}
            self._save({**data, 'client_id': client_id})

    def begin_login(self, redirect_uri: str) -> str:
        client_id = self.client_id()
        if not client_id:
            raise ValueError('Add your Spotify Client ID first')
        address, pending = spotify_api.begin_login(client_id, redirect_uri)
        with self.login_lock:
            self.pending_login = dict(pending, started=time.time())
        return address

    def finish_login(self, query: str) -> None:
        if not self.login_waiting():
            raise SpotifyAuthError('The sign-in took too long or was cancelled: start it again')
        with self.login_lock:
            pending = self.pending_login
        token = spotify_api.finish_login(pending, self.client_id(), query, self.fetch)  # no lock over the network
        self._keep_token(token, lambda: self.pending_login is pending)
        self.log('Spotify: signed in')

    def _keep_token(self, token: str, allowed=lambda: True) -> None:
        try:
            sealed = secrets_store.protect(token)
        except OSError as error:
            raise SpotifyError(f'The sign-in could not be stored safely: {error}') from None
        with self.login_lock:
            if not allowed():
                self._forget(sealed)
                raise SpotifyAuthError('The sign-in was cancelled: start it again')
            self.pending_login = None
            data = self.settings()
            self._forget(data.get('token'))
            self._save({**data, 'token': sealed})

    def sign_out(self) -> None:
        with self.login_lock:
            self.pending_login = None
            data = self.settings()
            self._forget(data.pop('token', None))
            self._save(data)

    def status(self) -> dict:
        return {'client_id': self.client_id(), 'signed_in': self.signed_in(), **self.state}

    # --- the panel, on the reader's thread --------------------------------------------------------------------------

    def act(self, message: dict) -> None:
        try:
            self.jobs.put_nowait(dict(message))
        except Exception:  # noqa: BLE001 - queue.Full: a hundred taps wait already
            pass

    def view(self, number) -> None:
        """The panel opened a screen."""
        self.act({'do': 'view', 'on': number == VIEW})

    # --- the thread ----------------------------------------------------------------------------------------------------

    def tick(self, message: dict | None = None) -> None:
        if self.fresh_panel.is_set():
            self.fresh_panel.clear()
            self.sent_now = self.sent_list = None
        stamp = self._stamp()
        if stamp != self.seen_file or (self.api is None and not self.state['auth']):
            self.seen_file = stamp
            self._connect()
        if message is not None:
            self._handle(message)
        now = self.clock()
        if self.api and self.shown and now >= self.wait_until:
            if self.search_at is not None and now >= self.search_at:
                self.search_at = None
                self._load()
            if now >= self.poll_at and self.jobs.empty():
                self._guard(self._read_playback)
        self._send()

    def _connect(self) -> None:
        self.api, self.lists, self.now, self.track, self.poll_at = None, {}, {}, None, 0.0
        data = self.settings()
        token = secrets_store.unprotect(data['token']) if data.get('token') else ''
        if not data.get('client_id') or not token:
            self.state.update(problem='Sign in to Spotify in the Tessera app on the PC', auth=True)
            return
        self.api = spotify_api.Spotify(data['client_id'], token, self.fetch, self._renewed)
        self.state.update(problem='', auth=False)
        if self.shown:
            self._load()

    def _renewed(self, token: str) -> None:
        try:
            self._keep_token(token)
        except SpotifyError as error:
            self.log(f'Spotify: {error}')

    def _guard(self, work) -> bool:
        """Runs one exchange with Spotify; what goes wrong becomes words on the panel."""
        if self.clock() < self.slow_until:
            self._say('Spotify asks Tessera to wait a moment')
            return False
        try:
            work()
        except SpotifyAuthError as error:
            self.log(f'Spotify: {error}')
            self.api = None
            self.state.update(problem=str(error), auth=True)
        except SpotifyError as error:
            now = self.clock()
            if error.status == 429:
                self.wait_until = self.slow_until = now + error.wait
            elif not error.status:
                self.wait_until = now + RETRY_SECONDS
            self._say(self._words(error))
        else:
            return True
        return False

    @staticmethod
    def _words(error: SpotifyError) -> str:
        if error.reason == 'PREMIUM_REQUIRED':
            return 'Spotify needs Premium for this'
        if error.reason == 'NO_ACTIVE_DEVICE':
            return 'Open Spotify on a device first'
        if error.reason == 'QUOTA_EXCEEDED':
            return "Spotify's limit for your app is used up for now"
        if error.status == 403:
            return 'Spotify does not allow that here'
        return str(error)

    def _say(self, text: str, seconds: float = 6.0) -> None:
        self.note, self.note_until = text, self.clock() + seconds

    # --- taps -----------------------------------------------------------------------------------------------------------

    def _handle(self, message: dict) -> None:
        do, index = message.get('do'), message.get('i')
        if do == 'view':
            self.shown = message.get('on') is True
            if self.shown:
                self.poll_at = 0.0
                self._load()
            return
        if not self.api:
            return
        if do == 'tab' and type(index) is int and 0 <= index < len(TABS):
            self.tab, self.opened, self.page = TABS[index], None, 0
            self._load()
        elif do == 'search':
            query = message.get('q')
            if isinstance(query, str) and len(query) <= MAX_QUERY and query != self.query:
                self.query, self.page, self.opened = query, 0, None
                self.search_at = self.clock() + (TYPING_SECONDS if query.strip() else 0)
        elif do == 'back' and self.opened:
            self.page = self.opened['page']
            self.opened = None
            self._load()
        elif do == 'page' and index in (-1, 1):
            if 0 <= self.page + index < self._pages():
                self.page += index
                self._load()
        elif do in ('row', 'play') and message.get('rev') == self.rev and type(index) is int and 0 <= index < len(self.shown_rows):
            self._row(self.shown_rows[index], play=do == 'play')
        elif do == 'all' and self.opened and self.opened['uri']:
            self._start({'context_uri': self.opened['uri']})
        elif do in ('toggle', 'next', 'previous', 'shuffle', 'like'):
            getattr(self, '_' + do)()
        elif do == 'volume' and type(index) is int and 0 <= index <= 100:
            later = self._latest_volume(index)
            if self._command('PUT', '/me/player/volume', {'volume_percent': later}):
                self.now['vol'] = later

    def _latest_volume(self, level: int) -> int:
        """A drag sends many levels: only the last one waiting is worth a request."""
        rest = []
        while not self.jobs.empty():
            message = self.jobs.get_nowait()
            if message.get('do') == 'volume' and type(message.get('i')) is int and 0 <= message['i'] <= 100:
                level = message['i']
            else:
                rest.append(message)
        for message in rest:
            self.jobs.put_nowait(message)
        return level

    def _row(self, row: dict, play: bool) -> None:
        kind = row['kind']
        if kind == 'gone':
            return
        if kind == 'device':
            if row['id'] and self._guard(lambda: self.api.call('PUT', '/me/player', body={'device_ids': [row['id']], 'play': bool(self.now.get('on'))})):
                self._say(f'Playing on {row["t"]}', 3)
                self.lists.pop('devices', None)
                self._soon()
        elif kind in ('playlist', 'album') and not play:
            self.opened = {'kind': kind, 'id': row['id'], 'uri': row['uri'], 't': row['t'], 'page': self.page}
            self.page = 0
            self._load()
        elif kind in ('playlist', 'album', 'artist'):
            self._start({'context_uri': row['uri']})
        elif self.opened:
            self._start({'context_uri': self.opened['uri'], 'offset': {'uri': row['uri']}})
        else:  # liked, recent and found songs have no list Spotify could play on from: the songs from here on
            uris = [item['uri'] for item in self._list()['rows'] if item and item['kind'] == 'track']
            at = uris.index(row['uri'])
            self._start({'uris': uris[at:at + 50]})

    def _start(self, body: dict) -> None:
        self._command('PUT', '/me/player/play', body=body)

    def _command(self, method: str, path: str, query: dict | None = None, body: dict | None = None) -> bool:
        def work():
            try:
                self.api.call(method, path, query, body)
            except SpotifyError as error:
                if error.status != 404 and error.reason != 'NO_ACTIVE_DEVICE':
                    raise
                # Nothing plays anywhere: use a device that is ready, the one used last first.
                ready = [item for item in self.api.call('GET', '/me/player/devices').get('devices') or []
                         if isinstance(item, dict) and item.get('id') and not item.get('is_restricted')]
                if not ready:
                    raise SpotifyError('', error.status, 'NO_ACTIVE_DEVICE') from None
                ready.sort(key=lambda item: item['id'] != self.device.get('id'))
                self.api.call(method, path, {**(query or {}), 'device_id': ready[0]['id']}, body)
        done = self._guard(work)
        self._soon()
        return done

    def _soon(self) -> None:
        self.poll_at = self.clock() + SETTLE_SECONDS

    def _toggle(self) -> None:
        on = bool(self.now.get('on'))
        if self._command('PUT', '/me/player/' + ('pause' if on else 'play')):
            self.now['on'] = int(not on)

    def _next(self) -> None:
        self._command('POST', '/me/player/next')

    def _previous(self) -> None:
        self._command('POST', '/me/player/previous')

    def _shuffle(self) -> None:
        on = not self.now.get('sh')
        if self._command('PUT', '/me/player/shuffle', {'state': 'true' if on else 'false'}):
            self.now['sh'] = int(on)

    def _like(self) -> None:
        if self.track and self.liked is not None and self._guard(
                lambda: self.api.call('DELETE' if self.liked else 'PUT', '/me/library', {'uris': self.track})):
            self.liked = not self.liked
            self.lists.pop('liked', None)
            self._say('Added to Liked Songs' if self.liked else 'Removed from Liked Songs', 3)

    # --- what plays -----------------------------------------------------------------------------------------------------

    def _read_playback(self) -> None:
        self.poll_at = self.clock() + POLL_SECONDS
        data = self.api.call('GET', '/me/player', {'additional_types': 'track,episode'})
        item = data.get('item') if isinstance(data.get('item'), dict) else {}
        device = data.get('device') if isinstance(data.get('device'), dict) else {}
        self.track, self.device = item.get('uri'), device or self.device
        volume = device.get('volume_percent')
        self.now = {'t': item.get('name') or '', 'a': names(item.get('artists')) or (item.get('show') or {}).get('name') or '',
                    'd': device.get('name') or '', 'on': int(data.get('is_playing') is True), 'sh': int(data.get('shuffle_state') is True),
                    'vol': volume if type(volume) is int and device.get('supports_volume', True) else -1,
                    'pos': int(data.get('progress_ms') or 0) // 1000, 'len': int(item.get('duration_ms') or 0) // 1000}
        if self.track != self.liked_for:
            self.liked, self.liked_for = None, self.track
            if self.track and self.track.startswith('spotify:track:'):
                answer = self.api.call('GET', '/me/library/contains', {'uris': self.track})
                self.liked = bool(answer[0]) if isinstance(answer, list) and answer else None

    # --- lists ----------------------------------------------------------------------------------------------------------

    def _name(self) -> str:
        if self.opened:
            return f'{self.opened["kind"]}:{self.opened["id"]}'
        return f'search:{self.query.strip()}' if self.tab == 'search' else self.tab

    def _list(self) -> dict:
        return self.lists.get(self._name()) or {'rows': [], 'total': 0, 'at': 0.0, 'blocks': set()}

    def _pages(self) -> int:
        return max(1, (self._list()['total'] + ROWS - 1) // ROWS)

    def _load(self) -> None:
        """The rows of the open page, from Spotify unless they were read a moment ago."""
        name = self._name()
        if name == 'search:':
            return
        kept, block = self.lists.get(name), self.page * ROWS // BLOCK
        fresh = 5 if name == 'devices' else KEEP_SECONDS
        if kept and self.clock() - kept['at'] < fresh and block in kept['blocks']:
            return
        if self.clock() < self.wait_until:
            return
        if kept is None:
            self._send(busy=True)
        self._guard(lambda: self._read_list(name, block))

    def _read_list(self, name: str, block: int) -> None:
        kept = self.lists.get(name)
        if kept is None or self.clock() - kept['at'] >= KEEP_SECONDS or name == 'devices':
            kept = {'rows': [], 'total': 0, 'at': self.clock(), 'blocks': set(), 'note': ''}
        query = {'limit': BLOCK, 'offset': block * BLOCK}
        opened = self.opened
        if opened and opened['kind'] == 'playlist':
            try:
                data = self.api.call('GET', f'/playlists/{urllib.parse.quote(opened["id"])}/items', {**query, 'additional_types': 'track,episode'})
            except SpotifyError as error:
                if error.status not in (403, 404):
                    raise
                data, kept['note'] = {}, 'Spotify does not show the songs of this list, but Play works'
            rows = [track_row(item.get('item') or item.get('track')) for item in data.get('items') or [] if isinstance(item, dict)]
        elif opened:
            data = self.api.call('GET', f'/albums/{urllib.parse.quote(opened["id"])}/tracks', query)
            rows = [track_row(item) for item in data.get('items') or []]
        elif self.tab == 'playlists':
            data = self.api.call('GET', '/me/playlists', query)
            rows = [playlist_row(item) for item in data.get('items') or []]
        elif self.tab == 'albums':
            data = self.api.call('GET', '/me/albums', query)
            rows = [album_row((item or {}).get('album')) for item in data.get('items') or []]
        elif self.tab == 'liked':
            data = self.api.call('GET', '/me/tracks', query)
            rows = [track_row((item or {}).get('track')) for item in data.get('items') or []]
        elif self.tab == 'recent':
            data = self.api.call('GET', '/me/player/recently-played', {'limit': 50})
            rows, seen = [], set()
            for item in data.get('items') or []:
                row = track_row((item or {}).get('track'))
                if row and row['uri'] not in seen:  # the same song on repeat is one row
                    seen.add(row['uri'])
                    rows.append(row)
            data = {'total': len(rows)}
        elif self.tab == 'devices':
            data = self.api.call('GET', '/me/player/devices')
            rows = [{'t': item.get('name') or 'A device', 's': item.get('type') or '', 'r': 'Playing here' if item.get('is_active') else '',
                     'kind': 'device', 'uri': '', 'id': '' if item.get('is_restricted') else item.get('id') or '', 'on': bool(item.get('is_active'))}
                    for item in data.get('devices') or [] if isinstance(item, dict)]
            data = {'total': len(rows)}
        else:
            rows = self._search()
            data = {'total': len(rows)}
        total = data.get('total')
        start = block * BLOCK
        kept['total'] = max(total if type(total) is int else 0, start + len(rows)) if rows or total else 0
        kept['rows'] += [None] * (start + len(rows) - len(kept['rows']))
        kept['rows'][start:start + len(rows)] = rows
        kept['blocks'].add(block)
        self.lists[name] = kept
        while len(self.lists) > 12:  # the oldest lists go
            self.lists.pop(min((key for key in self.lists if key != name), key=lambda key: self.lists[key]['at']))

    def _search(self) -> list:
        data = self.api.call('GET', '/search', {'q': self.query.strip(), 'type': 'track,playlist,album', 'limit': SEARCH_LIMIT})
        found = {}
        for kind, make in (('tracks', track_row), ('playlists', playlist_row), ('albums', album_row)):
            items = (data.get(kind) or {}).get('items') or []
            found[kind] = [row for row in map(make, items) if row]
        for row in found['playlists']:
            row['s'] = 'Playlist · ' + row['s'] if row['s'] else 'Playlist'
        for row in found['albums']:
            row['s'] = 'Album · ' + row['s'] if row['s'] else 'Album'
        # The first page has the best of each: songs, then lists and albums; the rest follows.
        return (found['tracks'][:3] + found['playlists'][:2] + found['albums'][:1]
                + found['tracks'][3:] + found['playlists'][2:] + found['albums'][1:])

    # --- to the panel ---------------------------------------------------------------------------------------------------

    def now_line(self) -> str:
        now = self.now
        note = self.note if self.clock() < self.note_until else self.state['problem']
        payload = {'t': clip(now.get('t'), 90), 'a': clip(now.get('a'), 90), 'd': clip(now.get('d'), 40), 'on': now.get('on', 0),
                   'sh': now.get('sh', 0), 'lk': -1 if self.liked is None or not now.get('t') else int(self.liked), 'vol': now.get('vol', -1),
                   'pos': now.get('pos', 0), 'len': now.get('len', 0), 'ok': int(self.api is not None)}
        if note:
            payload['e'] = clip(note, 90)
        return line(payload)

    def list_line(self, busy: bool = False) -> str:
        kept = self._list()
        self.page = min(self.page, self._pages() - 1)
        rows = [row for row in kept['rows'][self.page * ROWS:(self.page + 1) * ROWS]]
        head = self.opened['t'] if self.opened else ''
        note = kept.get('note') or ''
        if not rows and not note and not busy and kept['at']:
            note = {'devices': 'No device is ready. Open Spotify on your PC or phone.', 'search': 'Nothing found'}.get(self.tab if not self.opened else '', 'Nothing here')
        for title, second in ((80, 60), (60, 40), (40, 24), (24, 12)):
            shown, cells = [], []
            for row in rows:
                if row is None:
                    row = {'t': 'Not available', 's': '', 'r': '', 'kind': 'gone', 'uri': ''}
                cell = {'t': clip(row['t'], title), 's': clip(row['s'], second), 'r': clip(row['r'], 16)}
                if row['kind'] in ('playlist', 'album'):
                    cell['p'] = 1
                if row.get('on') or (row['uri'] and row['uri'] == self.track):
                    cell['on'] = 1
                shown.append(row)
                cells.append(cell)
            payload = {'tab': TABS.index(self.tab), 'head': clip(head, title), 'open': int(self.opened is not None), 'page': self.page + 1,
                       'pages': self._pages(), 'busy': int(busy), 'q': self.query, 'note': clip(note, 90), 'rows': cells}
            text = line(payload)
            if len(text.encode('utf-8')) <= MAX_LINE - 12:  # room for the number
                break
        self._shown_next = [row for row in shown]
        return text

    def _send(self, busy: bool = False) -> None:
        send = self.send_line
        if send is None:
            return
        try:
            text = self.now_line()
            if text != self.sent_now:
                send('AD_SPOTIFY_NOW ' + text)
                self.sent_now = text
            text = self.list_line(busy)
            if text != self.sent_list:
                self.rev = self.rev % 9999 + 1
                send('AD_SPOTIFY_LIST ' + text[:-1] + f',"rev":{self.rev}}}')
                self.sent_list, self.shown_rows = text, self._shown_next
        except OSError:
            return  # the reader loop sees the broken link and reconnects
