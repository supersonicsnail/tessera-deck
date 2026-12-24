"""Discord desktop IPC. Only the worker touches the pipe, OAuth or the keyring."""
import json
import os
import re
import select
import socket
import struct
import threading
import time
import traceback
import urllib.error
import urllib.parse
import urllib.request
import uuid
from pathlib import Path

import config_store
import secrets_store

REDIRECT = 'http://localhost'
EVENTS = ('VOICE_STATE_CREATE', 'VOICE_STATE_UPDATE', 'VOICE_STATE_DELETE', 'SPEAKING_START', 'SPEAKING_STOP')
ID = re.compile(r'[1-9][0-9]{0,19}')
PAGE = 6
VOICE_TYPES = (2, 13)  # voice and stage channels
BROWSE_SECONDS = 12


class Refused(Exception):
    pass


def connect():
    folders = [os.environ.get(k) for k in ('XDG_RUNTIME_DIR', 'TMPDIR', 'TMP', 'TEMP')] + ['/tmp']
    for folder in ([None] if os.name == 'nt' else dict.fromkeys(filter(None, folders))):
        for i in range(10):
            name = f'discord-ipc-{i}'
            try:
                if os.name == 'nt':
                    return open(r'\\?\pipe' + '\\' + name, 'r+b', buffering=0)
                sock = socket.socket(socket.AF_UNIX)
                sock.settimeout(2)
                try:
                    sock.connect(str(Path(folder) / name))
                    # Never send a bearer token to another user's socket in a shared temp folder.
                    if struct.unpack('3i', sock.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, 12))[1] != os.getuid():
                        raise PermissionError
                    return sock
                except OSError:
                    sock.close()
            except OSError:
                continue
    raise ConnectionError('Discord desktop is unavailable')


class RPC:
    def __init__(self, stream, event, stop=None):
        self.stream, self.event, self.stop = stream, event, stop
        self.buffer = bytearray()

    def send(self, op, data):
        raw = json.dumps(data, separators=(',', ':')).encode()
        packet = struct.pack('<II', op, len(raw)) + raw
        if hasattr(self.stream, 'sendall'):
            self.stream.sendall(packet)
        elif self.stream.write(packet) != len(packet):
            raise ConnectionError

    def read(self, timeout):
        end = time.monotonic() + timeout
        while True:
            if self.stop and self.stop.is_set():
                raise ConnectionError('Stopped')
            if len(self.buffer) >= 8:
                op, size = struct.unpack_from('<II', self.buffer)
                if size > 2**20:
                    raise ConnectionError
                if len(self.buffer) >= size + 8:
                    raw = self.buffer[8:8+size]
                    del self.buffer[:8+size]
                    if op == 2:
                        raise ConnectionError
                    data = json.loads(raw)
                    if op == 3:
                        self.send(4, data)
                    elif op in (0, 1):
                        return data
                    continue
            left = end - time.monotonic()
            if left <= 0:
                return None
            step = min(left, 0.25) if self.stop else left
            if hasattr(self.stream, 'recv'):
                if not select.select([self.stream], [], [], step)[0]:
                    continue
                chunk = self.stream.recv(65536)
            else:
                from platform_windows import named_pipe
                available = named_pipe.peek(self.stream)
                if not available:
                    time.sleep(min(.01, step))
                    continue
                chunk = self.stream.read(min(65536, available))
            if not chunk:
                raise ConnectionError
            self.buffer.extend(chunk)

    def call(self, cmd, args=None, evt=None):
        nonce = uuid.uuid4().hex
        self.send(1, dict(cmd=cmd, args=args or {}, nonce=nonce, **({'evt': evt} if evt else {})))
        end = time.monotonic() + (120 if cmd == 'AUTHORIZE' else 8)
        while True:
            response = self.read(end - time.monotonic())
            if response is None:
                raise TimeoutError
            if response.get('nonce') == nonce:
                if response.get('evt') == 'ERROR':
                    raise Refused(cmd)
                return response.get('data') or {}
            self.event(response)


