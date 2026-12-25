"""A small stand-in for T3 Code (`t3 serve`): its MCP OAuth sign-in and the few MCP tools Tessera uses.

It checks what the real server checks for Tessera's sign-in: a registered client, the redirect address, the PKCE
code verifier (S256), a code that works once, and a bearer token on every /mcp call. The approval page approves at
once (or refuses, with `deny = True`), so a browser test can follow it to the editor's /t3-callback page.

Run alone (for the editor smoke test): `python tests/fake_t3_server.py` prints `T3 http://127.0.0.1:<port>`.
"""
from __future__ import annotations

import base64
import hashlib
import json
import secrets
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlencode, urlsplit


def iso(seconds_ago: float) -> str:
    return time.strftime('%Y-%m-%dT%H:%M:%S.000Z', time.gmtime(time.time() - seconds_ago))


DEFAULT_THREADS = [
    {'threadId': 'thread-waiting-1', 'title': 'Fix the Wi-Fi link', 'status': 'running', 'projectId': 'p1', 'updatedAt': iso(30)},
    {'threadId': 'thread-working-2', 'title': 'Port the renderer', 'status': 'running', 'projectId': 'p1', 'updatedAt': iso(60)},
    {'threadId': 'thread-done-3', 'title': 'Docs pass', 'status': 'completed', 'projectId': 'p2', 'updatedAt': iso(1800)},
    {'threadId': 'thread-child-4', 'title': 'A delegate', 'status': 'running', 'projectId': 'p1', 'updatedAt': iso(10),
     'parentThreadId': 'thread-working-2'},
]
QUESTION = {'requestId': 'request-1', 'questions': [
    {'id': 'q1', 'header': 'Branch', 'question': 'Which branch should I use?', 'options': [{'label': 'main'}, {'label': 'dev'}]}]}


class FakeT3Server(ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, port: int = 0):
        super().__init__(('127.0.0.1', port), Handler)
        self.lock = threading.Lock()
        self.clients: dict[str, list[str]] = {}       # client id -> registered redirect addresses
        self.codes: dict[str, dict] = {}              # code -> what it was issued for
        self.tokens: set[str] = set()
        self.sessions: set[str] = set()
        self.threads = [dict(thread) for thread in DEFAULT_THREADS]
        self.pending = {'thread-waiting-1': QUESTION}
        self.deny = False
        self.token_form = 'token-{}'  # a test can hand out a token that looks sealed already
        self.calls: list[str] = []
        self.thread = threading.Thread(target=self.serve_forever, daemon=True)

    @property
    def url(self) -> str:
        return f'http://127.0.0.1:{self.server_port}'

    def start(self) -> 'FakeT3Server':
        self.thread.start()
        return self

    def stop(self) -> None:
        self.shutdown()
        self.server_close()

    def revoke(self) -> None:
        with self.lock:
            self.tokens.clear()
            self.sessions.clear()

    # --- MCP tools ------------------------------------------------------------------------------------------------

    def tool(self, name: str, arguments: dict) -> dict:
        self.calls.append(name)
        if name == 't3_project_list':
            return {'projects': [{'id': 'p1', 'title': 'tessera-deck'}, {'id': 'p2', 'title': 'docs'}], 'nextCursor': None}
        if name == 't3_thread_list':
            wanted = arguments.get('statuses')
            return {'threads': [t for t in self.threads if not wanted or t['status'] in wanted]}
        if name == 't3_pending_request':
            tid = arguments.get('threadId')
            if arguments.get('action') == 'list':
                return {'requestIds': [self.pending[tid]['requestId']] if tid in self.pending else []}
            if arguments.get('action') == 'read':
                return self.pending[tid]
            self.pending.pop(tid, None)
            return {'sequence': 1}
        if name == 't3_thread_read':
            return {'items': [{'position': 1, 'type': 'assistant_message', 'createdBy': 'agent',
                               'text': f'Working on {arguments.get("threadId")}.'}]}
        return {}


