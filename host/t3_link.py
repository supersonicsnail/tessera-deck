"""The T3 screen: T3 Code's threads on the panel, read from T3 Code's MCP endpoint.

T3 Code (`t3 serve`, usually on the home server) already offers outside clients what the screen needs: the thread
list, a thread's latest messages, the questions an agent is waiting on, and ways to answer, message, stop and start
threads. This module is the only place that talks to it. It turns what T3 says into small panel lines:

  AD_T3 {"t3":[lane,...]}           at most MAX_LANES threads: waiting first, then working, then recently finished
  AD_T3_DETAIL {...}                the thread the panel opened: its question(s) with options, quick replies
  AD_T3_TEXT {"id":..,"i":n,"n":N,"t":..}   the opened thread's latest message, in pieces that fit a panel line

The panel answers with {"type":"t3","do":"open|close|answer|reply|stop","id":handle,...}. Handles are short and
stable (T3's ids are too long for the panel), and the panel never sees a request id: an answer names the thread and
the option picked plus a short key for the displayed request. The bridge checks it against the live request.

The MCP endpoint takes OAuth tokens only (authorization code with PKCE; `t3 auth session issue` tokens are refused),
so signing in is a one-time approval in T3 Code: see `begin_login` and `finish_login`.

The optional prompt feed uses the app WebSocket and a separate app session. MCP tokens cannot access /ws.
"""
from __future__ import annotations

import base64
import hashlib
import json
import secrets
import subprocess
from pathlib import Path
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
import zlib
from datetime import datetime, timedelta, timezone

import secrets_store

MAX_LANES = 6               # DECK_T3_MAX in esp/main/deck_model.h
RECENT_SECONDS = 3 * 3600   # a finished thread stays on the screen this long
MAX_REPLY = 64 * 1024       # register and token answers are a few hundred bytes
MAX_REDIRECT = 4096         # the address the browser lands on after approving, pasted by the user
MAX_LINE = 1050             # the panel keeps a line in an 1100-byte buffer
MAX_QUESTIONS = 3           # DECK_T3_QUESTIONS_MAX
MAX_OPTIONS = 4             # DECK_T3_OPTIONS_MAX
TEXT_CHUNK = 700            # characters of message text per AD_T3_TEXT line (escaping can grow it)
TEXT_MAX = 6000             # the longest message the panel scrolls through; longer ones end with a note
SNOOZES = {'1h': 3600, '3h': 3 * 3600}  # and 'morning': the next 9:00 on the host's clock
MORNING_HOUR = 9
LIST_EVERY = 2.0            # seconds between thread-list polls
WAITING_EVERY = 3.0         # seconds between pending-question checks of one working thread
WORKING = ('running', 'starting', 'preparing', 'queued')
STATES = {'waiting': 'w', 'working': 'r', 'done': 'd', 'failed': 'f', 'stopped': 's', 'idle': 'i'}
PROTOCOL_VERSION = '2025-06-18'


class T3Error(RuntimeError):
    """T3 Code refused a call or could not be reached."""


class T3AuthError(T3Error):
    """The token is missing, expired or revoked: the user has to approve Tessera in T3 Code again."""


def handle(thread_id: str) -> str:
    """A short, stable name for a thread that fits the panel's id field."""
    return f'{zlib.crc32(thread_id.encode()):08x}'


def _clip(text, size: int) -> str:
    text = ' '.join(str(text or '').split())
    if size <= 1:
        return ''
    return text if len(text) <= size else text[:size - 1].rstrip() + '…'


def _line(payload: dict) -> str:
    return json.dumps(payload, ensure_ascii=True, separators=(',', ':'))


def _when(stamp: str) -> float:
    try:
        return datetime.fromisoformat(stamp.replace('Z', '+00:00')).timestamp()
    except (AttributeError, ValueError):
        return 0.0


def _clock(stamp: float) -> str:
    return datetime.fromtimestamp(stamp).strftime('%H:%M') if stamp else ''


# --- the MCP client ------------------------------------------------------------------------------------------------

