"""Local control API: lets scripts, hooks and AI tools drive the panel.

Listens on 127.0.0.1 only. Every request needs the per-run token that is written to
deck-api.local.json (readable by the same Windows user only), and browser requests
(anything with an Origin header) are rejected so a web page cannot reach it. Each token is rate-limited, and every
call that changes something is logged with the caller's grant name.
"""

import contextlib
import atexit
import hashlib
import hmac
import json
import os
import re
import secrets
import socket
import threading
import time
from platform_support import load
from action_runner import Busy
import key_grid
from dataclasses import dataclass
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

MAX_BODY = 64 * 1024
VARIABLE_NAME = re.compile(r'[A-Za-z0-9_.-]{1,64}')
MAX_VALUE = 200
# Per token: a runaway script or plugin is slowed down instead of flooding the panel's work queue.
RATE_PER_SECOND = 20
RATE_BURST = 40
# A client that sends its headers or body slowly may hold a thread only this long (seconds).
REQUEST_TIMEOUT = 10
# The whole request (headers and body) must arrive within this many seconds, however slowly the bytes trickle in.
REQUEST_DEADLINE = 15
MAX_CONNECTIONS = 64
# Calls without a valid token are logged at most this often, so a flood of them cannot push the audit trail out.
UNKNOWN_LOG_SECONDS = 10
MAX_NONCE = 128
# A message on the panel: two lines of the banner hold about this many characters; it shows for 1 to 30 seconds.
NOTIFY_LEVELS = ('info', 'ok', 'warn', 'error')
NOTIFY_MAX_TEXT = 100
NOTIFY_SECONDS = (1, 30)
NOTIFY_DEFAULT_SECONDS = 6


def proof(token: str, nonce: str) -> str:
    """What the host answers to a client's nonce: shows that the reply comes from the holder of the token.

    A process that took over the port of a crashed host can answer a request, but it cannot make this proof, so the
    permission hook never takes its "allow" for the panel's.
    """
    return hmac.new(token.encode('utf-8'), nonce.encode('utf-8'), hashlib.sha256).hexdigest()


class ApiError(ValueError):
    """A request the API rejects with HTTP 400."""


class Forbidden(ApiError):
    """A request the caller's token does not allow (HTTP 403)."""


@dataclass(frozen=True)
class Grant:
    """What one token may do: routes (None = everything), a variable-name prefix, and the two read routes."""
    name: str
    routes: frozenset | None = None
    prefix: str | None = None
    events: bool = True
    read: bool = True


def make_private(path) -> None:
    """Let only the owner read the token file: other accounts on a shared PC must not be able to drive the panel."""
    load('files').make_private(path)


def _button(data, grid=key_grid.DEFAULT) -> int:
    """The key `button` names: a slot in the panel grid (a number, or "2:7" for row 2, column 7)."""
    value = data.get('button')
    if type(value) is not int and not (isinstance(value, str) and ':' in value):  # "3" is a mistake, not a key
        raise ApiError(f'button must be a whole number from 1 to {grid.keys}, or "row:column"')
    try:
        return key_grid.parse_key(value, grid)
    except ValueError as exc:
        raise ApiError(f'button: {exc}') from None


def _grid_of(daemon):
    grid = getattr(daemon, 'grid', None)  # the panel's, or the last panel's: typed numbers count in it
    return grid if isinstance(grid, key_grid.Grid) else key_grid.DEFAULT


def variable(name, value) -> tuple:
    """The checked job that sets one variable."""
    if not isinstance(name, str) or not VARIABLE_NAME.fullmatch(name):
        raise ApiError('name must be 1-64 letters, digits, dots, dashes or underscores')
    if not isinstance(value, (str, int, float)) or isinstance(value, bool) or len(str(value)) > MAX_VALUE:
        raise ApiError(f'value must be text or a number of at most {MAX_VALUE} characters')
    return 'var', name, str(value)


def is_device_name(name) -> bool:
    return isinstance(name, str) and 0 < len(name.strip()) <= 24 and name.isprintable()


