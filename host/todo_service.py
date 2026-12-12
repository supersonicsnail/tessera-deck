"""The panel's to-do screen inside the PC host: keeps Google Tasks and the panel's list in step, on its own thread, so a
slow or unreachable Google never holds up a key press.

Settings live next to profiles.json in todo.local.json, readable by this user only:
  {"client_id": "...apps.googleusercontent.com", "client_secret": "<sealed>", "token": "<sealed refresh token>"}
Secrets are sealed with the system's secret store (Windows DPAPI, Linux keyring), like the T3 sign-in, and never go into
profiles.json.

To the panel (protocol in esp/main/deck_model.h):
  AD_TODO {"i":0,"n":2,"ack":7,"at":"14:32","items":[{"id":"1a2b3c4d","t":"Pay the bill","d":20261214,"s":1,"x":1}]}
          the list in pieces that fit a panel line; "keep":1 instead of items leaves the panel's list as it is (no
          sign-in, or Google unreachable: the panel keeps showing its own copy), with "e" saying why and "auth":1 when
          only signing in helps.
From the panel: {"type":"todo","do":"done|undo|clear","id":"1a2b3c4d","n":7}. Every tick has a number; "ack" says up to
which number Google has them, and the panel sends again whatever is not acknowledged when a list arrives. Numbers start
over with each connection of the panel (attach), and the panel sends everything it still holds then.
"""
from __future__ import annotations

import hashlib
import json
import queue
import threading
import time
from pathlib import Path

import config_store
import google_tasks
import secrets_store
from platform_support import load

FILE_NAME = 'todo.local.json'
TICK_SECONDS = 0.5
POLL_SECONDS = 30          # Google is read this often while nothing happens on the panel
RETRY_SECONDS = 15         # after Google could not be reached
LOGIN_SECONDS = 600        # a sign-in left open in the browser longer than this has to be started again
MAX_ITEMS = 40             # DECK_TODO_MAX in esp/main/deck_model.h
MAX_TITLE = 120            # UTF-8 bytes; the panel keeps 127
MAX_LINE = 1050            # the panel keeps a line in an 1100-byte buffer
MAX_PIECES = 16


def handle(task_id: str) -> str:
    """The panel's short name for a Google task: eight hex digits, the same every time."""
    return hashlib.sha1(task_id.encode('utf-8')).hexdigest()[:8]


def _line(payload: dict) -> str:
    return json.dumps(payload, ensure_ascii=False, separators=(',', ':'))


def panel_items(tasks: list[dict]) -> tuple[list[dict], dict]:
    """What the panel shows from Google's tasks: the open ones in Google's order, then the done ones not yet cleared,
    most recently done first, MAX_ITEMS at most. Also the handle -> Google id map for the panel's ticks."""
    open_tasks = [task for task in tasks if task.get('status') != 'completed']
    done = sorted((task for task in tasks if task.get('status') == 'completed'), key=lambda task: str(task.get('completed', '')), reverse=True)
    items, ids = [], {}
    for task in (open_tasks + done)[:MAX_ITEMS]:
        tag = handle(str(task['id']))
        if tag in ids:
            continue  # two ids with one handle: about one in four billion; the second waits for its own day
        title, important = google_tasks.important_title(task.get('title', ''))
        if not title:
            continue  # an empty task Google's app makes while typing
        item = {'id': tag, 't': title.encode('utf-8')[:MAX_TITLE].decode('utf-8', 'ignore')}
        if task.get('status') != 'completed' and google_tasks.due_day(task):
            item['d'] = google_tasks.due_day(task)
        if important:
            item['s'] = 1
        if task.get('status') == 'completed':
            item['x'] = 1
        ids[tag] = str(task['id'])
        items.append(item)
    return items, ids