class McpClient:
    """JSON-RPC over MCP's streamable HTTP transport: one POST per call, a JSON or event-stream reply."""

    def __init__(self, url: str, token: str, timeout: float = 15.0, opener=None):
        self.url, self.token, self.timeout = url, token, timeout
        self.session = ''
        self._ids = 0
        self._lock = threading.Lock()
        self._open = opener or urllib.request.urlopen

    def _post(self, payload: dict) -> dict | None:
        headers = {'Content-Type': 'application/json', 'Accept': 'application/json, text/event-stream',
                   'Authorization': f'Bearer {self.token}', 'MCP-Protocol-Version': PROTOCOL_VERSION}
        if self.session:
            headers['Mcp-Session-Id'] = self.session
        request = urllib.request.Request(self.url, json.dumps(payload).encode(), headers, method='POST')
        try:
            with self._open(request, timeout=self.timeout) as reply:
                self.session = reply.headers.get('Mcp-Session-Id') or self.session
                kind = reply.headers.get('Content-Type', '')
                body = reply.read().decode('utf-8', 'replace')
        except urllib.error.HTTPError as error:
            if error.code in (401, 403):
                raise T3AuthError('T3 Code needs Tessera approved again') from None
            if error.code == 404 and self.session:  # the server forgot the session (it restarted)
                self.session = ''
                raise _SessionLost() from None
            raise T3Error(f'T3 Code answered {error.code}') from None
        except (urllib.error.URLError, OSError, TimeoutError) as error:
            raise T3Error(f'T3 Code is unreachable: {getattr(error, "reason", error)}') from None
        if 'id' not in payload or not body.strip():
            return None
        return _reply_for(body, kind, payload['id'])

    def _rpc(self, method: str, params: dict) -> dict:
        self._ids += 1
        reply = self._post({'jsonrpc': '2.0', 'id': self._ids, 'method': method, 'params': params})
        if reply is None:
            raise T3Error(f'T3 Code gave no answer to {method}')
        if 'error' in reply:
            raise T3Error(str(reply['error'].get('message', reply['error'])))
        return reply.get('result') or {}

    def _start(self) -> None:
        self._rpc('initialize', {'protocolVersion': PROTOCOL_VERSION, 'capabilities': {},
                                 'clientInfo': {'name': 'tessera', 'version': '1'}})
        self._post({'jsonrpc': '2.0', 'method': 'notifications/initialized'})

    def call(self, tool: str, arguments: dict) -> dict:
        """Run one T3 tool and return its result as data."""
        with self._lock:
            for attempt in (0, 1):
                try:
                    if not self.session:
                        self._start()
                    result = self._rpc('tools/call', {'name': tool, 'arguments': arguments})
                    break
                except _SessionLost:
                    if attempt:
                        raise T3Error('T3 Code keeps dropping the session') from None
        return _tool_data(tool, result)


class _SessionLost(Exception):
    pass


def _reply_for(body: str, kind: str, wanted) -> dict | None:
    """The JSON-RPC reply with id `wanted`, from a plain JSON body or from server-sent events."""
    if 'text/event-stream' not in kind:
        try:
            message = json.loads(body)
        except ValueError:
            raise T3Error('T3 Code sent something that is not JSON') from None
        messages = message if isinstance(message, list) else [message]
    else:
        messages, data = [], []
        for raw in body.splitlines() + ['']:
            if raw.startswith('data:'):
                data.append(raw[5:].lstrip())
            elif not raw.strip() and data:
                try:
                    messages.append(json.loads('\n'.join(data)))
                except ValueError:
                    pass
                data = []
    return next((m for m in messages if isinstance(m, dict) and m.get('id') == wanted), None)


def _tool_data(tool: str, result: dict) -> dict:
    texts = [part.get('text', '') for part in result.get('content') or [] if part.get('type') == 'text']
    if result.get('isError'):
        raise T3Error(_clip(' '.join(texts) or f'{tool} failed', 200))
    if isinstance(result.get('structuredContent'), dict):
        return result['structuredContent']
    for text in texts:
        try:
            data = json.loads(text)
        except ValueError:
            continue
        if isinstance(data, dict):
            return data
    return {}


# --- signing in (once) ---------------------------------------------------------------------------------------------

