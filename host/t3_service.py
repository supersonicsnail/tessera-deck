"""The T3 screen inside the PC host: runs t3_link on its own thread, so a slow or unreachable T3 Code never holds up a
key press, and keeps the sign-in.

Settings live next to profiles.json in t3.local.json, readable by this user only:
  {"url": "http://zima:3773", "token": "<sealed>", "expires_at": 1800000000.0}
The token is sealed with the system's secret store (Windows DPAPI, Linux keyring), like plugin passwords, and never
goes into profiles.json, so exporting or sharing a profile can't leak it.
"""
from __future__ import annotations

import json
import os
import queue
import threading
import time
import urllib.parse
from pathlib import Path

import config_store
import secrets_store
import t3_link
from platform_support import load

FILE_NAME = 't3.local.json'
TICK_SECONDS = 0.5
RETRY_SECONDS = 30
LOGIN_SECONDS = 600  # an approval page left open longer than this has to be started again


class T3Service:
    def __init__(self, folder: Path, log=print, notify=None, client_factory=t3_link.McpClient):
        self.path = Path(folder) / FILE_NAME
        self.log, self.notify, self.client_factory = log, notify, client_factory  # notify: None when nobody shows them
        self.jobs: queue.Queue = queue.Queue(maxsize=50)
        self.stop_event = threading.Event()
        self.lock = threading.Lock()
        self.fresh_panel = threading.Event()  # set by attach: the T3 thread sends everything again on its next tick
        self.send_line = None           # the panel's send_line while a panel that has the T3 screen is connected
        self.told = False               # whether that panel has been told T3 is not set up or not signed in
        self.link: t3_link.T3Link | None = None
        self.thread: threading.Thread | None = None
        self.pending_login: dict | None = None
        self.login_lock = threading.Lock()  # the editor's requests run on threads of their own
        self.state = {'connected': False, 'waiting': 0, 'working': 0, 'problem': '', 'lanes': []}
        self.waiting_seen: set[str] = set()
        self.retry_at = 0.0  # when a missing set-up or sign-in is looked for again (a keyring read on Linux)
        self.seen_file = self._stamp()  # the editor signs in from its own process: a changed file is read again

    # --- settings --------------------------------------------------------------------------------------------------

    def settings(self) -> dict:
        try:
            return self._read()
        except (OSError, ValueError):
            return {}

    def _read(self) -> dict:
        """The settings; {} when there is no file. OSError or ValueError while it is being replaced or scanned."""
        try:
            text = self.path.read_text('utf-8')
        except FileNotFoundError:
            return {}
        data = json.loads(text)
        return data if isinstance(data, dict) else {}

    def _save(self, data: dict) -> None:
        # In one step, so the host never reads half a file, and private to this account (an ACL on Windows).
        config_store.write_atomic(self.path, json.dumps(data).encode('utf-8'))
        try:
            load('files').make_private(self.path)
        except OSError:
            pass  # a file system without permissions; the token itself is sealed anyway
        self.seen_file = self._stamp()

    def _stamp(self):
        try:
            info = self.path.stat()
            return info.st_mtime_ns, info.st_size
        except OSError:
            return None

    def url(self) -> str:
        return str(self.settings().get('url') or '').rstrip('/')

    def set_url(self, url: str) -> None:
        url = clean_url(url)
        with self.login_lock:
            self.pending_login = None  # an approval started for another address can't finish here
            data = self.settings()
            if url == data.get('url') and self.path.exists():
                return  # the same server: still signed in, and the host has nothing to start again
            self._forget(data.get('token'))  # another server: the old sign-in belongs to the old one
            self._save({'url': url})
        self._reset()

    def signed_in(self) -> bool:
        data = self.settings()
        expires = data.get('expires_at')
        return bool(data.get('token')) and not (isinstance(expires, (int, float)) and expires < time.time())

    def sign_out(self) -> None:
        with self.login_lock:
            self.pending_login = None
            self._forget(self.settings().get('token'))
            self._save({'url': self.url()})
        self._reset()

    # --- the one-time approval --------------------------------------------------------------------------------------

    def begin_login(self, redirect_uri: str) -> str:
        if not self.url():
            raise ValueError('Enter the T3 Code address first')
        address, pending = t3_link.begin_login(self.url(), redirect_uri)
        with self.login_lock:
            self.pending_login = dict(pending, started=time.time())
        return address

    def cancel_login(self) -> None:
        with self.login_lock:
            self.pending_login = None

    def login_waiting(self) -> bool:
        """Whether an approval was started and can still be finished; an old one is dropped."""
        with self.login_lock:
            pending = self.pending_login
            if pending and time.time() - pending['started'] > LOGIN_SECONDS:
                self.pending_login = None
            return self.pending_login is not None

    def finish_login(self, redirected_to: str) -> None:
        with self.login_lock:
            pending = self.pending_login
        if not self.login_waiting():
            raise t3_link.T3AuthError('The sign-in took too long; start it again')
        token = t3_link.finish_login(pending, redirected_to)  # a network call: no lock is held over it
        try:
            sealed = secrets_store.protect(token['token'])
        except OSError as error:  # Linux without a running keyring: nothing is stored in plain text
            raise t3_link.T3Error(f'The sign-in could not be stored safely: {error}') from None
        with self.login_lock:
            if self.pending_login is not pending:  # cancelled, signed out or another address meanwhile
                self._forget(sealed)
                raise t3_link.T3AuthError('The sign-in was cancelled; start it again')
            self.pending_login = None
            self._forget(self.settings().get('token'))
            self._save({'url': pending['base'], 'token': sealed, 'expires_at': token['expires_at']})
        self._reset()
        self.log('T3 Code: signed in')

    @staticmethod
    def _forget(sealed) -> None:
        """Take an old token out of the Linux keyring (a DPAPI token lives only in the file)."""
        if isinstance(sealed, str) and sealed.startswith(secrets_store.KEYRING_PREFIX) and sealed.endswith(secrets_store.SUFFIX):
            forget = getattr(load('secrets'), 'forget', None)
            if forget:
                forget(sealed[len(secrets_store.KEYRING_PREFIX):-len(secrets_store.SUFFIX)])

    # --- running ----------------------------------------------------------------------------------------------------

    def _reset(self) -> None:
        with self.lock:
            if self.link:
                self.link.close()
            self.link = None
            self.retry_at = 0.0
        self.told = False
        self.state.update(connected=False, problem='', lanes=[], waiting=0, working=0)
        self.waiting_seen = set()

    def _make_link(self) -> t3_link.T3Link | None:
        data = self.settings()
        token = secrets_store.unprotect(data.get('token', '')) if data.get('token') else ''
        if not data.get('url'):
            self.state['problem'] = 'Not set up'
            return None
        if not token:
            self.state['problem'] = 'Sign in to T3 Code'
            return None
        client = self.client_factory(data['url'].rstrip('/') + '/mcp', token)
        server = data['url'].rstrip('/')
        token = os.environ.get('TESSERA_T3_APP_TOKEN')
        feed = None
        if token and server == os.environ.get('TESSERA_T3_APP_URL', '').rstrip('/'):
            feed = t3_link.PromptFeed(server, token)
        return t3_link.T3Link(client, self._send, feed=feed)

    def _send(self, command: str, line: str) -> None:
        if command == 'AD_T3':
            self._note(json.loads(line))
        send = self.send_line
        if send is not None:
            try:
                send(f'{command} {line}')
            except OSError:
                pass  # the reader loop sees the broken link and reconnects

    def _notice(self, text: str) -> None:
        send = self.send_line
        if send is not None:
            try:
                send(f'AD_NOTIFY warn 4 {" ".join(text.split())[:90]}')
            except OSError:
                pass

    def _note(self, payload: dict) -> None:
        if payload.get('history'):
            return
        lanes = payload.get('t3', [])
        self.state.update(connected='e' not in payload, problem=payload.get('e', ''), lanes=lanes,
                          waiting=sum(lane.get('s') == 'w' for lane in lanes),
                          working=sum(lane.get('s') == 'r' for lane in lanes))
        waiting = {lane['id'] for lane in lanes if lane.get('s') == 'w'}
        for lane in lanes:
            if lane['id'] in waiting - self.waiting_seen and self.notify is not None:
                self.notify('T3: waiting for you', lane.get('n', ''))
        self.waiting_seen = waiting

    def attach(self, send_line) -> None:
        """A panel with the T3 screen connected: send it everything again."""
        self.send_line = send_line
        self.told = False
        self.fresh_panel.set()  # the link's own fields are reset on the T3 thread, never while a tick is using them

    def detach(self) -> None:
        self.send_line = None
        self.fresh_panel.set()  # release the open thread and its suggestion stream on the T3 thread

    def act(self, message: dict) -> None:
        try:
            self.jobs.put_nowait(message)
        except queue.Full:
            pass  # a flood of taps: the panel shows what is real on the next tick anyway

    def start(self) -> None:
        if self.thread is None:
            self.thread = threading.Thread(target=self._run, name='t3', daemon=True)
            self.thread.start()

    def stop(self, wait: float = 0.0) -> None:
        self.stop_event.set()
        thread = self.thread
        if wait and thread is not None and thread is not threading.current_thread():
            thread.join(wait)  # a network call in flight ends by its own timeout; the thread is a daemon either way

    def _run(self) -> None:
        while not self.stop_event.is_set():
            try:
                message = self.jobs.get(timeout=TICK_SECONDS)
            except queue.Empty:
                message = None
            stamp = self._stamp()
            if stamp != self.seen_file:  # signed in, out or to another address from the editor
                try:
                    self._read()  # Windows may refuse it for a moment while it is replaced or scanned: next tick
                    self.seen_file = stamp
                    self._reset()
                except (OSError, ValueError):
                    pass
            with self.lock:
                if self.link is None and time.monotonic() >= self.retry_at:
                    self.link = self._make_link()
                    if self.link is None:  # not set up or signed in: the file change above starts it again at once
                        self.retry_at = time.monotonic() + RETRY_SECONDS
                link = self.link
            if link is not None and self.fresh_panel.is_set():
                self.fresh_panel.clear()
                link.close()
                link.last_line, link.listed_at, link.problem = '', 0.0, ''
            if link is None:
                # Not set up or not signed in: tell a newly attached panel at once (its screen would otherwise say
                # there are no threads), and again whenever it is tapped.
                if self.send_line is not None and (message is not None or not self.told):
                    self.told = True
                    self._send('AD_T3', json.dumps({'t3': [], 'e': self.state['problem'], 'auth': 1}))
                continue
            try:
                if message is not None:
                    reason = link.act(message)
                    if reason:
                        self._notice(reason)
                        self.log(f'T3 Code: {message.get("do")}: {reason}')
                    elif message.get('do') in ('answer', 'reply', 'stop'):
                        self.log(f'T3 Code: {message["do"]} from the panel')
                link.tick()  # with no panel too: the editor's thread list and the notifications read this state
            except Exception as error:  # noqa: BLE001 - this thread must outlive any surprise from the network
                self.log(f'T3 Code: {error!r}')
                time.sleep(2)
        if self.link:
            self.link.close()


def clean_url(url: str) -> str:
    """The T3 Code address as typed ("zima:3773/") made whole ("http://zima:3773"); '' clears it. Anything that is not
    a plain web address of a server is refused."""
    url = str(url or '').strip().rstrip('/')
    if not url:
        return ''
    if len(url) > 300 or any(ord(char) < 33 or ord(char) == 127 for char in url):
        raise ValueError('Enter the T3 Code address, for example http://zima:3773')
    if '://' not in url:
        url = 'http://' + url
    try:
        parts = urllib.parse.urlsplit(url)
        parts.port  # noqa: B018 - raises on a port that is not a number
    except ValueError:
        raise ValueError('Enter the T3 Code address, for example http://zima:3773') from None
    if parts.scheme not in ('http', 'https') or not parts.hostname or '@' in parts.netloc or parts.query or parts.fragment:
        raise ValueError('Enter the T3 Code address, for example http://zima:3773')
    return url