def list_lines(items: list[dict] | None, ack: int, synced: str, problem: str = '', auth: bool = False) -> list[str]:
    """The AD_TODO lines for a list (None: keep the panel's own), cut where a panel line is full."""
    extra = {'ack': ack, **({'at': synced} if synced else {}), **({'e': problem[:90]} if problem else {}), **({'auth': 1} if auth else {})}
    if items is None:
        return [_line({'i': 0, 'n': 1, 'keep': 1, **extra})]
    pieces, current = [], []
    for item in items:
        if current and len(_line({'i': 15, 'n': 16, **extra, 'items': current + [item]}).encode('utf-8')) > MAX_LINE:
            pieces.append(current)
            current = []
        current.append(item)
    pieces.append(current)
    pieces = pieces[:MAX_PIECES]
    return [_line({'i': index, 'n': len(pieces), **extra, 'items': piece}) for index, piece in enumerate(pieces)]


class TodoService:
    def __init__(self, folder: Path, log=print, fetch=google_tasks.http_fetch, clock=time.monotonic):
        self.path = Path(folder) / FILE_NAME
        self.log, self.fetch, self.clock = log, fetch, clock
        self.jobs: queue.Queue = queue.Queue(maxsize=100)
        self.stop_event = threading.Event()
        self.fresh_panel = threading.Event()  # set by attach: numbers start over and everything is sent again
        self.send_line = None                 # the panel's send_line while a panel with the to-do screen is connected
        self.thread: threading.Thread | None = None
        self.login_lock = threading.Lock()    # the editor's requests run on threads of their own
        self.pending_login: dict | None = None
        self.tasks: google_tasks.GoogleTasks | None = None
        self.ids: dict[str, str] = {}         # panel handle -> Google task id
        self.ops: list[dict] = []             # ticks from the panel not yet at Google
        self.received = 0                     # the highest tick number taken from this panel connection
        self.acked = 0                        # the highest tick number Google has
        self.read_ack = 0                     # the highest one a list read from Google already shows: what the panel hears
        self.items: list[dict] | None = None  # the last list read from Google
        self.synced = ''                      # HH:MM of that read
        self.poll_at = 0.0
        self.sent: tuple | None = None        # what the panel was sent last, to send only changes
        self.state = {'problem': '', 'auth': False, 'items': [], 'synced': ''}
        self.seen_file = self._stamp()

    # --- settings (the editor's process changes them; the host's thread sees the file change) ---------------------

    def settings(self) -> dict:
        try:
            text = self.path.read_text('utf-8')
            data = json.loads(text)
        except FileNotFoundError:
            return {}
        except (OSError, ValueError):
            return {}
        return data if isinstance(data, dict) else {}

    def _save(self, data: dict) -> None:
        config_store.write_atomic(self.path, json.dumps(data).encode('utf-8'))
        try:
            load('files').make_private(self.path)
        except OSError:
            pass  # a file system without permissions; the secrets are sealed anyway
        self.seen_file = self._stamp()

    def _stamp(self):
        try:
            info = self.path.stat()
            return info.st_mtime_ns, info.st_size
        except OSError:
            return None

    def client_id(self) -> str:
        return str(self.settings().get('client_id') or '')

    def signed_in(self) -> bool:
        return bool(self.settings().get('token'))

    def set_client(self, client_id: str, client_secret: str) -> None:
        """The user's own OAuth client from Google Cloud. A different one ends the sign-in made with the old one."""
        client_id, client_secret = google_tasks.clean_client(client_id, client_secret)
        try:
            sealed = secrets_store.protect(client_secret)
        except OSError as error:
            raise ValueError(f'The client secret could not be stored safely: {error}') from None
        with self.login_lock:
            self.pending_login = None
            data = self.settings()
            if data.get('client_id') != client_id:
                self._forget(data.get('token'))
                data = {}
            self._forget(data.get('client_secret'))
            self._save({**data, 'client_id': client_id, 'client_secret': sealed})

    def _client(self, data: dict) -> tuple[str, str]:
        secret = secrets_store.unprotect(data.get('client_secret', '')) if data.get('client_secret') else ''
        if not data.get('client_id') or not secret:
            raise ValueError('Add your Google client ID and secret first')
        return data['client_id'], secret

    def begin_login(self, redirect_uri: str) -> str:
        client_id, _ = self._client(self.settings())
        address, pending = google_tasks.begin_login(client_id, redirect_uri)
        with self.login_lock:
            self.pending_login = dict(pending, started=time.time())
        return address

    def login_waiting(self) -> bool:
        with self.login_lock:
            if self.pending_login and time.time() - self.pending_login['started'] > LOGIN_SECONDS:
                self.pending_login = None
            return self.pending_login is not None

    def cancel_login(self) -> None:
        with self.login_lock:
            self.pending_login = None

    def finish_login(self, query: str) -> None:
        """The browser came back to the editor's local address with Google's answer."""
        if not self.login_waiting():
            raise google_tasks.GoogleAuthError('The sign-in took too long or was cancelled: start it again')
        with self.login_lock:
            pending = self.pending_login
        data = self.settings()
        client_id, client_secret = self._client(data)
        token = google_tasks.finish_login(pending, client_id, client_secret, query, self.fetch)  # no lock over the network
        try:
            sealed = secrets_store.protect(token)
        except OSError as error:
            raise google_tasks.GoogleError(f'The sign-in could not be stored safely: {error}') from None
        with self.login_lock:
            if self.pending_login is not pending:
                self._forget(sealed)
                raise google_tasks.GoogleAuthError('The sign-in was cancelled: start it again')
            self.pending_login = None
            data = self.settings()
            self._forget(data.get('token'))
            self._save({**data, 'token': sealed})
        self.log('Google Tasks: signed in')

    def sign_out(self) -> None:
        with self.login_lock:
            self.pending_login = None
            data = self.settings()
            token = secrets_store.unprotect(data['token']) if data.get('token') else ''
            self._forget(data.pop('token', None))
            self._save(data)
        if token:
            google_tasks.revoke(token, self.fetch)

    @staticmethod
    def _forget(sealed) -> None:
        """Take an old secret out of the Linux keyring (a DPAPI one lives only in the file)."""
        if isinstance(sealed, str) and sealed.startswith(secrets_store.KEYRING_PREFIX) and sealed.endswith(secrets_store.SUFFIX):
            forget = getattr(load('secrets'), 'forget', None)
            if forget:
                forget(sealed[len(secrets_store.KEYRING_PREFIX):-len(secrets_store.SUFFIX)])

    # --- the panel ------------------------------------------------------------------------------------------------

    def attach(self, send_line) -> None:
        """A panel with the to-do screen connected: its tick numbers start over, and it gets the list again."""
        self.send_line = send_line
        self.fresh_panel.set()

    def detach(self) -> None:
        self.send_line = None

    def act(self, message: dict) -> None:
        """A tick from the panel (reader thread). Checked here; applied on the to-do thread."""
        if message.get('do') not in ('done', 'undo', 'clear') or type(message.get('n')) is not int or message['n'] < 1:
            return
        if message['do'] != 'clear' and not (isinstance(message.get('id'), str) and len(message['id']) == 8):
            return
        try:
            self.jobs.put_nowait({key: message[key] for key in ('do', 'id', 'n') if key in message})
        except queue.Full:
            pass  # the panel sends it again with the next list

    def status(self) -> dict:
        """For the editor's To-do page."""
        return {'client_id': self.client_id(), 'signed_in': self.signed_in(), **self.state}

    # --- the thread -----------------------------------------------------------------------------------------------

    def start(self) -> None:
        if self.thread is None:
            self.thread = threading.Thread(target=self._run, name='todo', daemon=True)
            self.thread.start()

    def stop(self, wait: float = 0.0) -> None:
        self.stop_event.set()
        thread = self.thread
        if wait and thread is not None and thread is not threading.current_thread():
            thread.join(wait)

    def _run(self) -> None:
        while not self.stop_event.is_set():
            try:
                message = self.jobs.get(timeout=TICK_SECONDS)
            except queue.Empty:
                message = None
            try:
                self.tick(message)
            except Exception as error:  # noqa: BLE001 - this thread must outlive any surprise from the network
                self.log(f'Google Tasks: {error!r}')
                self.poll_at = self.clock() + RETRY_SECONDS

    def tick(self, message: dict | None = None) -> None:
        """One step: take a tick, apply what waits, read Google when due, and send the panel what changed."""
        if self.fresh_panel.is_set():
            self.fresh_panel.clear()
            self.ops, self.received, self.acked, self.read_ack, self.sent = [], 0, 0, 0, None
        messages = [message] if message is not None else []
        while True:  # a panel back from a time without the PC sends all its ticks at once: one read for the lot
            try:
                messages.append(self.jobs.get_nowait())
            except queue.Empty:
                break
        for message in messages:
            if message['n'] > self.received:
                self.received = message['n']
                self.ops.append(message)
        stamp = self._stamp()
        if stamp != self.seen_file:  # signed in or out, or another client, from the editor
            self.seen_file = stamp
            self.tasks, self.items, self.poll_at = None, None, 0.0
        if self.tasks is None:
            self.tasks = self._make_tasks()
        if self.tasks is not None and self.items is None and self.clock() >= self.poll_at:
            self._read()  # the ticks name tasks by handle: Google's ids come from a read
        if self.tasks is not None and self.items is not None:
            changed = self._apply_ops()
            if self.tasks is not None and (changed or self.clock() >= self.poll_at):
                self._read()
        self._send()

    def _make_tasks(self) -> google_tasks.GoogleTasks | None:
        data = self.settings()
        token = secrets_store.unprotect(data['token']) if data.get('token') else ''
        try:
            client_id, secret = self._client(data)
        except ValueError:
            self._problem('Google Tasks is not set up on the PC', auth=True)
            return None
        if not token:
            self._problem('Not signed in to Google Tasks', auth=True)
            return None
        return google_tasks.GoogleTasks(client_id, secret, token, self.fetch)

    def _problem(self, text: str, auth: bool = False) -> None:
        self.state.update(problem=text, auth=auth)

    def _apply_ops(self) -> bool:
        """Send the panel's ticks to Google in order; stop at the first that cannot go yet. True when any went."""
        went = False
        while self.ops:
            op = self.ops[0]
            try:
                if op['do'] == 'clear':
                    self.tasks.clear()
                elif op.get('id') in self.ids:
                    self.tasks.set_done(self.ids[op['id']], op['do'] == 'done')
                # an id Google no longer has (deleted meanwhile): nothing to do, but it is acknowledged
            except google_tasks.GoogleAuthError as error:
                self._auth_lost(error)
                return went
            except google_tasks.GoogleError as error:
                self._problem(str(error))
                self.poll_at = self.clock() + RETRY_SECONDS
                return went
            self.ops.pop(0)
            self.acked = max(self.acked, op['n'])
            went = True
        return went

    def _auth_lost(self, error: Exception) -> None:
        self.log(f'Google Tasks: {error}')
        self.tasks = None
        self._problem(str(error), auth=True)
        self.poll_at = self.clock() + RETRY_SECONDS

    def _read(self) -> None:
        self.poll_at = self.clock() + POLL_SECONDS
        try:
            acked = self.acked
            tasks = self.tasks.tasks()
        except google_tasks.GoogleAuthError as error:
            self._auth_lost(error)
            return
        except (google_tasks.GoogleError, LookupError) as error:
            self._problem(str(error) if isinstance(error, google_tasks.GoogleError) else 'The task list is gone')
            self.poll_at = self.clock() + RETRY_SECONDS
            return
        self.items, self.ids = panel_items(tasks)
        self.read_ack = acked  # until now the panel keeps showing its ticks itself: an older list must not undo them
        self.sent = None       # and the whole list goes again, in case a piece of the last one was lost
        self.synced = time.strftime('%H:%M')
        self.state.update(problem='', auth=False, synced=self.synced,
                          items=[{key: item[key] for key in ('t', 'd', 's', 'x') if key in item} for item in self.items])

    def _send(self) -> None:
        send = self.send_line
        if send is None:
            return
        problem, auth = self.state['problem'], self.state['auth']
        # Without a list from Google (signed out, unreachable) the panel keeps its own copy and only hears why.
        items = self.items if not auth else None
        shown = (json.dumps(items), self.read_ack, problem, auth)
        if shown == self.sent:
            return
        try:
            for line in list_lines(items, self.read_ack, self.synced, problem, auth):
                send(f'AD_TODO {line}')
        except OSError:
            return  # the reader loop sees the broken link and reconnects
        self.sent = shown