def begin_login(base_url: str, redirect_uri: str, opener=None) -> tuple[str, dict]:
    """Register Tessera with T3 Code and return (the page to approve it on, what finish_login needs)."""
    base = base_url.rstrip('/')
    open_ = opener or urllib.request.urlopen
    body = json.dumps({'client_name': 'Tessera panel', 'redirect_uris': [redirect_uri],
                       'grant_types': ['authorization_code'], 'response_types': ['code'],
                       'token_endpoint_auth_method': 'none'}).encode()
    request = urllib.request.Request(f'{base}/oauth/mcp/register', body, {'Content-Type': 'application/json'})
    try:
        with open_(request, timeout=15) as reply:
            client_id = json.loads(reply.read(MAX_REPLY))['client_id']
    except urllib.error.HTTPError as error:
        raise T3Error(f'T3 Code refused to register Tessera ({error.code}). Is this the T3 Code address?') from None
    except (urllib.error.URLError, OSError) as error:
        raise T3Error(f'T3 Code could not be reached at {base}: {getattr(error, "reason", error)}') from None
    except (ValueError, KeyError, TypeError):
        raise T3Error(f'{base} did not answer like T3 Code. Check the address.') from None
    verifier = secrets.token_urlsafe(48)
    challenge = base64.urlsafe_b64encode(hashlib.sha256(verifier.encode()).digest()).rstrip(b'=').decode()
    state = secrets.token_urlsafe(16)
    query = urllib.parse.urlencode({'response_type': 'code', 'client_id': client_id, 'redirect_uri': redirect_uri,
                                    'code_challenge': challenge, 'code_challenge_method': 'S256',
                                    'scope': 'orchestration:read orchestration:operate', 'state': state})
    return f'{base}/oauth/mcp/authorize?{query}', {'base': base, 'client_id': client_id, 'verifier': verifier,
                                                   'state': state, 'redirect_uri': redirect_uri}


def finish_login(pending: dict, redirected_to: str, opener=None) -> dict:
    """Trade the code in the address T3 Code sent the browser to for a token: {'token', 'expires_at'}."""
    redirected_to = str(redirected_to or '').strip()
    if not redirected_to or len(redirected_to) > MAX_REDIRECT:
        raise T3AuthError('Paste the whole address from the browser after approving')
    landed, expected = urllib.parse.urlsplit(redirected_to), urllib.parse.urlsplit(pending['redirect_uri'])
    if (landed.scheme, landed.netloc, landed.path) != (expected.scheme, expected.netloc, expected.path):
        raise T3AuthError('That is not the address T3 Code sent the browser to; paste the one shown after approving')
    query = urllib.parse.parse_qs(landed.query)
    if not secrets.compare_digest(query.get('state', [''])[0].encode(), str(pending['state']).encode()):
        raise T3AuthError('That approval belongs to a different sign-in; start again')
    if 'code' not in query:
        raise T3AuthError(query.get('error_description', query.get('error', ['T3 Code did not approve']))[0])
    body = urllib.parse.urlencode({'grant_type': 'authorization_code', 'code': query['code'][0],
                                   'redirect_uri': pending['redirect_uri'], 'client_id': pending['client_id'],
                                   'code_verifier': pending['verifier']}).encode()
    request = urllib.request.Request(f"{pending['base']}/oauth/mcp/token", body,
                                     {'Content-Type': 'application/x-www-form-urlencoded'})
    try:
        with (opener or urllib.request.urlopen)(request, timeout=15) as reply:
            token = json.loads(reply.read(MAX_REPLY))
    except urllib.error.HTTPError as error:
        raise T3AuthError(f'T3 Code refused the sign-in ({error.code}); start again') from None
    except (urllib.error.URLError, OSError) as error:
        raise T3Error(f'T3 Code could not be reached: {getattr(error, "reason", error)}') from None
    except ValueError:
        raise T3Error('T3 Code sent an answer Tessera does not understand') from None
    if not isinstance(token, dict) or not isinstance(token.get('access_token'), str) or not token['access_token']:
        raise T3Error('T3 Code sent no sign-in token')
    if secrets_store.is_sealed(token['access_token']) or len(token['access_token']) > 8192:
        raise T3Error('T3 Code sent a sign-in token Tessera does not accept')  # it would pass sealing unsealed
    lifetime = token.get('expires_in')
    return {'token': token['access_token'],
            'expires_at': time.time() + lifetime if isinstance(lifetime, (int, float)) else None}