def exchange(settings, **grant):
    secret = secrets_store.unprotect(settings['secret'])
    if not secret:
        raise Refused('Unlock your keyring')
    body = urllib.parse.urlencode(dict(client_id=settings['client_id'], client_secret=secret, **grant)).encode()
    try:
        with urllib.request.urlopen('https://discord.com/api/oauth2/token', body, timeout=12) as response:
            return json.load(response)
    except urllib.error.HTTPError as error:
        if error.code in (400, 401, 403):
            raise Refused('OAuth') from None
        raise


def load(path):
    try:
        return json.loads(path.read_text('utf-8'))
    except FileNotFoundError:
        return {}


def save(path, data):
    config_store.write_atomic(path, json.dumps(data).encode())


def setup(folder, data=None):
    path = folder / 'discord.local.json'
    settings = load(path)
    if data is not None:
        if data.get('disconnect'):
            path.unlink(missing_ok=True)
            (folder / 'discord-token.local.json').unlink(missing_ok=True)
            return {}
        app = str(data.get('client_id') or '').strip()
        secret = str(data.get('secret') or '').strip()
        raw_channels = data.get('channels')
        channels = [row.strip() for row in str('' if raw_channels is None else raw_channels).splitlines() if row.strip()]
        if not ID.fullmatch(app) or secrets_store.is_sealed(secret):
            raise ValueError('Enter your Discord application ID and client secret.')
        if len(channels) > 3 or any(not re.fullmatch(r'.{1,22} [1-9][0-9]{0,19}', row) for row in channels):
            raise ValueError('Choose up to three voice channels, each with a name of at most 22 characters.')
        if secret or app != settings.get('client_id') or data.get('authorize'):
            if not secret and app != settings.get('client_id'):
                raise ValueError('Enter the client secret for this application.')
            sealed = secrets_store.protect(secret) if secret else settings['secret']
            settings = dict(client_id=app, secret=sealed, generation=uuid.uuid4().hex)
        settings['channels'] = channels
        save(path, settings)
    return dict(client_id=settings.get('client_id', ''), channels='\n'.join(settings.get('channels', [])))


def short(value, limit):
    # Bound even escaped non-ASCII names on the 1100-byte serial line.
    result = ''
    for ch in str(value):
        if len(json.dumps(result + ch)) > limit + 2:
            break
        result += ch
    return result


