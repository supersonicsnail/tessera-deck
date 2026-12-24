"""What the services behind a panel screen share when the user signs in to an account (Google Tasks, Spotify, T3 Code):
the settings file with sealed secrets, the sign-in that waits for the browser, a thread that talks to the account and the
panel, and lines cut to what the panel takes. The editor's process writes the file; the host's thread sees it change.
"""
from __future__ import annotations

import base64
import hashlib
import json
import queue
import secrets
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

import config_store
import secrets_store
from platform_support import load

LOGIN_SECONDS = 600      # a sign-in left open in the browser longer than this has to be started again
RETRY_SECONDS = 15       # after the account could not be reached
MAX_WAIT = 900           # the longest pause an account's Retry-After gets: a wrong one must not end the screen for days
MAX_LINE = 1050          # bytes: the panel keeps a line in an 1100-byte buffer


def save_private(path: Path, data: dict) -> None:
    """In one step, so nobody reads half a file, and private to this account (an ACL on Windows)."""
    config_store.write_atomic(path, json.dumps(data).encode('utf-8'))
    try:
        load('files').make_private(path)
    except OSError:
        pass  # a file system without permissions; the secrets are sealed anyway


# --- lines for the panel ----------------------------------------------------------------------------------------------

def panel_line(payload: dict, ascii_only: bool = False) -> str:
    return json.dumps(payload, ensure_ascii=ascii_only, separators=(',', ':'))


def fit_line(sizes, build, limit: int = MAX_LINE) -> str:
    """The first `build(size)` within `limit` bytes; the last one even when it is longer. Escaped or non-Latin text takes
    up to twelve bytes a character: shorter text beats a line the panel refuses."""
    for size in sizes:
        line = build(size)
        if len(line.encode('utf-8')) <= limit:
            break
    return line


# --- the sign-in in the browser (OAuth with PKCE) -----------------------------------------------------------------------

def start_oauth(page: str, client_id: str, redirect_uri: str, scope: str, **extra) -> tuple[str, dict]:
    """The address to open in the browser, and what finishing the sign-in needs to check and complete the answer."""
    verifier, state = secrets.token_urlsafe(64), secrets.token_urlsafe(24)
    challenge = base64.urlsafe_b64encode(hashlib.sha256(verifier.encode('ascii')).digest()).rstrip(b'=').decode('ascii')
    query = {'client_id': client_id, 'redirect_uri': redirect_uri, 'response_type': 'code', 'scope': scope, 'state': state,
             'code_challenge': challenge, 'code_challenge_method': 'S256', **extra}
    return f'{page}?{urllib.parse.urlencode(query)}', {'verifier': verifier, 'state': state, 'redirect_uri': redirect_uri}


def oauth_answer(pending: dict, query: str) -> dict | None:
    """The fields of the browser's answer; None when it does not belong to the sign-in that waits."""
    fields = {name: values[0] for name, values in urllib.parse.parse_qs(query.lstrip('?')).items()}
    if pending and secrets.compare_digest(fields.get('state', '').encode('utf-8'), pending.get('state', '').encode('utf-8')):
        return fields
    return None


def http_request(name: str, error_type, timeout: float, method: str, url: str, body=None, headers=None) -> tuple[int, bytes, dict]:
    """One HTTPS request: (status, body, headers). Network trouble raises `error_type`."""
    request = urllib.request.Request(url, data=body, method=method, headers=headers or {})
    try:
        with urllib.request.urlopen(request, timeout=timeout) as response:  # noqa: S310 - the services' fixed https addresses
            return response.status, response.read(), dict(response.headers)
    except urllib.error.HTTPError as error:
        return error.code, error.read(), dict(error.headers or {})
    except (urllib.error.URLError, OSError, ValueError) as error:
        raise error_type(f'{name} could not be reached: {getattr(error, "reason", error)}') from None


def retry_after(headers: dict, default: float) -> float:
    """The seconds an account asks to wait: its Retry-After, 1 to MAX_WAIT. `default` without one, or when it is a date."""
    asked = next((str(value).strip() for key, value in headers.items() if key.lower() == 'retry-after'), '')
    return min(MAX_WAIT, max(1.0, float(asked) if asked.isdecimal() else default))


def json_answer(raw: bytes, kinds=dict):
    """The JSON in an answer, or {} when it is none or not one of `kinds`."""
    try:
        data = json.loads(raw.decode('utf-8') or '{}')
    except ValueError:
        return {}
    return data if isinstance(data, kinds) else {}