# --- what the panel shows ------------------------------------------------------------------------------------------

def thread_state(thread: dict, waiting: bool) -> str:
    status = thread.get('status')
    if status in WORKING:
        return 'waiting' if waiting else 'working'
    return {'completed': 'done', 'failed': 'failed', 'interrupted': 'stopped', 'cancelled': 'stopped',
            'rolled_back': 'stopped'}.get(status, 'idle')


def pick_threads(threads: list[dict], waiting: set[str], now: float) -> list[dict]:
    """The threads the screen shows: top-level ones that work, wait or finished lately; waiting ones first."""
    shown = []
    for thread in threads:
        if thread.get('parentThreadId') or thread.get('archived'):
            continue  # subagents and delegates belong to their parent's lane
        state = thread_state(thread, thread['threadId'] in waiting)
        if thread.get('snoozed') or (thread.get('settled') and state not in ('waiting', 'working')):
            continue  # put away in T3 Code, or from the panel's Settle and Snooze; T3 settles a working one at its turn's end
        if state not in ('waiting', 'working') and now - _when(thread.get('updatedAt', '')) > RECENT_SECONDS:
            continue
        shown.append((state, thread))
    order = {'waiting': 0, 'working': 1}
    shown.sort(key=lambda pair: (order.get(pair[0], 2), -_when(pair[1].get('updatedAt', ''))))
    return [dict(thread, _state=state) for state, thread in shown[:MAX_LANES]]


def lanes_payload(threads: list[dict], projects: dict, activity: dict) -> str:
    """AD_T3: one lane per shown thread. `activity` maps a thread id to its latest line of work."""
    lanes = []
    for thread in threads:
        state = thread['_state']
        stamp = _when(thread.get('updatedAt', ''))
        lane = {'id': handle(thread['threadId']), 'n': _clip(thread.get('title') or 'Untitled', 48),
                'p': _clip(projects.get(thread.get('projectId'), ''), 24), 's': STATES[state],
                'x': _clip(activity.get(thread['threadId'], ''), 72)}
        if stamp:
            lane['at'] = _clock(stamp)
        lanes.append(lane)
    line = _line({'t3': lanes})
    for size in (36, 16, 0):  # long non-ASCII text escapes to six bytes a character: shorten rather than be refused
        if len(line) <= MAX_LINE:
            break
        for lane in lanes:
            lane['x'], lane['n'] = _clip(lane['x'], size), _clip(lane['n'], max(size, 12))
        line = _line({'t3': lanes})
    return line


def snooze_until(choice: str, now: float) -> str | None:
    """The ISO time a panel snooze choice ends: '1h', '3h' or 'morning' (the next 9:00 here). None: unknown."""
    if choice in SNOOZES:
        end = now + SNOOZES[choice]
    elif choice == 'morning':
        local = datetime.fromtimestamp(now).astimezone()
        morning = local.replace(hour=MORNING_HOUR, minute=0, second=0, microsecond=0)
        end = (morning if morning > local else morning + timedelta(days=1)).timestamp()
    else:
        return None
    return datetime.fromtimestamp(end, timezone.utc).strftime('%Y-%m-%dT%H:%M:%S.000Z')


def tap_key(value) -> str:
    # Six bytes fit even with three sets of four picks in the panel's 96-byte outgoing line.
    identity = json.dumps(value, sort_keys=True).encode()
    return base64.urlsafe_b64encode(hashlib.sha256(identity).digest()[:6]).decode()


def request_key(request: dict) -> str:
    return tap_key([request['requestId'], request['questions']])


