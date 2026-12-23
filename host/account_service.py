"""What the services behind a panel screen share when the user signs in to an account (Google Tasks, Spotify): the
settings file with sealed secrets, the sign-in that waits for the browser, and a thread that talks to the account and the
panel. The editor's process writes the file; the host's thread sees it change.
"""
from __future__ import annotations

import json
import queue
import threading
import time
from pathlib import Path

import config_store
import secrets_store
from platform_support import load

LOGIN_SECONDS = 600      # a sign-in left open in the browser longer than this has to be started again
RETRY_SECONDS = 15       # after the account could not be reached


class AccountService:
    NAME = ''       # in the log
    FILE_NAME = ''  # beside the profiles; *.local.json stays out of Git and exports
    TICK_SECONDS = 0.5

    def __init__(self, folder: Path, log, fetch, clock=time.monotonic):
        self.path = Path(folder) / self.FILE_NAME
        self.log, self.fetch, self.clock = log, fetch, clock
        self.jobs: queue.Queue = queue.Queue(maxsize=100)
        self.stop_event = threading.Event()
        self.fresh_panel = threading.Event()  # set by attach: the panel knows nothing yet
        self.send_line = None                 # the panel's send_line while a panel with this screen is connected
        self.thread: threading.Thread | None = None
        self.login_lock = threading.Lock()    # the editor's requests run on threads of their own
        self.pending_login: dict | None = None
        self.poll_at = 0.0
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

    def login_waiting(self) -> bool:
        with self.login_lock:
            if self.pending_login and time.time() - self.pending_login['started'] > LOGIN_SECONDS:
                self.pending_login = None
            return self.pending_login is not None

    def cancel_login(self) -> None:
        with self.login_lock:
            self.pending_login = None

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

    def start(self) -> None:
        if self.thread is None:
            self.thread = threading.Thread(target=self._run, name=self.FILE_NAME.split('.')[0], daemon=True)
            self.thread.start()

    def stop(self, wait: float = 0.0) -> None:
        self.stop_event.set()
        thread = self.thread
        if wait and thread is not None and thread is not threading.current_thread():
            thread.join(wait)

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
                self.poll_at = self.clock() + RETRY_SECONDS

    def tick(self, message: dict | None = None) -> None:
        raise NotImplementedError
