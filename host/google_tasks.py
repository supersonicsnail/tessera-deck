"""Google Tasks for the panel's to-do screen: the one-time sign-in in the browser, and the few calls the screen needs.

Only the standard library: no Google client package to install on Windows. The sign-in is OAuth 2.0 for desktop apps
with PKCE and a loopback address (the editor's own local server receives the answer). Each user makes their own OAuth
client in Google Cloud (a "Desktop app" client; its secret is not secret for this kind of client, Google says), because
an app that ships one shared client would need Google's verification. docs/USING.md (The to-do screen) walks through it.

Google Tasks keeps the day a task is due, never the time; the star in Google's app is not in its API either, so a task
whose title starts with ! or a star counts as important here.
"""
from __future__ import annotations

import json
import urllib.parse

from account_service import http_request, json_answer, oauth_answer, retry_after, start_oauth

AUTH_URL = 'https://accounts.google.com/o/oauth2/v2/auth'
TOKEN_URL = 'https://oauth2.googleapis.com/token'
REVOKE_URL = 'https://oauth2.googleapis.com/revoke'
API = 'https://tasks.googleapis.com/tasks/v1'
SCOPE = 'https://www.googleapis.com/auth/tasks'
TIMEOUT = 15
RATE_SECONDS = 60  # the pause after a refusal for too many requests that names none
RATE_REASONS = {'rateLimitExceeded', 'userRateLimitExceeded', 'quotaExceeded', 'dailyLimitExceeded', 'RATE_LIMIT_EXCEEDED',
                'RESOURCE_EXHAUSTED'}
MARKS = ('!', '⭐', '★', '☆')  # ! ⭐ ★ ☆ at the start of a title: important


class GoogleError(Exception):
    """Google could not be reached or refused a call; the next try may work, after `wait` seconds when Google asks for a pause."""

    def __init__(self, message: str, wait: float = 0.0):
        super().__init__(message)
        self.wait = wait


class GoogleAuthError(GoogleError):
    """The sign-in is missing, was withdrawn or expired: only signing in again helps."""


def http_fetch(method: str, url: str, body: bytes | None = None, headers: dict | None = None) -> tuple[int, bytes, dict]:
    """One HTTPS request: (status, body, headers). Network trouble raises GoogleError."""
    return http_request('Google', GoogleError, TIMEOUT, method, url, body, headers)


def _exchange(fetch, method: str, url: str, body: bytes | None, headers: dict) -> tuple[int, dict]:
    """(status, JSON answer). GoogleError with a wait when Google asks for fewer requests, which it does with a 429 or,
    in the older form, a 403 that a missing permission shares."""
    status, raw, *rest = fetch(method, url, body, headers)  # the headers may be left out
    data = json_answer(raw)
    if status == 429 or (status == 403 and _reasons(data) & RATE_REASONS):
        raise GoogleError('Google asks Tessera to slow down', retry_after(rest[0] if rest else {}, RATE_SECONDS))
    return status, data


def _reasons(data: dict) -> set[str]:
    """Google's own words for a refusal, from the old (`errors`) and the new (`status`, `details`) form of an answer."""
    error = data.get('error')
    if not isinstance(error, dict):
        return set()
    items = [item for name in ('errors', 'details') if isinstance(error.get(name), list) for item in error[name]]
    return {str(item.get('reason')) for item in items if isinstance(item, dict)} | {str(error.get('status'))}


def _post_form(fetch, url: str, fields: dict) -> tuple[int, dict]:
    return _exchange(fetch, 'POST', url, urllib.parse.urlencode(fields).encode('ascii'),
                     {'Content-Type': 'application/x-www-form-urlencoded'})


def clean_client(client_id: str, client_secret: str) -> tuple[str, str]:
    """The OAuth client as pasted from Google Cloud, checked for its shape."""
    client_id, client_secret = str(client_id or '').strip(), str(client_secret or '').strip()
    if not client_id.endswith('.apps.googleusercontent.com') or len(client_id) > 200 or any(c.isspace() for c in client_id):
        raise ValueError('The client ID ends in .apps.googleusercontent.com: copy it from Google Cloud')
    if not client_secret or len(client_secret) > 200 or any(c.isspace() for c in client_secret):
        raise ValueError('Paste the client secret from Google Cloud too')
    return client_id, client_secret


# --- the one-time sign-in ------------------------------------------------------------------------------------------

def begin_login(client_id: str, redirect_uri: str) -> tuple[str, dict]:
    """The address to open in the browser, and what finish_login needs to check and complete the answer."""
    return start_oauth(AUTH_URL, client_id, redirect_uri, SCOPE, access_type='offline',
                       prompt='consent')  # consent: Google sends a refresh token every time