class AccountService:
    NAME = ''       # in the log
    FILE_NAME = ''  # beside the profiles; *.local.json stays out of Git and exports
    TICK_SECONDS = 0.5
    QUEUE_SIZE = 100
    Error: type[Exception] = RuntimeError      # what a refused or unreachable account raises
    AuthError: type[Exception] = RuntimeError  # when only signing in again helps
    TOO_LATE = 'The sign-in took too long or was cancelled: start it again'
    CANCELLED = 'The sign-in was cancelled: start it again'

    def __init__(self, folder: Path, log, fetch=None, clock=time.monotonic):
        self.path = Path(folder) / self.FILE_NAME
        self.log, self.fetch, self.clock = log, fetch, clock
        self.jobs: queue.Queue = queue.Queue(maxsize=self.QUEUE_SIZE)
        self.stop_event = threading.Event()
        self.fresh_panel = threading.Event()  # set by attach: the panel knows nothing yet
        self.send_line = None                 # the panel's send_line while a panel with this screen is connected
        self.thread: threading.Thread | None = None
        self.login_lock = threading.Lock()    # the editor's requests run on threads of their own
        self.pending_login: dict | None = None
        self.poll_at = 0.0
        self.state: dict = {}                 # what the editor and the widgets show
        self.seen_file = self._stamp()

    # --- settings (the editor's process changes them; the host's thread sees the file change) ---------------------

    def settings(self) -> dict:
        try:
            return self._read()
        except (OSError, ValueError):
            return {}

    def _read(self) -> dict:
        """{} when there is no file. OSError or ValueError while it is being replaced or scanned (Windows)."""
        try:
            data = json.loads(self.path.read_text('utf-8'))
        except FileNotFoundError:
            return {}
        return data if isinstance(data, dict) else {}

    def _save(self, data: dict) -> None:
        save_private(self.path, data)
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

    def status(self) -> dict:
        """For the editor's page of this account."""
        return {'client_id': self.client_id(), 'signed_in': self.signed_in(), **self.state}

    def _save_client(self, client_id: str, **secret) -> None:
        """The user's own app at the service. A sign-in belongs to the app it was made with: another one ends it."""
        with self.login_lock:
            self.pending_login = None
            data = self.settings()
            if data.get('client_id') != client_id:
                self._forget(data.get('token'))
                data = {}
            for name in secret:
                self._forget(data.get(name))
            self._save({**data, 'client_id': client_id, **secret})

    # --- the sign-in ------------------------------------------------------------------------------------------------

    def _open_login(self, address: str, pending: dict) -> str:
        with self.login_lock:
            self.pending_login = dict(pending, started=time.time())
        return address

    def _waiting_login(self) -> dict | None:
        """The sign-in that was started and can still be finished; an old one is dropped."""
        with self.login_lock:
            if self.pending_login and time.time() - self.pending_login['started'] > LOGIN_SECONDS:
                self.pending_login = None
            return self.pending_login

    def login_waiting(self) -> bool:
        return self._waiting_login() is not None

    def cancel_login(self) -> None:
        with self.login_lock:
            self.pending_login = None

    def _finish_login(self, exchange) -> None:
        """`exchange(pending)` trades the browser's answer for (token, more settings) at the account."""
        pending = self._waiting_login()
        if pending is None:
            raise self.AuthError(self.TOO_LATE)
        token, extra = exchange(pending)  # a network call: no lock is held over it
        self._keep_token(token, pending, **extra)
        self.log(f'{self.NAME}: signed in')

    def _keep_token(self, token: str, pending: dict | None = None, **extra) -> None:
        """Seal and save a token. With `pending`, only while that sign-in still waits."""
        try:
            sealed = secrets_store.protect(token)
        except OSError as error:  # Linux without a running keyring: nothing is stored in plain text
            raise self.Error(f'The sign-in could not be stored safely: {error}') from None
        with self.login_lock:
            if pending is not None and self.pending_login is not pending:  # cancelled or signed out meanwhile
                self._forget(sealed)
                raise self.AuthError(self.CANCELLED)
            self.pending_login = None
            data = self.settings()
            self._forget(data.get('token'))
            self._save({**data, 'token': sealed, **extra})

    def sign_out(self) -> None:
        with self.login_lock:
            self._clear_login_locked(self.settings())

    def _clear_login_locked(self, data: dict) -> None:
        """Remove the sign-in from the same settings snapshot the caller read under login_lock."""
        self.pending_login = None
        self._forget(data.pop('token', None))
        data.pop('expires_at', None)
        self._save(data)

    @staticmethod
    def _forget(sealed) -> None:
        """Take an old secret out of the Linux keyring (a DPAPI one lives only in the file)."""
        if isinstance(sealed, str) and sealed.startswith(secrets_store.KEYRING_PREFIX) and sealed.endswith(secrets_store.SUFFIX):
            forget = getattr(load('secrets'), 'forget', None)
            if forget:
                forget(sealed[len(secrets_store.KEYRING_PREFIX):-len(secrets_store.SUFFIX)])

    # --- the panel and the thread -----------------------------------------------------------------------------------

    def attach(self, send_line) -> None:
        """A panel with this screen connected: it gets everything again."""
        self.send_line = send_line
        self.fresh_panel.set()

    def detach(self) -> None:
        self.send_line = None

    def _queue(self, message: dict) -> None:
        try:
            self.jobs.put_nowait(message)
        except queue.Full:
            pass  # a flood of taps: the panel is sent what is real on the next tick anyway

    def start(self) -> None:
        if self.thread is None:
            self.thread = threading.Thread(target=self._run, name=self.FILE_NAME.split('.')[0], daemon=True)
            self.thread.start()

    def stop(self, wait: float = 0.0) -> None:
        self.stop_event.set()
        thread = self.thread
        if wait and thread is not None and thread is not threading.current_thread():
            thread.join(wait)  # a network call in flight ends by its own timeout; the thread is a daemon either way

    def _run(self) -> None:
        while not self.stop_event.is_set():
            try:
                message = self.jobs.get(timeout=self.TICK_SECONDS)
            except queue.Empty:
                message = None
            try:
                self.tick(message)
            except Exception as error:  # noqa: BLE001 - this thread must outlive any surprise from the network
                self.log(f'{self.NAME}: {error!r}')
                self._pause_after_error()

    def _pause_after_error(self) -> None:
        self.poll_at = self.clock() + RETRY_SECONDS

    def tick(self, message: dict | None = None) -> None:
        raise NotImplementedError
