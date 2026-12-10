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
from pathlib import Path

import secrets_store
import t3_link

FILE_NAME = 't3.local.json'
TICK_SECONDS = 0.5
LOGIN_SECONDS = 600  # an approval page left open longer than this has to be started again


class T3Service:
    def __init__(self, folder: Path, log=print, notify=None, client_factory=t3_link.McpClient):
        self.path = Path(folder) / FILE_NAME
        self.log, self.notify, self.client_factory = log, notify or (lambda title, text: None), client_factory
        self.jobs: queue.Queue = queue.Queue(maxsize=50)
        self.stop_event = threading.Event()
        self.lock = threading.Lock()
        self.send_line = None           # the panel's send_line while a panel that has the T3 screen is connected
        self.told = False               # whether that panel has been told T3 is not set up or not signed in
        self.link: t3_link.T3Link | None = None
        self.thread: threading.Thread | None = None
        self.pending_login: dict | None = None
        self.state = {'connected': False, 'waiting': 0, 'working': 0, 'problem': '', 'lanes': []}
        self.waiting_seen: set[str] = set()

    # --- settings --------------------------------------------------------------------------------------------------

    def settings(self) -> dict:
        try:
            data = json.loads(self.path.read_text('utf-8'))
            return data if isinstance(data, dict) else {}
        except (OSError, ValueError):
            return {}

    def _save(self, data: dict) -> None:
        temp = self.path.with_suffix('.tmp')
        temp.write_text(json.dumps(data), 'utf-8')
        try:
            os.chmod(temp, 0o600)
        except OSError:
            pass
        os.replace(temp, self.path)

    def url(self) -> str:
        return str(self.settings().get('url') or '').rstrip('/')

    def set_url(self, url: str) -> None:
        url = url.strip().rstrip('/')
        if url and not url.startswith(('http://', 'https://')):
            url = 'http://' + url
        data = self.settings()
        if url != data.get('url'):
            data = {'url': url}  # another server: the old sign-in belongs to the old one
        self._save(data)
        self._reset()

    def signed_in(self) -> bool:
        data = self.settings()
        expires = data.get('expires_at')
        return bool(data.get('token')) and not (isinstance(expires, (int, float)) and expires < time.time())

    def sign_out(self) -> None:
        self._save({'url': self.url()})
        self._reset()

    # --- the one-time approval --------------------------------------------------------------------------------------

    def begin_login(self, redirect_uri: str) -> str:
        if not self.url():
            raise ValueError('Enter the T3 Code address first')
        address, pending = t3_link.begin_login(self.url(), redirect_uri)
        self.pending_login = dict(pending, started=time.time())
        return address

    def finish_login(self, redirected_to: str) -> None:
        pending = self.pending_login
        if not pending or time.time() - pending['started'] > LOGIN_SECONDS:
            raise t3_link.T3AuthError('The sign-in took too long; start it again')
        token = t3_link.finish_login(pending, redirected_to)
        self.pending_login = None
        self._save({'url': pending['base'], 'token': secrets_store.protect(token['token']),
                    'expires_at': token['expires_at']})
        self._reset()
        self.log('T3 Code: signed in')

    # --- running ----------------------------------------------------------------------------------------------------

    def _reset(self) -> None:
        with self.lock:
            self.link = None
        self.told = False
        self.state.update(connected=False, problem='')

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
        return t3_link.T3Link(client, self._send)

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
        lanes = payload.get('t3', [])
        self.state.update(connected='e' not in payload, problem=payload.get('e', ''), lanes=lanes,
                          waiting=sum(lane.get('s') == 'w' for lane in lanes),
                          working=sum(lane.get('s') == 'r' for lane in lanes))
        waiting = {lane['id'] for lane in lanes if lane.get('s') == 'w'}
        for lane in lanes:
            if lane['id'] in waiting - self.waiting_seen:
                self.notify('T3: waiting for you', lane.get('n', ''))
        self.waiting_seen = waiting

    def attach(self, send_line) -> None:
        """A panel with the T3 screen connected: send it everything again."""
        self.send_line = send_line
        self.told = False
        with self.lock:
            if self.link is not None:
                self.link.last_line, self.link.opened, self.link.listed_at = '', '', 0.0
                self.link.problem = ''

    def detach(self) -> None:
        self.send_line = None

    def act(self, message: dict) -> None:
        try:
            self.jobs.put_nowait(message)
        except queue.Full:
            pass  # a flood of taps: the panel shows what is real on the next tick anyway

    def start(self) -> None:
        if self.thread is None:
            self.thread = threading.Thread(target=self._run, name='t3', daemon=True)
            self.thread.start()

    def stop(self) -> None:
        self.stop_event.set()

    def _run(self) -> None:
        while not self.stop_event.is_set():
            try:
                message = self.jobs.get(timeout=TICK_SECONDS)
            except queue.Empty:
                message = None
            with self.lock:
                if self.link is None:
                    self.link = self._make_link()
                link = self.link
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
                if self.send_line is not None or self.notify:
                    link.tick()
            except Exception as error:  # noqa: BLE001 - this thread must outlive any surprise from the network
                self.log(f'T3 Code: {error!r}')
                time.sleep(2)