def finish_login(pending: dict, client_id: str, client_secret: str, query: str, fetch=http_fetch) -> str:
    """The refresh token for the browser's answer (the callback's query string). Raises GoogleAuthError when the answer
    is not for this sign-in or Google said no."""
    fields = oauth_answer(pending, query)
    if fields is None:
        raise GoogleAuthError('This answer is not for the sign-in Tessera started: start it again')
    if not fields.get('code'):
        raise GoogleAuthError('Google did not give Tessera access' + (f' ({fields["error"]})' if fields.get('error') else ''))
    status, data = _post_form(fetch, TOKEN_URL, {
        'code': fields['code'], 'client_id': client_id, 'client_secret': client_secret, 'redirect_uri': pending['redirect_uri'],
        'grant_type': 'authorization_code', 'code_verifier': pending['verifier']})
    if status != 200 or not data.get('refresh_token'):
        raise GoogleAuthError(f'Google refused the sign-in: {data.get("error_description") or data.get("error") or status}')
    return str(data['refresh_token'])


def revoke(token: str, fetch=http_fetch) -> None:
    """Withdraw the sign-in at Google too (signing out); trouble here is not worth stopping for."""
    try:
        _post_form(fetch, REVOKE_URL, {'token': token})
    except GoogleError:
        pass


# --- the calls ----------------------------------------------------------------------------------------------------

class GoogleTasks:
    """One signed-in account's default task list ("My Tasks")."""

    def __init__(self, client_id: str, client_secret: str, refresh_token: str, fetch=http_fetch, list_id: str = '@default'):
        self.client_id, self.client_secret, self.refresh_token = client_id, client_secret, refresh_token
        self.fetch, self.list_id = fetch, list_id
        self.access_token = ''

    def _refresh(self) -> None:
        status, data = _post_form(self.fetch, TOKEN_URL, {
            'client_id': self.client_id, 'client_secret': self.client_secret, 'refresh_token': self.refresh_token,
            'grant_type': 'refresh_token'})
        if status in (400, 401) and data.get('error') in ('invalid_grant', 'invalid_client', 'unauthorized_client'):
            raise GoogleAuthError('The Google sign-in expired or was withdrawn: sign in again')
        if status != 200 or not data.get('access_token'):
            raise GoogleError(f'Google did not renew the sign-in ({data.get("error") or status})')
        self.access_token = str(data['access_token'])

    def _call(self, method: str, path: str, query: dict | None = None, body: dict | None = None) -> dict:
        url = f'{API}{path}' + (f'?{urllib.parse.urlencode(query)}' if query else '')
        for attempt in (0, 1):
            if not self.access_token:
                self._refresh()
            headers = {'Authorization': f'Bearer {self.access_token}'}
            data = None
            if body is not None:
                headers['Content-Type'] = 'application/json'
                data = json.dumps(body).encode('utf-8')
            status, answer = _exchange(self.fetch, method, url, data, headers)
            if status == 401 and attempt == 0:  # the hour-long access token ran out: renew it once
                self.access_token = ''
                continue
            if status == 401 or status == 403:
                reason = answer.get('error', {})
                message = reason.get('message') if isinstance(reason, dict) else ''
                raise GoogleAuthError(f'Google Tasks refused Tessera: {message or status}')
            if status == 404:
                raise LookupError(path)
            if status >= 300:
                raise GoogleError(f'Google Tasks answered {status}')
            return answer
        raise GoogleError('Google Tasks refused the renewed sign-in')

    def tasks(self) -> list[dict]:
        """Every task of the list that is not cleared away: open and done, in Google's order (parents before their
        subtasks), at most a few hundred."""
        found, page = [], ''
        for _ in range(5):
            query = {'showCompleted': 'true', 'showHidden': 'false', 'maxResults': '100'}
            if page:
                query['pageToken'] = page
            data = self._call('GET', f'/lists/{urllib.parse.quote(self.list_id)}/tasks', query)
            found += [item for item in data.get('items') or [] if isinstance(item, dict) and item.get('id')]
            page = data.get('nextPageToken') or ''
            if not page:
                break
        top = sorted((item for item in found if not item.get('parent')), key=lambda item: str(item.get('position', '')))
        ordered = []
        for item in top:
            ordered.append(item)
            ordered += sorted((child for child in found if child.get('parent') == item['id']), key=lambda child: str(child.get('position', '')))
        return ordered

    def set_done(self, task_id: str, done: bool) -> None:
        body = {'status': 'completed'} if done else {'status': 'needsAction', 'completed': None}
        try:
            self._call('PATCH', f'/lists/{urllib.parse.quote(self.list_id)}/tasks/{urllib.parse.quote(task_id)}', body=body)
        except LookupError:
            pass  # deleted in Google meanwhile: nothing left to tick

    def clear(self) -> None:
        """Hide every done task of the list, as Google's own Clear does."""
        self._call('POST', f'/lists/{urllib.parse.quote(self.list_id)}/clear')


def important_title(title: str) -> tuple[str, bool]:
    """('Pay the bill', True) for '! Pay the bill' or '⭐ Pay the bill'."""
    text = ' '.join(str(title or '').split())
    marked = False
    while text.startswith(MARKS):
        marked, text = True, text[1:].lstrip()
    return text, marked


def due_day(task: dict) -> int:
    """20261214 for a due of 2026-12-14T00:00:00.000Z, 0 for none. Google keeps only the day."""
    due = str(task.get('due') or '')[:10]
    try:
        year, month, day = (int(part) for part in due.split('-'))
    except ValueError:
        return 0
    return year * 10000 + month * 100 + day if 1970 <= year <= 9999 and 1 <= month <= 12 and 1 <= day <= 31 else 0