def detail_payload(thread: dict, projects: dict, request: dict | None, suggestion: str = '') -> str:
    """AD_T3_DETAIL: the opened thread, its waiting question(s) and T3's suggested next message, if it has one."""
    payload = {'id': handle(thread['threadId']), 'n': _clip(thread.get('title') or 'Untitled', 60),
               'p': _clip(projects.get(thread.get('projectId'), ''), 24), 's': STATES[thread['_state']],
               'r': [_clip(suggestion, 150)] if suggestion.strip() else []}
    questions = []
    for question in (request or {}).get('questions', [])[:MAX_QUESTIONS]:
        questions.append({'h': _clip(question.get('header', ''), 16), 't': _clip(question.get('question', ''), 140),
                          'o': [_clip(option.get('label', ''), 28) for option in question.get('options', [])[:MAX_OPTIONS]],
                          **({'m': 1} if question.get('multiSelect') else {})})
    if questions:
        payload['q'] = questions
        payload['k'] = request_key(request)
    elif payload['r']:
        payload['k'] = tap_key(suggestion)
    line = _line(payload)
    # Non-ASCII text escapes to six bytes a character (twelve for an emoji): shorten step by step rather than send
    # a line the panel refuses, which would leave the opened thread on "Loading" for good.
    for text, label, title in ((80, 16, 60), (40, 16, 40), (16, 10, 24), (8, 6, 12), (4, 3, 8)):
        if len(line) <= MAX_LINE:
            break
        payload['n'], payload['p'] = _clip(payload['n'], title), _clip(payload['p'], min(title, 24))
        payload['r'] = [_clip(reply, title) for reply in payload['r']]
        for question in questions:
            question['t'], question['h'] = _clip(question['t'], text), _clip(question['h'], min(text, 16))
            question['o'] = [_clip(option, label) for option in question['o']]
        line = _line(payload)
    return line


def text_payloads(thread_id: str, text: str) -> list[str]:
    """AD_T3_TEXT lines carrying the latest message, cut where a panel line still holds the escaped piece."""
    text = (text or '').strip()
    if len(text) > TEXT_MAX:
        text = text[:TEXT_MAX].rstrip() + '\n\n… the rest is in T3 Code'
    pieces, rest = [], text
    while rest:
        size = TEXT_CHUNK
        while size > 40 and len(_line({'t': rest[:size]})) > MAX_LINE - 60:
            size -= 40
        pieces.append(rest[:size])
        rest = rest[size:]
    pieces = pieces or ['']
    tag = handle(thread_id)
    return [_line({'id': tag, 'i': index, 'n': len(pieces), 't': piece}) for index, piece in enumerate(pieces)]


def image_payloads(tid: str, text: str, width: int):
    """Optional local renderer. Each four base64 characters encode a run (count, RGB565 high, low)."""
    script = Path(__file__).with_name('t3_render') / 'render.mjs'
    if not text or not 256 <= width <= 1024 or not script.is_file():
        return
    try:
        result = subprocess.run(['node', str(script), str(width)], input=text[:TEXT_MAX].encode(),
                                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=15, check=True)
        height, data = result.stdout.decode('ascii').split(':', 1)
        height = int(height)
        if not 1 <= height <= 4800 or not 0 < len(data) <= 1048576 or len(data) % 4:
            return
        runs = base64.b64decode(data, validate=True)
        if not all(runs[::3]) or sum(runs[::3]) != width * height:
            return
    except (OSError, ValueError, subprocess.SubprocessError):
        return  # plain text was sent first
    for offset in range(0, len(data), 960):
        yield _line({'id': handle(tid), 'w': width, 'h': height, 'i': offset, 'n': len(data),
                     'd': data[offset:offset + 960]})


def latest_text(items: list[dict]) -> str:
    """The newest agent message's text in a t3_thread_read answer."""
    for item in sorted(items or [], key=lambda item: item.get('position', 0), reverse=True):
        if item.get('type') == 'assistant_message' and item.get('createdBy') == 'agent' and item.get('text'):
            return item['text']
    return ''


def first_line(text: str) -> str:
    for line in (text or '').splitlines():
        line = line.strip().strip('*#>-` ').strip()
        if line:
            return line
    return ''


def answers_for(request: dict, picks: list) -> dict:
    """T3's answers object for the option(s) picked on the panel: {question id: label or [labels]}."""
    answers = {}
    for index, question in enumerate(request.get('questions', [])[:MAX_QUESTIONS]):
        options = [option.get('label', '') for option in question.get('options', [])]
        pick = picks[index] if index < len(picks) else None
        chosen = [options[i] for i in (pick if isinstance(pick, list) else [pick])
                  if isinstance(i, int) and not isinstance(i, bool) and 0 <= i < len(options)]
        if not chosen:
            raise ValueError(f'no option picked for question {index + 1}')
        key = question.get('id') or question.get('question', '')
        answers[key] = chosen if question.get('multiSelect') else chosen[0]
    if not answers:
        raise ValueError('the thread has no question waiting')
    return answers


