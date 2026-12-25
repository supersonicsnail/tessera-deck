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
import threading
import time
import urllib.parse
from pathlib import Path

import secrets_store
import t3_link
from account_service import LOGIN_SECONDS, AccountService  # noqa: F401 - LOGIN_SECONDS is part of this module too

FILE_NAME = 't3.local.json'
TICK_SECONDS = 0.5
RETRY_SECONDS = 30
ERROR_PAUSE_SECONDS = 2
ADDRESS_HINT = 'Enter the T3 Code address, for example http://zima:3773'


class T3Service(AccountService):
    NAME, FILE_NAME, TICK_SECONDS, QUEUE_SIZE = 'T3 Code', FILE_NAME, TICK_SECONDS, 50
    Error, AuthError = t3_link.T3Error, t3_link.T3AuthError
    TOO_LATE = 'The sign-in took too long; start it again'
    CANCELLED = 'The sign-in was cancelled; start it again'

    def __init__(self, folder: Path, log=print, notify=None, client_factory=t3_link.McpClient):
        super().__init__(folder, log)
        self.notify, self.client_factory = notify, client_factory  # notify: None when nobody shows them
        self.lock = threading.Lock()
        self.told = False               # whether the panel has been told T3 is not set up or not signed in
        self.link: t3_link.T3Link | None = None
        self.state = {'connected': False, 'waiting': 0, 'working': 0, 'problem': '', 'lanes': []}
        self.waiting_seen: set[str] = set()
        self.retry_at = 0.0  # when a missing set-up or sign-in is looked for again (a keyring read on Linux)

    # --- settings --------------------------------------------------------------------------------------------------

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
        super().sign_out()
        self._reset()

    # --- the one-time approval --------------------------------------------------------------------------------------

    def begin_login(self, redirect_uri: str) -> str:
        if not self.url():
            raise ValueError('Enter the T3 Code address first')
        return self._open_login(*t3_link.begin_login(self.url(), redirect_uri))

    def finish_login(self, redirected_to: str) -> None:
        def exchange(pending: dict) -> tuple[str, dict]:
            token = t3_link.finish_login(pending, redirected_to)
            return token['token'], {'url': pending['base'], 'expires_at': token['expires_at']}

        self._finish_login(exchange)
        self._reset()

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
        token = secrets_store.unprotect(data['token']) if data.get('token') else ''
        if not data.get('url'):
            self.state['problem'] = 'Not set up'
            return None
        if not token:
            self.state['problem'] = 'Sign in to T3 Code'
            return None
        server = data['url'].rstrip('/')
        client = self.client_factory(server + '/mcp', token)
        app_token = os.environ.get('TESSERA_T3_APP_TOKEN')
        feed = None
        if app_token and server == os.environ.get('TESSERA_T3_APP_URL', '').rstrip('/'):
            feed = t3_link.PromptFeed(server, app_token)
        return t3_link.T3Link(client, self._send, feed=feed)

    def _send(self, command: str, line: str) -> None:
        if command == 'AD_T3':
            self._note(json.loads(line))
        self._to_panel(f'{command} {line}')

    def _to_panel(self, line: str) -> None:
        send = self.send_line
        if send is not None:
            try:
                send(line)
            except OSError:
                pass  # the reader loop sees the broken link and reconnects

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
        self.told = False
        super().attach(send_line)  # the link's own fields are reset on the T3 thread, never while a tick is using them

    def detach(self) -> None:
        super().detach()
        self.fresh_panel.set()  # release the open thread and its suggestion stream on the T3 thread

    def act(self, message: dict) -> None:
        self._queue(message)

    def _run(self) -> None:
        super()._run()
        if self.link:
            self.link.close()

    def _pause_after_error(self) -> None:
        time.sleep(ERROR_PAUSE_SECONDS)

    def _follow_settings(self) -> None:
        """The editor signed in, out or to another address."""
        stamp = self._stamp()
        if stamp != self.seen_file:
            try:
                self._read()  # Windows may refuse it for a moment while it is replaced or scanned: next tick
            except (OSError, ValueError):
                return
            self.seen_file = stamp
            self._reset()

    def _current_link(self) -> t3_link.T3Link | None:
        with self.lock:
            if self.link is None and time.monotonic() >= self.retry_at:
                self.link = self._make_link()
                if self.link is None:  # not set up or signed in: a changed file starts it again at once
                    self.retry_at = time.monotonic() + RETRY_SECONDS
            return self.link

    def tick(self, message: dict | None = None) -> None:
        self._follow_settings()
        link = self._current_link()
        if link is None:
            # Not set up or not signed in: tell a newly attached panel at once (its screen would otherwise say
            # there are no threads), and again whenever it is tapped.
            if self.send_line is not None and (message is not None or not self.told):
                self.told = True
                self._send('AD_T3', json.dumps({'t3': [], 'e': self.state['problem'], 'auth': 1}))
            return
        if self.fresh_panel.is_set():
            self.fresh_panel.clear()
            link.close()
            link.last_line, link.listed_at, link.problem = '', 0.0, ''
        if message is not None:
            reason = link.act(message)
            if reason:
                self._to_panel(f'AD_NOTIFY warn 4 {" ".join(reason.split())[:90]}')
                self.log(f'T3 Code: {message.get("do")}: {reason}')
            elif message.get('do') in ('answer', 'reply', 'stop'):
                self.log(f'T3 Code: {message["do"]} from the panel')
        link.tick()  # with no panel too: the editor's thread list and the notifications read this state


def clean_url(url: str) -> str:
    """The T3 Code address as typed ("zima:3773/") made whole ("http://zima:3773"); '' clears it. Anything that is not
    a plain web address of a server is refused."""
    url = str(url or '').strip().rstrip('/')
    if not url:
        return ''
    if len(url) > 300 or any(ord(char) < 33 or ord(char) == 127 for char in url):
        raise ValueError(ADDRESS_HINT)
    if '://' not in url:
        url = 'http://' + url
    try:
        parts = urllib.parse.urlsplit(url)
        parts.port  # noqa: B018 - raises on a port that is not a number
    except ValueError:
        raise ValueError(ADDRESS_HINT) from None
    if parts.scheme not in ('http', 'https') or not parts.hostname or '@' in parts.netloc or parts.query or parts.fragment:
        raise ValueError(ADDRESS_HINT)
    return url