class Discord:
    def __init__(self, folder, log=print):
        self.log = log
        self.logged = ''  # the last error written down: the same one every 30 seconds is one line
        self.path = folder / 'discord.local.json'
        self.token_path = folder / 'discord-token.local.json'
        self.stop = threading.Event()
        self.lock = threading.Lock()
        self.pending = {}
        self.browsing = []
        self.status = 'Set up Discord in the editor'
        self.payload = json.dumps(dict(title=self.status, users=[]))
        self.ready = False
        self.page = 0
        self.speakers = set()
        self.channel = {}
        self.settings = {}
        self.voice = {}
        self.me = ''
        self.dirty = False

    def start(self):
        threading.Thread(target=self.run, name='discord', daemon=True).start()

    def act(self, msg):
        action = msg.get('do')
        if action not in ('mute', 'deaf', 'leave', 'join', 'volume', 'next'):
            return
        uid = msg.get('id', '')
        if not isinstance(uid, str) or len(uid) > 20:
            return
        with self.lock:
            if self.ready and len(self.pending) < 32:
                # Keep the last drag sample per person. Button presses remain ordered.
                key = uid if action == 'volume' else uuid.uuid4().hex
                self.pending[key] = (action, uid, msg.get('level'))

    def browse(self, server=None):
        """For the editor's picker: the servers the user is in, or one server's voice channels. The worker asks Discord."""
        request = {'server': server, 'done': threading.Event(), 'result': None}
        with self.lock:
            if not self.ready:
                raise ValueError(f'Discord is not connected: {self.status}')
            self.browsing.append(request)
        if not request['done'].wait(BROWSE_SECONDS):
            with self.lock:
                if request in self.browsing:
                    self.browsing.remove(request)
            raise ValueError('Discord did not answer. Try again.')
        if request['result'] is None:
            raise ValueError('Discord did not give that list. Try again.')
        return request['result']

    def answer_browsing(self, rpc=None):
        with self.lock:
            requests, self.browsing = self.browsing, []
        try:
            for request in requests if rpc else ():
                try:
                    request['result'] = self.listing(rpc, request['server'])
                except (Refused, TimeoutError):
                    pass
        finally:  # also when the connection broke: nobody waits for a list that cannot come
            for request in requests:
                request['done'].set()

    @staticmethod
    def listing(rpc, server):
        if server is None:
            rows = rpc.call('GET_GUILDS').get('guilds')
        else:
            rows = [row for row in rpc.call('GET_CHANNELS', {'guild_id': server}).get('channels') or []
                    if isinstance(row, dict) and row.get('type') in VOICE_TYPES]
        rows = [{'id': row['id'], 'name': str(row.get('name') or 'No name')} for row in rows or []
                if isinstance(row, dict) and isinstance(row.get('id'), str) and ID.fullmatch(row['id'])]
        if server is None:  # channels stay in the order Discord gives them
            rows.sort(key=lambda row: row['name'].casefold())
        return {'servers' if server is None else 'channels': rows}

    def event(self, msg):
        evt = msg.get('evt') or ''
        data = msg.get('data') or {}
        if evt in ('SPEAKING_START', 'SPEAKING_STOP'):
            uid = data.get('user_id')
            if uid:
                (self.speakers.add if evt == 'SPEAKING_START' else self.speakers.discard)(uid)
        elif evt == 'VOICE_SETTINGS_UPDATE':
            self.voice.update(data)
        elif evt.startswith('VOICE_'):
            self.dirty = True

    def refresh(self, rpc):
        self.dirty = False
        old = self.channel.get('id')
        self.channel = rpc.call('GET_SELECTED_VOICE_CHANNEL')
        current = self.channel.get('id')
        if old != current:
            self.page = 0
            self.speakers.clear()
            for verb, cid in [('UNSUBSCRIBE', old), ('SUBSCRIBE', current)]:
                if cid:
                    for event in EVENTS:
                        rpc.call(verb, {'channel_id': cid}, event)
            self.dirty = bool(current)  # close the snapshot-to-subscription gap

    def members(self):
        states = [v for v in self.channel.get('voice_states', [])
                  if isinstance(v, dict) and isinstance(v.get('user'), dict)
                  and v['user'].get('id') and v['user']['id'] != self.me]
        states.sort(key=lambda v: ((v.get('nick') or v['user'].get('username') or '').casefold(), v['user']['id']))
        return {v['user']['id']: v for v in states}

    def publish(self, problem=''):
        members = self.members() if self.ready else {}
        pages = max(1, (len(members) + PAGE - 1) // PAGE)
        self.page %= pages
        users = []
        for uid, v in list(members.items())[self.page*PAGE:][:PAGE]:
            users.append(dict(id=uid, name=short(v.get('nick') or v['user']['username'], 44),
                              level=max(0, min(200, round(v.get('volume', 100)))), speaking=uid in self.speakers))
        self.status = problem or self.channel.get('name') or 'No voice channel'
        self.payload = json.dumps(dict(title=short(self.status, 60), mute=bool(self.voice.get('mute')),
                                       deaf=bool(self.voice.get('deaf')), users=users, pages=pages, page=self.page+1,
                                       channels=[short(row.rsplit(' ', 1)[0], 32) for row in self.settings.get('channels', [])],
                                       ready=self.ready, selfSpeaking=self.me in self.speakers), separators=(',', ':'))

    def execute(self, rpc, action, uid, level):
        if action in ('mute', 'deaf'):
            value = not self.voice.get(action)
            result = rpc.call('SET_VOICE_SETTINGS', {action: value})
            self.voice[action] = value
            self.voice.update(result)
        elif action == 'next':
            self.page += 1
        elif action == 'volume':
            member = self.members().get(uid)
            if member and type(level) is int and 0 <= level <= 200:
                rpc.call('SET_USER_VOICE_SETTINGS', dict(user_id=uid, volume=level))
                member['volume'] = level
        elif action in ('leave', 'join'):
            choices = self.settings['channels']
            if action == 'join' and (type(level) is not int or not 0 <= level < len(choices)):
                return
            cid = choices[level].rsplit(' ', 1)[1] if action == 'join' else None
            rpc.call('SELECT_VOICE_CHANNEL', {'channel_id': cid})
            self.dirty = True

    def login(self, rpc):
        cfg = self.settings
        app = cfg['client_id']
        rpc.send(0, dict(v=1, client_id=app))
        if (rpc.read(8) or {}).get('evt') != 'READY':
            raise ConnectionError
        saved = load(self.token_path)
        if saved.get('generation') == cfg['generation']:
            refresh = secrets_store.unprotect(saved['refresh'])
            if not refresh:
                raise Refused('Unlock your keyring')
            token = exchange(cfg, grant_type='refresh_token', refresh_token=refresh)
        else:
            self.publish('Approve access in Discord')
            code = rpc.call('AUTHORIZE', dict(client_id=app, scopes=['rpc', 'identify']))['code']
            token = exchange(cfg, grant_type='authorization_code', code=code, redirect_uri=REDIRECT)
        if cfg != load(self.path):
            raise ConnectionError
        save(self.token_path, dict(generation=cfg['generation'], refresh=secrets_store.protect(token['refresh_token'])))
        self.me = rpc.call('AUTHENTICATE', dict(access_token=token['access_token']))['user']['id']
        return time.monotonic() + max(30, token.get('expires_in', 604800) - 60)

    def session(self, rpc):
        expiry = self.login(rpc)
        self.channel = {}
        self.speakers.clear()
        for event in ('VOICE_CHANNEL_SELECT', 'VOICE_SETTINGS_UPDATE'):
            rpc.call('SUBSCRIBE', {}, event)
        self.voice = rpc.call('GET_VOICE_SETTINGS')
        self.refresh(rpc)
        self.ready = True
        self.delay = 1
        self.logged = ''
        check = warning = 0
        while not self.stop.is_set() and time.monotonic() < expiry:
            if time.monotonic() >= check:
                if load(self.path) != self.settings:
                    return
                check = time.monotonic() + .5
            if self.dirty:
                self.refresh(rpc)
            with self.lock:
                jobs, self.pending = self.pending, {}
            self.answer_browsing(rpc)
            for job in jobs.values():
                try:
                    self.execute(rpc, *job)
                except Refused:
                    warning = time.monotonic() + 3
                    self.dirty = True
            self.publish('Discord refused that action' if time.monotonic() < warning else '')
            msg = rpc.read(.04)
            if msg:
                self.event(msg)

    def report(self, error):
        """A mistake here or an answer Discord never gave before. Its message may hold a token, so only its kind and place."""
        lines = [frame.lineno for frame in traceback.extract_tb(error.__traceback__)
                 if Path(frame.filename).name == 'discord_rpc.py']
        text = f'Discord: {type(error).__name__} in discord_rpc.py, line {lines[-1]}'
        if text != self.logged:
            self.logged = text
            self.log(text)

    def run(self):
        self.delay = 1
        while not self.stop.is_set():
            try:
                self.settings = load(self.path)
                if not self.settings:
                    self.publish('Set up Discord in the editor')
                    self.stop.wait(1)
                    continue
                self.publish('Connecting to Discord')
                with connect() as stream:
                    self.session(RPC(stream, self.event, self.stop))
                problem = 'Reconnecting'
            except Refused as error:
                problem = f'{error} refused. Reauthorize in editor'
                if str(error) in ('AUTHORIZE', 'OAuth', 'AUTHENTICATE'):
                    self.publish(problem)
                    while not self.stop.wait(1) and self.path.exists() and load(self.path) == self.settings:
                        pass
            except OSError:  # Discord is not running, or the connection broke
                problem = 'Discord unavailable. Retrying'
            except (ValueError, TypeError, KeyError, AttributeError) as error:
                self.report(error)
                problem = 'Discord unavailable. Retrying'
            finally:
                with self.lock:
                    self.ready = False
                    self.pending.clear()
                self.answer_browsing()
            self.publish(problem)
            self.stop.wait(self.delay)
            self.delay = min(30, self.delay * 2)