# --- the link: polling T3 and acting for the panel -----------------------------------------------------------------

class PromptFeed:
    """One Effect RPC stream for the open thread. The app session is scoped to its configured server."""

    def __init__(self, server: str, token: str):
        self.url = 'ws' + server[4:] + '/ws?orchestrationProtocol=2'
        self.token = token
        self.thread_id = ''
        self.stop = threading.Event()
        self.latest = {}

    def watch(self, tid: str) -> str:
        if tid != self.thread_id:
            self.stop.set()
            # Each worker owns a distinct mailbox. A late frame cannot update a reopened thread.
            self.thread_id, self.stop, self.latest = tid, threading.Event(), {}
            if tid:
                threading.Thread(target=self._listen, args=(tid, self.stop, self.latest),
                                 name='t3-suggestions', daemon=True).start()
        return self.latest.get('text', '')

    def _listen(self, tid, stop, latest):
        from websockets.exceptions import WebSocketException
        from websockets.sync.client import connect

        request = {'_tag': 'Request', 'id': '1', 'tag': 'orchestration.subscribePromptSuggestion',
                   'payload': {'threadId': tid}, 'headers': []}
        while not stop.is_set():
            try:
                with connect(self.url, additional_headers={'Authorization': 'Bearer ' + self.token},
                             open_timeout=5, close_timeout=1, max_size=MAX_REPLY, proxy=None) as ws:
                    ws.send(_line(request))
                    while not stop.is_set():
                        try:
                            frame = json.loads(ws.recv(timeout=0.5))
                        except TimeoutError:
                            continue
                        if not isinstance(frame, dict) or frame.get('_tag') == 'Exit':
                            break
                        if frame.get('_tag') != 'Chunk' or frame.get('requestId') != '1':
                            continue  # includes the server heartbeat
                        for item in frame.get('values', []):
                            text = item.get('text') if isinstance(item, dict) else None
                            latest['text'] = text if isinstance(text, str) else ''
                        ws.send(_line({'_tag': 'Ack', 'requestId': '1'}))
            except (OSError, ValueError, TypeError, WebSocketException):
                pass  # optional feed: a dropped socket must not interrupt MCP polling
            latest.clear()
            stop.wait(10)