class Handler(BaseHTTPRequestHandler):
    server: FakeT3Server

    def log_message(self, *_):
        pass

    def reply(self, code: int, body=None, headers=None, kind='application/json'):
        raw = b'' if body is None else (body if isinstance(body, bytes) else json.dumps(body).encode())
        self.send_response(code)
        for key, value in (headers or {}).items():
            self.send_header(key, value)
        if raw:
            self.send_header('Content-Type', kind)
        self.send_header('Content-Length', str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)

    def body(self) -> bytes:
        return self.rfile.read(int(self.headers.get('Content-Length') or 0))

    def do_GET(self):
        parts = urlsplit(self.path)
        if parts.path != '/oauth/mcp/authorize':
            return self.reply(404, {'error': 'not found'})
        query = {key: values[0] for key, values in parse_qs(parts.query).items()}
        redirect = query.get('redirect_uri', '')
        if (query.get('response_type') != 'code' or redirect not in self.server.clients.get(query.get('client_id'), [])
                or query.get('code_challenge_method') != 'S256' or not query.get('code_challenge')):
            return self.reply(400, {'error': 'invalid_request'})
        if self.server.deny:
            answer = {'error': 'access_denied', 'error_description': 'The user refused', 'state': query.get('state', '')}
        else:
            code = secrets.token_urlsafe(16)
            with self.server.lock:
                self.server.codes[code] = {'client_id': query['client_id'], 'redirect_uri': redirect,
                                           'challenge': query['code_challenge']}
            answer = {'code': code, 'state': query.get('state', '')}
        self.reply(302, headers={'Location': f'{redirect}?{urlencode(answer)}'})

    def do_POST(self):
        path = urlsplit(self.path).path
        if path == '/oauth/mcp/register':
            data = json.loads(self.body() or b'{}')
            uris = data.get('redirect_uris')
            if not isinstance(uris, list) or not uris or data.get('token_endpoint_auth_method') != 'none':
                return self.reply(400, {'error': 'invalid_client_metadata'})
            client_id = 'client-' + secrets.token_urlsafe(8)
            self.server.clients[client_id] = list(uris)
            return self.reply(201, {'client_id': client_id, 'redirect_uris': uris})
        if path == '/oauth/mcp/token':
            form = {key: values[0] for key, values in parse_qs(self.body().decode()).items()}
            with self.server.lock:
                issued = self.server.codes.pop(form.get('code', ''), None)  # a code works once
            verifier = form.get('code_verifier', '').encode()
            challenge = base64.urlsafe_b64encode(hashlib.sha256(verifier).digest()).rstrip(b'=').decode()
            if (form.get('grant_type') != 'authorization_code' or not issued or issued['client_id'] != form.get('client_id')
                    or issued['redirect_uri'] != form.get('redirect_uri') or issued['challenge'] != challenge):
                return self.reply(400, {'error': 'invalid_grant'})
            token = self.server.token_form.format(secrets.token_urlsafe(24))
            self.server.tokens.add(token)
            return self.reply(200, {'access_token': token, 'token_type': 'Bearer', 'expires_in': 3600})
        if path == '/mcp':
            return self.mcp()
        self.reply(404, {'error': 'not found'})

    def mcp(self):
        body = self.body()  # also of a refused request: closing before it is read resets the connection on Windows
        token = self.headers.get('Authorization', '').removeprefix('Bearer ')
        if token not in self.server.tokens:
            return self.reply(401, {'error': 'invalid_token'})
        message = json.loads(body or b'{}')
        method = message.get('method')
        if method == 'initialize':
            session = secrets.token_urlsafe(8)
            self.server.sessions.add(session)
            return self.reply(200, {'jsonrpc': '2.0', 'id': message['id'], 'result': {
                'protocolVersion': '2025-06-18', 'capabilities': {'tools': {}}, 'serverInfo': {'name': 'fake-t3'}}},
                {'Mcp-Session-Id': session})
        if self.headers.get('Mcp-Session-Id') not in self.server.sessions:
            return self.reply(404, {'error': 'unknown session'})
        if 'id' not in message:
            return self.reply(202)
        if method != 'tools/call':
            return self.reply(200, {'jsonrpc': '2.0', 'id': message['id'], 'error': {'code': -32601, 'message': 'no method'}})
        params = message.get('params') or {}
        data = self.server.tool(params.get('name', ''), params.get('arguments') or {})
        # The reply comes as server-sent events, as T3 Code sends it
        event = json.dumps({'jsonrpc': '2.0', 'id': message['id'], 'result': {'structuredContent': data,
                            'content': [{'type': 'text', 'text': json.dumps(data)}]}})
        self.reply(200, f'event: message\ndata: {event}\n\n'.encode(), kind='text/event-stream')


if __name__ == '__main__':
    server = FakeT3Server(int(sys.argv[1]) if len(sys.argv) > 1 else 0)
    print(f'T3 {server.url}', flush=True)
    server.serve_forever()