class ExclusiveServer(ThreadingHTTPServer):
    # http.server turns SO_REUSEADDR on, and on Windows that lets a second socket bind a port that is in use.
    # Port 0 never needs it; exclusive use keeps another process from taking the port over while the host runs.
    allow_reuse_address = False
    connections = threading.BoundedSemaphore(MAX_CONNECTIONS)

    def process_request(self, request, client_address):
        if not self.connections.acquire(blocking=False):  # every thread is busy: refuse instead of piling up threads
            self.shutdown_request(request)
            return
        super().process_request(request, client_address)

    def process_request_thread(self, request, client_address):
        try:
            super().process_request_thread(request, client_address)
        finally:
            self.connections.release()

    def server_bind(self):
        if hasattr(socket, 'SO_EXCLUSIVEADDRUSE'):
            self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        super().server_bind()


def write_private(path, text: str) -> None:
    """Write `text` to a file only this account can read. The file is private before the text is in it."""
    path = Path(path)
    path.write_text('', encoding='utf-8')
    make_private(path)
    path.write_text(text, encoding='utf-8')


class ControlServer:
    def __init__(self, daemon, info_path):
        self.daemon = daemon
        self.info_path = Path(info_path)
        self.token = secrets.token_urlsafe(32)
        self.grants = {self.token: Grant('owner')}
        self.grant_lock = threading.Lock()
        self.server: ThreadingHTTPServer | None = None
        self.buckets: dict[str, tuple[float, float]] = {}  # token -> (calls left, when counted)
        self.clock = time.monotonic
        self.unknown_logged, self.unknown_skipped = float('-inf'), 0
        self.routes = {'var': self.set_variable, 'vars': self.set_variables, 'press': self.press, 'page': self.show_page,
                       'state': self.set_state, 'feedback': self.feedback, 'display': self.display,
                       'notify': self.notify, 'wifi': self.wifi, 'wifi-pair': self.wifi_pair,
                       'wifi-forget': self.wifi_forget, 'wifi-clear': self.wifi_clear, 'wifi-address': self.wifi_address,
                       'wifi-server': self.wifi_server, 'wifi-scan': self.wifi_scan,
                       'discord-browse': self.discord_browse, 'run-actions': self.run_actions}

    # --- scoped tokens for plugins -----------------------------------------------------
    def add_grant(self, name, routes, prefix=None, events=False, read=False) -> str:
        token = secrets.token_urlsafe(32)
        with self.grant_lock:
            self.grants[token] = Grant(name, frozenset(routes), prefix, events, read)
        return token

    def remove_grant(self, token) -> None:
        with self.grant_lock:
            if token != self.token:
                self.grants.pop(token, None)
                self.buckets.pop(token, None)

    def grant_for(self, supplied):
        with self.grant_lock:
            found = None
            supplied = supplied.encode('utf-8', 'replace')  # compare_digest raises on non-ASCII str: answer 401 instead
            for token, grant in self.grants.items():
                if secrets.compare_digest(supplied, token.encode()):
                    found = grant
            return found

    def allow(self, token) -> bool:
        """Token bucket: RATE_BURST calls at once, then RATE_PER_SECOND."""
        now = self.clock()
        with self.grant_lock:
            left, then = self.buckets.get(token, (RATE_BURST, now))
            left = min(RATE_BURST, left + (now - then) * RATE_PER_SECOND)
            allowed = left >= 1
            self.buckets[token] = (left - 1 if allowed else left, now)
            return allowed

    def audit(self, who, method, path, code) -> None:
        # Who changed what, never the body: values and texts can hold private data. Successful variable
        # updates are skipped: the AI adapters send them every few seconds and would bury everything else.
        log = getattr(self.daemon, 'log', None)
        if not callable(log) or (path == '/v1/vars' and code < 400):
            return
        suffix = ''
        if who == 'unknown':
            now = self.clock()
            with self.grant_lock:
                if now - self.unknown_logged < UNKNOWN_LOG_SECONDS:
                    self.unknown_skipped += 1
                    return
                self.unknown_logged = now
                if self.unknown_skipped:
                    suffix, self.unknown_skipped = f' (and {self.unknown_skipped} more like it)', 0
        log(f'API {who} {method} {path} -> {code}{suffix}')

    @staticmethod
    def check_scope(grant, route, data):
        if grant.routes is not None and route not in grant.routes:
            raise Forbidden(f'This token may not use {route}')
        if grant.prefix and route in ('var', 'vars'):
            names = [data.get('name')] if route == 'var' else list(data.get('set') or {}) if isinstance(data.get('set'), dict) else []
            if any(not isinstance(name, str) or not name.startswith(grant.prefix) for name in names):
                raise Forbidden(f'Variables of this plugin must start with {grant.prefix}')

    def events(self, query, grant):
        try:
            since = int(query.get('since', ['0'])[0])
            wait = float(query.get('wait', ['0'])[0])
        except ValueError as exc:
            raise ApiError('since must be a whole number and wait a number of seconds') from exc
        plugin = None if grant.name == 'owner' else grant.name
        events, last = self.daemon.events.since(since, plugin, wait, with_last=True)
        return {'events': events, 'last': last}

    # --- request handlers: validate, then queue work for the daemon's worker thread ---
    def set_variable(self, data):
        self.daemon.submit(variable(data.get('name'), data.get('value', '')))

    def set_variables(self, data):
        # Several variables in one request, queued all-or-nothing (used by the AI tool adapters).
        values = data.get('set')
        if not isinstance(values, dict) or not 1 <= len(values) <= 20:
            raise ApiError('set must be an object with 1 to 20 variables')
        self.daemon.submit(*[variable(name, value) for name, value in values.items()])

    def press(self, data):
        button = _button(data, _grid_of(self.daemon))
        # The worker drops a press while the panel is away, so accepting it would answer OK for nothing.
        if self.daemon.panel is None or self.daemon.connection_failed.is_set():
            raise ApiError('The panel is not connected, so the key was not pressed. Check its USB cable, '
                           'or open the editor to see why it does not connect.')
        self.daemon.submit(('api-press', button))

    def show_page(self, data):
        with self.daemon.state_lock:  # the main thread may swap in a reloaded configuration meanwhile
            config, current = self.daemon.config['profiles'], self.daemon.profile
        profile = data.get('profile', current)
        if profile not in config:
            raise ApiError(f'Unknown profile: {profile}. Profiles: {", ".join(config)}')
        page = data.get('page', next(iter(config[profile]['pages'])))
        if page not in config[profile]['pages']:
            raise ApiError(f'Unknown page: {page}. Pages of {profile}: {", ".join(config[profile]["pages"])}')
        self.daemon.submit(('wake',), ('profile', profile), ('page', page))

    def set_state(self, data):
        value = data.get('state', 'next')
        if value != 'next' and (type(value) is not int or not 0 <= value <= 7):
            raise ApiError("state must be 'next' or a whole number from 0 to 7")
        self.daemon.submit(('state', _button(data, _grid_of(self.daemon)), value))

    def feedback(self, data):
        if type(data.get('ok', True)) is not bool:
            raise ApiError('ok must be true or false')
        self.daemon.submit(('feedback', _button(data, _grid_of(self.daemon)), data.get('ok', True)))

    def display(self, data):
        action = data.get('action')
        if action not in ('wake', 'dim'):
            raise ApiError("action must be 'wake' or 'dim'")
        self.daemon.submit((action,))

    def notify(self, data):
        # One line of text: a newline would end the panel's command early, and lone surrogates cannot be sent as UTF-8.
        text, level = data.get('text'), data.get('level', 'info')
        seconds = data.get('seconds', NOTIFY_DEFAULT_SECONDS)
        if not isinstance(text, str) or not text.strip() or len(text) > NOTIFY_MAX_TEXT or not text.isprintable():
            raise ApiError(f'text must be 1 to {NOTIFY_MAX_TEXT} printable characters on one line')
        if level not in NOTIFY_LEVELS:
            raise ApiError(f'level must be one of {", ".join(NOTIFY_LEVELS)}')
        if type(seconds) is not int or not NOTIFY_SECONDS[0] <= seconds <= NOTIFY_SECONDS[1]:
            raise ApiError(f'seconds must be a whole number from {NOTIFY_SECONDS[0]} to {NOTIFY_SECONDS[1]}')
        self.daemon.submit(('notify', text.strip(), level, seconds))

    # --- Wi-Fi (docs/WIFI.md): owner only, plugins never get these routes ----------------------------------------------
    def _wifi(self, call, *args):
        try:
            return call(*args)
        except (OSError, ValueError) as exc:
            raise ApiError(str(exc)) from None

    def wifi(self, data):
        return self._wifi(self.daemon.wifi_status)

    def wifi_scan(self, data):
        return self._wifi(self.daemon.wifi_scan)

    def wifi_pair(self, data):
        ssid, password, name = data.get('ssid'), data.get('password', ''), data.get('name')
        if not isinstance(ssid, str) or not 0 < len(ssid) <= 32 or not ssid.isprintable():
            raise ApiError('ssid must be the network name, 1 to 32 characters')
        if not isinstance(password, str) or len(password) > 64 or (password and len(password) < 8):
            raise ApiError('password must be empty (an open network) or 8 to 64 characters')
        if name is not None and not is_device_name(name):
            raise ApiError('name must be 1 to 24 printable characters')
        return self._wifi(self.daemon.wifi_pair, ssid, password, name.strip() if name else None)

    def wifi_forget(self, data):
        device = data.get('id')
        if device is not None and not (isinstance(device, str) and len(device) == 16
                                       and all(c in '0123456789abcdef' for c in device)):
            raise ApiError('id must be a device id from the panel\'s list (16 hex digits)')
        return self._wifi(self.daemon.wifi_forget, device)

    def wifi_clear(self, data):
        return self._wifi(self.daemon.wifi_clear)

    def wifi_address(self, data):
        address = data.get('address', '')
        if not isinstance(address, str) or len(address) > 100 or any(c.isspace() or not c.isprintable() for c in address):
            raise ApiError('address must be an IP address or a host name')
        self.daemon.link_settings().set_manual(address)
        return self._wifi(self.daemon.wifi_status)

    def wifi_server(self, data):
        name = data.get('name', 'Zima server')
        if not is_device_name(name):
            raise ApiError('name must be 1 to 24 printable characters')
        return self._wifi(self.daemon.wifi_add_server, name.strip())

    def discord_browse(self, data):
        """For the editor's channel picker: the servers, or one server's voice channels. Owner only."""
        server = data.get('server')
        if server is not None and not (isinstance(server, str) and server.isascii() and server.isdigit() and len(server) <= 20):
            raise ApiError('server must be a Discord server id')
        return self.daemon.discord.browse(server)

    def run_actions(self, data):
        """Try a key that is not saved yet: its actions run once, now. Owner only."""
        from config_check import _check_actions
        actions = data.get('actions')
        if not isinstance(actions, list) or not actions:
            raise ApiError('actions must be a list with at least one step')
        with self.daemon.state_lock:
            profiles = self.daemon.config['profiles']
            pages = profiles[self.daemon.profile]['pages']
        _check_actions(actions, pages, profiles)
        self.daemon.try_actions(actions)
        return {'ok': True}

    def snapshot(self):
        daemon = self.daemon
        # Under the daemon's locks: the worker changes these dicts while a request reads them (a dict that changes size
        # while it is copied raises), and one snapshot must not mix two pages. Actions that wait let go of state_lock.
        with daemon.state_lock:
            result = {'profile': daemon.profile, 'page': daemon.page, 'connected': daemon.panel is not None
                      and not daemon.connection_failed.is_set(), 'dimmed': daemon.dimmed, 'locked': daemon.locked,
                      'variables': dict(daemon.custom_vars), 'agents': dict(daemon.agents),
                      'profile_locked': daemon.profile_locked is True, 'grid': str(_grid_of(daemon)),
                      'profiles': {name: list(profile.get('pages', {})) for name, profile in daemon.config.get('profiles', {}).items()}}
        with daemon.slow_lock:
            slow = len(daemon.slow_running)
        result['queue'] = {'pending': daemon.jobs.qsize(), 'capacity': daemon.jobs.maxsize,
                           'dropped': daemon.dropped_jobs, 'slow_running': slow}
        return result

    # --- HTTP plumbing ---------------------------------------------------------------
    def make_handler(self):
        api = self

        class Handler(BaseHTTPRequestHandler):
            timeout = REQUEST_TIMEOUT  # a stalled client must not pin a thread forever

            def log_message(self, *_):
                pass

            def setup(self):
                super().setup()
                self.expiry = threading.Timer(REQUEST_DEADLINE, self.expire)
                self.expiry.daemon = True
                self.expiry.start()

            def expire(self):  # the timeout above counts each read: a client that trickles bytes in is cut off here
                with contextlib.suppress(OSError):
                    self.connection.shutdown(socket.SHUT_RDWR)

            def finish(self):
                self.expiry.cancel()
                super().finish()

            def reply(self, code, payload):
                if self.command != 'GET':
                    api.audit(getattr(self, 'caller', 'unknown'), self.command, urlparse(self.path).path[:64], code)
                raw = json.dumps(payload).encode('utf-8')
                self.send_response(code)
                self.send_header('Content-Type', 'application/json; charset=utf-8')
                self.send_header('Content-Length', str(len(raw)))
                self.send_header('Cache-Control', 'no-store')
                nonce = self.headers.get('X-Deck-Nonce', '')
                if getattr(self, 'token', None) and 0 < len(nonce) <= MAX_NONCE:
                    self.send_header('X-Deck-Proof', proof(self.token, nonce))
                self.end_headers()
                self.wfile.write(raw)

            def authorized(self):
                host = f'127.0.0.1:{self.server.server_port}'
                if self.headers.get('Host') != host or self.headers.get('Origin'):
                    self.reply(403, {'error': 'Forbidden'})
                    return None
                token = self.headers.get('X-Deck-Token', '')
                grant = api.grant_for(token)
                if grant is None:
                    self.reply(401, {'error': 'Invalid token'})
                    return None
                self.caller, self.token = grant.name, token
                if not api.allow(token):
                    self.reply(429, {'error': 'Too many requests', 'retry': True})
                    return None
                return grant

            def do_GET(self):
                self.expiry.cancel()  # the request has arrived: a long wait for events is the server's doing
                grant = self.authorized()
                if grant is None:
                    return
                url = urlparse(self.path)
                if url.path == '/v1/state':
                    return self.reply(200, api.snapshot()) if grant.read else self.reply(403, {'error': 'This token may not read the state'})
                if url.path == '/v1/events':
                    if not grant.events:
                        return self.reply(403, {'error': 'This token may not read events'})
                    try:
                        return self.reply(200, api.events(parse_qs(url.query), grant))
                    except ApiError as exc:
                        return self.reply(400, {'error': str(exc)})
                self.reply(404, {'error': 'Not found'})

            def drop_body(self):
                """Read what a refused request still sends. Closing before that resets the connection on Windows, and the
                caller then may not get the answer."""
                with contextlib.suppress(OSError, ValueError):
                    self.rfile.read(min(max(int(self.headers.get('Content-Length', 0)), 0), MAX_BODY))

            def do_POST(self):
                grant = self.authorized()
                if grant is None:
                    return self.drop_body()
                route = self.path.removeprefix('/v1/') if self.path.startswith('/v1/') else None
                handler = api.routes.get(route)
                if handler is None:
                    self.reply(404, {'error': 'Not found'})
                    return self.drop_body()
                try:
                    length = int(self.headers.get('Content-Length', 0))
                    if not 0 <= length <= MAX_BODY:
                        return self.reply(413, {'error': 'Request too large'})
                    body = self.rfile.read(length)
                    self.expiry.cancel()
                    data = json.loads(body or b'{}')
                    if not isinstance(data, dict):
                        raise ApiError('The body must be a JSON object')
                    api.check_scope(grant, route, data)
                    result = handler(data)
                except Busy as exc:
                    return self.reply(503, {'error': str(exc), 'retry': True})
                except Forbidden as exc:
                    return self.reply(403, {'error': str(exc)})
                except (ValueError, TypeError) as exc:
                    return self.reply(400, {'error': str(exc)})
                except Exception as exc:  # a bug in a route: answer, and leave a line to find it by
                    api.daemon.log(f'Control API: {route} failed: {exc!r}')
                    return self.reply(500, {'error': 'The host could not do that. The host log says why.'})
                self.reply(200, result if isinstance(result, dict) else {'ok': True, 'queued': True})

        return Handler

    def start(self):
        self.server = ExclusiveServer(('127.0.0.1', 0), self.make_handler())
        self.server.daemon_threads = True
        self.server.handle_error = lambda request, client_address: None  # a client that hangs up is not an error
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        info = {'pid': os.getpid(), 'port': self.server.server_port, 'token': self.token}
        temporary = self.info_path.with_suffix('.tmp')
        write_private(temporary, json.dumps(info))
        os.replace(temporary, self.info_path)
        atexit.register(self.remove_own_info)  # a normal exit without stop() leaves no stale file

    def remove_own_info(self):
        with contextlib.suppress(OSError, ValueError, AttributeError):
            if json.loads(self.info_path.read_text(encoding='utf-8')).get('pid') == os.getpid():
                self.info_path.unlink()

    def stop(self):
        if self.server is not None:
            self.server.shutdown()
            self.server.server_close()
            self.server = None
        self.info_path.unlink(missing_ok=True)
