"""Spotify for the panel's Spotify screen: the sign-in in the browser and the few Web API calls the screen needs.

Only the official Web API. Each user makes their own app in Spotify's developer dashboard and pastes its Client ID; the
sign-in is OAuth with PKCE, so there is no client secret. Spotify's Personal tier (December 2026) needs Premium, allows
the owner and five more users, gives at most 10 search results a request, and ends a sign-in six months after it was made.
docs/USING.md (The Spotify screen) walks through the setup.
"""
from __future__ import annotations

import json
import re
import urllib.parse

from account_service import http_request, json_answer, oauth_answer, retry_after, start_oauth

AUTH_URL = 'https://accounts.spotify.com/authorize'
TOKEN_URL = 'https://accounts.spotify.com/api/token'
API = 'https://api.spotify.com/v1'
SCOPES = ('user-read-playback-state user-modify-playback-state user-read-recently-played playlist-read-private '
          'playlist-read-collaborative user-library-read user-library-modify')
TIMEOUT = 12
CLIENT_ID = re.compile(r'[0-9a-f]{32}')
RATE_SECONDS = 5  # the pause after a 429 that names none


class SpotifyError(Exception):
    """Spotify could not be reached or refused a call; `reason` is Spotify's own word for it, if it gave one."""

    def __init__(self, message: str, status: int = 0, reason: str = '', wait: float = 0.0):
        super().__init__(message)
        self.status, self.reason, self.wait = status, reason, wait


class SpotifyAuthError(SpotifyError):
    """The sign-in is missing, was withdrawn or is over: only signing in again helps."""


def http_fetch(method: str, url: str, body: bytes | None = None, headers: dict | None = None) -> tuple[int, bytes, dict]:
    """One HTTPS request: (status, body, headers). Network trouble raises SpotifyError."""
    return http_request('Spotify', SpotifyError, TIMEOUT, method, url, body, headers)


def clean_client(client_id: str) -> str:
    client_id = str(client_id or '').strip()
    if not CLIENT_ID.fullmatch(client_id):
        raise ValueError('The Client ID is 32 letters and digits: copy it from your app in the Spotify dashboard')
    return client_id


def begin_login(client_id: str, redirect_uri: str) -> tuple[str, dict]:
    """The address to open in the browser, and what finish_login needs to check and complete the answer."""
    return start_oauth(AUTH_URL, client_id, redirect_uri, SCOPES)


def _slow_down(headers: dict, reason: str = '') -> SpotifyError:
    return SpotifyError('Spotify asks Tessera to slow down', 429, reason or 'RATE', retry_after(headers, RATE_SECONDS))


def _token(fetch, fields: dict) -> dict:
    status, raw, got = fetch('POST', TOKEN_URL, urllib.parse.urlencode(fields).encode('ascii'),
                           {'Content-Type': 'application/x-www-form-urlencoded'})
    data = json_answer(raw)
    if status == 200 and data.get('access_token'):
        return data
    if status == 429:
        raise _slow_down(got)
    if status in (400, 401) and data.get('error') in ('invalid_grant', 'invalid_client', 'unauthorized_client'):
        raise SpotifyAuthError('The Spotify sign-in is over: sign in again', status)
    raise SpotifyError(f'Spotify did not accept the sign-in ({data.get("error_description") or data.get("error") or status})', status)


def finish_login(pending: dict, client_id: str, query: str, fetch=http_fetch) -> str:
    """The refresh token for the browser's answer (the callback's query string)."""
    fields = oauth_answer(pending, query)
    if fields is None:
        raise SpotifyAuthError('This answer is not for the sign-in Tessera started: start it again')
    if not fields.get('code'):
        raise SpotifyAuthError('Spotify did not give Tessera access')
    data = _token(fetch, {'grant_type': 'authorization_code', 'code': fields['code'], 'redirect_uri': pending['redirect_uri'],
                          'client_id': client_id, 'code_verifier': pending['verifier']})
    if not data.get('refresh_token'):
        raise SpotifyAuthError('Spotify did not finish the sign-in: start it again')
    return str(data['refresh_token'])


class Spotify:
    """One signed-in account. `renewed(token)` is told when Spotify replaces the refresh token, which must then be kept."""

    def __init__(self, client_id: str, refresh_token: str, fetch=http_fetch, renewed=lambda token: None):
        self.client_id, self.refresh_token, self.fetch, self.renewed = client_id, refresh_token, fetch, renewed
        self.access_token = ''

    def _refresh(self) -> None:
        data = _token(self.fetch, {'grant_type': 'refresh_token', 'refresh_token': self.refresh_token, 'client_id': self.client_id})
        self.access_token = str(data['access_token'])
        fresh = data.get('refresh_token')
        if fresh and fresh != self.refresh_token:
            self.refresh_token = str(fresh)
            self.renewed(self.refresh_token)

    def call(self, method: str, path: str, query: dict | None = None, body: dict | None = None) -> dict:
        """Spotify's answer: an object, or a list where the API gives one (what is in the library)."""
        url = API + path + (f'?{urllib.parse.urlencode(query)}' if query else '')
        for attempt in (0, 1):
            if not self.access_token:
                self._refresh()
            headers = {'Authorization': f'Bearer {self.access_token}'}
            data = None
            if body is not None:
                headers['Content-Type'] = 'application/json'
                data = json.dumps(body).encode('utf-8')
            elif method != 'GET':
                data = b''  # a PUT or POST without a body still says how long it is
            status, raw, got = self.fetch(method, url, data, headers)
            if status == 401 and attempt == 0:  # the hour-long access token ran out: renew it once
                self.access_token = ''
                continue
            if status < 300:
                return json_answer(raw, (dict, list))
            error = json_answer(raw).get('error')
            error = error if isinstance(error, dict) else {}
            message, reason = str(error.get('message') or ''), str(error.get('reason') or '')
            if status == 401:
                raise SpotifyAuthError('The Spotify sign-in is over: sign in again', status)
            if status == 429:
                raise _slow_down(got, reason)
            raise SpotifyError(message or f'Spotify answered {status}', status, reason)
        raise SpotifyError('Spotify refused the renewed sign-in', 401)