class T3Link:
    """Keeps the T3 screen current. `send(command, payload)` writes a panel line; it is called from tick() only.

    tick() is cheap when nothing changed: one thread-list call every LIST_EVERY seconds, one pending-question check
    per working thread every WAITING_EVERY seconds, and one message read per shown thread that changed."""

    def __init__(self, client: McpClient, send, clock=time.time, feed=None):
        self.client, self.send, self.clock = client, send, clock
        self.projects: dict[str, str] = {}
        self.threads: dict[str, dict] = {}         # thread id -> last list entry
        self.by_handle: dict[str, str] = {}
        self.waiting: set[str] = set()
        self.checked: dict[str, float] = {}         # thread id -> when its questions were last checked
        self.activity: dict[str, str] = {}
        self.read_at: dict[str, str] = {}           # thread id -> updatedAt its activity was read at
        self.shown: list[dict] = []
        self.width = 0
        self.history = {}
        self.cursors = [0]
        self.next_cursor = None
        self.opened = ''                             # the thread the panel has open
        self.opened_key = None
        self.feed = feed
        self.offered = ''                            # the suggestion the opened thread's detail showed
        self.last_line = ''
        self.listed_at = 0.0
        self.problem = ''

    def _projects(self) -> None:
        names, cursor = {}, None
        for _ in range(20):
            data = self.client.call('t3_project_list', {'limit': 100, **({'cursor': cursor} if cursor else {})})
            for project in data.get('projects', []):
                names[project.get('id')] = project.get('title') or ''
            cursor = data.get('nextCursor')
            if not cursor:
                break
        self.projects = names

    def _list(self) -> list[dict]:
        # Every working thread (an old one can run for hours), then the newest ones for the recently finished.
        working = self.client.call('t3_thread_list', {'allProjects': True, 'limit': 40, 'statuses': list(WORKING)})
        recent = self.client.call('t3_thread_list', {'allProjects': True, 'limit': 20})
        threads = {}
        for thread in working.get('threads', []) + recent.get('threads', []):
            if isinstance(thread, dict) and thread.get('threadId'):
                threads.setdefault(thread['threadId'], thread)
        return list(threads.values())

    def _pending(self, thread_id: str) -> list[str]:
        return list(self.client.call('t3_pending_request', {'action': 'list', 'threadId': thread_id}).get('requestIds', []))

    def tick(self) -> None:
        now = self.clock()
        if now - self.listed_at < LIST_EVERY:
            return
        self.listed_at = now
        try:
            self._poll(now)
            self.problem = ''
        except T3Error as error:
            self.opened_key, self.offered = None, ''
            if str(error) != self.problem:
                self.problem = str(error)
                self.send('AD_T3', _line({'t3': [], 'e': _clip(error, 80), **({'auth': 1} if isinstance(error, T3AuthError) else {})}))
                self.last_line = ''

    def _poll(self, now: float) -> None:
        threads = self._list()
        unknown = {t.get('projectId') for t in threads} - set(self.projects)
        if not self.projects or unknown - {None}:
            self._projects()
        self.threads = {t['threadId']: t for t in threads}
        self.by_handle = {handle(tid): tid for tid in self.threads}
        for thread in threads:
            tid = thread['threadId']
            if thread.get('status') not in WORKING or thread.get('parentThreadId'):
                self.waiting.discard(tid)
            elif now - self.checked.get(tid, 0) >= WAITING_EVERY:
                (self.waiting.add if self._pending(tid) else self.waiting.discard)(tid)
                self.checked[tid] = now
        self.shown = pick_threads(threads, self.waiting, now)
        for thread in self.shown:
            tid = thread['threadId']
            if tid not in self.read_at or self.read_at[tid] != thread.get('updatedAt'):
                data = self.client.call('t3_thread_read', {'threadId': tid, 'limit': 4, 'maxCharsPerItem': 400})
                self.activity[tid] = first_line(latest_text(data.get('items', [])))
                self.read_at[tid] = thread.get('updatedAt')
        line = lanes_payload(self.shown, self.projects, self.activity)
        if line != self.last_line:
            self.last_line = line
            self.send('AD_T3', line)
        if self.opened:
            self._send_detail(force=False)

    def _thread(self, tag: str) -> dict | None:
        tid = self.by_handle.get(tag)
        if not tid:
            return None
        thread = self.threads[tid]
        return dict(thread, _state=thread_state(thread, tid in self.waiting))

    def _request(self, tid: str) -> dict | None:
        ids = self._pending(tid)
        return self.client.call('t3_pending_request', {'action': 'read', 'threadId': tid, 'requestId': ids[0]}) if ids else None

    def _send_detail(self, force: bool) -> None:
        thread = self._thread(handle(self.opened))
        if not thread:
            self.close()
            return
        suggestion = self.feed.watch(self.opened) if self.feed else ''
        if thread['_state'] in ('working', 'waiting'):
            suggestion = ''
        key = (thread.get('updatedAt'), thread['_state'], suggestion)
        if not force and key == self.opened_key:
            return
        tid = thread['threadId']
        self.opened_key, self.offered = None, ''
        request = self._request(tid) if thread['_state'] == 'waiting' else None
        data = self.client.call('t3_thread_read', {'threadId': tid, 'limit': 6, 'maxCharsPerItem': TEXT_MAX})
        self.offered = suggestion
        self.send('AD_T3_DETAIL', detail_payload(thread, self.projects, request, suggestion))
        text = latest_text(data.get('items', []))
        for line in text_payloads(tid, text):
            self.send('AD_T3_TEXT', line)
        for line in image_payloads(tid, text, self.width):
            self.send('AD_T3_TILE', line)
        self.opened_key = key

    def close(self):
        self.opened, self.opened_key, self.offered = '', None, ''
        if self.feed:
            self.feed.watch('')

    def _history_page(self, cursors):
        page = self.client.call('t3_thread_list', {'allProjects': True, 'settled': True,
                                                   'cursor': cursors[-1], 'limit': MAX_LANES})
        rows = [dict(t, _state='idle') for t in page.get('threads', []) if t.get('settled') and t.get('threadId')]
        if not rows and len(cursors) > 1:
            return self._history_page(cursors[:-1]) if len(cursors) == 2 else self._history_page([0])
        self.cursors, self.next_cursor = cursors, page.get('nextCursor')
        self.history = {handle(t['threadId']): t['threadId'] for t in rows}
        payload = json.loads(lanes_payload(rows, self.projects, {}))
        payload.update(history=True, prev=len(cursors) > 1, more=self.next_cursor is not None)
        self.send('AD_T3', _line(payload))

    def act(self, message: dict) -> str:
        """Carry out one tap from the panel. Returns '' or a short reason it could not be done, for a notice."""
        what, tag = message.get('do'), str(message.get('id', ''))
        try:
            if what == 'settled':
                self._history_page([0])
                return ''
            if what == 'older' and self.next_cursor is not None:
                self._history_page([*self.cursors, self.next_cursor])
                return ''
            if what == 'newer' and len(self.cursors) > 1:
                self._history_page(self.cursors[:-1])
                return ''
            if what == 'restore':
                if tag not in self.history:
                    return 'Refresh settled threads'
                self.client.call('t3_thread_organize', {'threadId': self.history.pop(tag), 'action': 'unsettle'})
                self.listed_at = 0
                self._history_page(self.cursors)
                return ''
            if what == 'close':
                self.close()
                return ''
            thread = self._thread(tag)
            if not thread and tag:
                # A host that has just started has not listed the threads yet (a panel re-sends the thread it has
                # open at once), or the thread is newer than the last list: look again before saying it is gone.
                self.listed_at = self.clock()
                self._poll(self.listed_at)
                thread = self._thread(tag)
            if not thread:
                return 'That thread is gone'
            tid = thread['threadId']
            if what == 'open':
                self.width = message.get('w') if type(message.get('w')) is int else 0
                self.opened, self.opened_key = tid, None
                self._send_detail(force=True)
            elif what == 'answer':
                request = self._request(tid)
                if not request:
                    return 'The question was already answered'
                if tid != self.opened or message.get('k') != request_key(request):
                    self.opened_key = None  # refresh even if the thread timestamp hasn't changed
                    return 'The question changed. Please check it again'
                picks = message.get('a') if isinstance(message.get('a'), list) else []
                self.client.call('t3_pending_request', {'action': 'respond', 'threadId': tid,
                                                        'requestId': request['requestId'],
                                                        'answers': answers_for(request, picks)})
                self.waiting.discard(tid)
                self.checked[tid] = 0
            elif what == 'reply':
                # 'r': 0 is the suggestion the panel was shown (the full text, not the panel's shortened button)
                text = str(message.get('t', '')).strip()
                if message.get('r') == 0 and tid == self.opened and self.offered:
                    if message.get('k') != tap_key(self.offered) or self.feed.watch(tid) != self.offered:
                        return 'The suggestion changed. Please check it again'
                    text = self.offered.strip()
                if not text:
                    return 'Nothing to send'
                self.client.call('t3_thread_send', {'threadId': tid, 'message': text[:4000], 'mode': 'auto'})
                self.offered = ''
            elif what == 'settle':
                self.client.call('t3_thread_organize', {'threadId': tid, 'action': 'settle'})
            elif what == 'snooze':
                until = snooze_until(str(message.get('for', '')), self.clock())
                if not until:
                    return 'Unknown snooze time'
                self.client.call('t3_thread_organize', {'threadId': tid, 'action': 'snooze', 'snoozedUntil': until})
            elif what == 'stop':
                self.client.call('t3_thread_interrupt', {'threadId': tid, 'reason': 'Stopped from the Tessera panel'})
            else:
                return 'Unknown T3 action'
        except ValueError as error:
            return _clip(error, 60)
        except T3Error as error:
            return _clip(error, 60)
        self.listed_at = 0  # show the result on the next tick
        return ''

    def start(self, project_id: str, text: str) -> str:
        """Start a thread in a project with T3's defaults (the voice flow fills `text`)."""
        if not text.strip():
            return 'Nothing to send'
        try:
            self.client.call('t3_thread_launch', {'projectId': project_id, 'title': _clip(first_line(text), 60),
                                                  'message': text[:4000], 'generateTitle': True})
        except T3Error as error:
            return _clip(error, 60)
        self.listed_at = 0
        return ''
