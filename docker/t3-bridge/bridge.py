"""Tessera's T3 bridge on a home server: the T3 Code screen on the panel, over Wi-Fi, without the laptop.

The panel knows this bridge as a `server` device (docs/WIFI.md, roles): it may drive the T3 screen and nothing else.
Everything it needs lives in the data folder (/data in the image), never in the image:

    bridge.json        the panel's address, this bridge's device id and key   (from `setup`)
    t3.local.json      the T3 Code address and its sign-in token              (from `t3` and `sign-in`)

The container has no keyring, so the token is kept as it is in that folder, readable only by its owner (0600).
Mount the folder from a place only you can read.

    bridge.py setup 'tessera-link:{"panel":…,"id":…,"key":…}'   the line the editor makes (Panel → Wi-Fi and devices)
    bridge.py t3 http://zima.local:3773                          the T3 Code address
    bridge.py sign-in --callback http://zima.local:3781          approve once in a browser; the bridge listens on 3781
    bridge.py run                                                (the default) keep the T3 screen up to date
"""
from __future__ import annotations

import argparse
import json
import os
import signal
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlsplit

# In the image the host modules sit in /app/host (TESSERA_HOST_DIR); in the repository, two folders up.
HOST = Path(os.environ.get('TESSERA_HOST_DIR') or Path(__file__).resolve().parents[2] / 'host')
sys.path.insert(0, str(HOST))

import panel_link  # noqa: E402
import secrets_store  # noqa: E402
import t3_service  # noqa: E402
from platform_support import load  # noqa: E402

SETUP_PREFIX = 'tessera-link:'
SETUP_FILE = 'bridge.json'
PING_SECONDS = 1.0                       # the panel drops a device it has not heard from for 6 s
RETRY_SECONDS = (1, 2, 5, 10, 30)
SIGN_IN_SECONDS = 600


def log(text: str) -> None:
    print(time.strftime('%H:%M:%S'), text, flush=True)


def data_folder() -> Path:
    folder = Path(os.environ.get('TESSERA_DATA', '/data'))
    folder.mkdir(parents=True, exist_ok=True)
    return folder


def keep_plain() -> None:
    """No keyring in a container: t3_service stores the token as given, in the private data folder."""
    secrets_store.protect = lambda text: text


# --- the panel ------------------------------------------------------------------------------------------------------

def parse_setup(line: str) -> dict:
    """The editor's setup line: {'panel': address, 'id': 16 hex digits, 'key': 64 hex digits}. ValueError otherwise."""
    line = line.strip()
    if not line.startswith(SETUP_PREFIX):
        raise ValueError(f'a setup line starts with {SETUP_PREFIX}')
    try:
        data = json.loads(line[len(SETUP_PREFIX):])
        device_id, key = bytes.fromhex(data['id']), bytes.fromhex(data['key'])
        panel = str(data.get('panel') or '')
    except (ValueError, KeyError, TypeError, AttributeError):
        raise ValueError('the setup line is damaged: copy it again from the editor') from None
    if len(device_id) != 8 or len(key) != 32:
        raise ValueError('the setup line is damaged: copy it again from the editor')
    if any(char.isspace() or not char.isprintable() for char in panel) or len(panel) > 100:
        raise ValueError('the panel address in the setup line is not valid')
    return {'panel': panel, 'id': device_id.hex(), 'key': key.hex()}


def save_private(path: Path, data: dict) -> None:
    temporary = path.with_suffix('.tmp')
    temporary.write_text(json.dumps(data), encoding='utf-8')
    load('files').make_private(temporary)
    os.replace(temporary, path)


def read_setup(folder: Path) -> dict:
    """The stored setup, or the TESSERA_LINK variable (it wins, so a compose file can carry it)."""
    if os.environ.get('TESSERA_LINK'):
        return parse_setup(os.environ['TESSERA_LINK'])
    try:
        return parse_setup(SETUP_PREFIX + (folder / SETUP_FILE).read_text(encoding='utf-8'))
    except FileNotFoundError:
        raise ValueError('not set up: run `bridge.py setup <the line from the editor>`') from None


def panel_addresses(setup: dict) -> list[str]:
    """The address from the setup line (or TESSERA_PANEL_ADDRESS), then the panel's mDNS name."""
    first = os.environ.get('TESSERA_PANEL_ADDRESS') or setup['panel']
    found = panel_link.mdns_lookup(panel_link.MDNS_NAME)
    return [address for address in dict.fromkeys([first, found or '']) if address]


def connect(setup: dict):
    failures = []
    for address in panel_addresses(setup):
        host, _, number = address.partition(':')
        try:
            return panel_link.PanelLink(host, log, bytes.fromhex(setup['id']), bytes.fromhex(setup['key']),
                                        port=int(number) if number else panel_link.PORT)
        except (OSError, ValueError) as exc:
            failures.append(f'{address}: {exc}')
    raise OSError('; '.join(failures) or 'the panel was not found: put its address in the setup line')


def serve_panel(panel, service: t3_service.T3Service, stop: threading.Event) -> None:
    """Until the link breaks: the T3 screen's lanes go out, its taps come back."""
    service.attach(panel.send_line)
    pinged = 0.0
    try:
        while not stop.is_set():
            if time.monotonic() - pinged >= PING_SECONDS:
                panel.send_line('AD_PING')
                pinged = time.monotonic()
            for line in panel.read_lines():  # waits up to 0.1 s for the panel
                if line.endswith('DENIED'):
                    log(f'The panel refused {line.split(" ", 1)[0]}: it knows this bridge as a server')
                if not line.startswith('{"type":"t3"'):
                    continue
                try:
                    message = json.loads(line)
                except ValueError:
                    continue
                service.act({key: message[key] for key in ('do', 'id', 'a', 'r', 'w', 'for', 'k') if key in message})
    finally:
        service.detach()
        panel.close()


def run(folder: Path, stop: threading.Event) -> int:
    keep_plain()
    try:
        setup = read_setup(folder)
    except ValueError as exc:
        log(f'Tessera T3 bridge: {exc}')
        return 2
    service = t3_service.T3Service(folder, log=log)
    if not service.url():
        log('T3 Code is not set: run `bridge.py t3 <address>` and `bridge.py sign-in`')
    service.start()
    failed = 0
    while not stop.is_set():
        try:
            panel = connect(setup)
        except OSError as exc:
            wait = RETRY_SECONDS[min(failed, len(RETRY_SECONDS) - 1)]
            if failed in (0, len(RETRY_SECONDS) - 1) or failed % 20 == 0:
                log(f'Panel not reached ({exc}); trying again every {wait} s')
            failed += 1
            stop.wait(wait)
            continue
        if failed:
            log('Panel reached again')
        failed = 0
        if not panel.info.get('t3Max'):
            log('This panel firmware has no T3 screen: update the panel')
        log(f'Connected to the panel on {panel.ser.port}')
        try:
            serve_panel(panel, service, stop)
        except OSError as exc:
            log(f'Panel link lost: {exc}')
            stop.wait(1)
    service.stop(wait=2)
    return 0


# --- T3 Code ----------------------------------------------------------------------------------------------------------

class Callback(BaseHTTPRequestHandler):
    """T3 Code sends the browser here after the approval; the address it lands on finishes the sign-in."""

    def do_GET(self):  # noqa: N802 - the http.server name
        if urlsplit(self.path).path != '/t3-callback':
            self.send_error(404)
            return
        try:
            self.server.service.finish_login(self.server.public + self.path)
            body, status = 'Signed in. The panel shows your T3 Code threads; you can close this page.', 200
            self.server.done.set()
        except Exception as exc:  # noqa: BLE001 - shown to the person who clicked, and the bridge keeps waiting
            body, status = f'The sign-in did not finish: {exc}', 400
        data = body.encode()
        self.send_response(status)
        self.send_header('Content-Type', 'text/plain; charset=utf-8')
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *args):
        pass


def sign_in(folder: Path, callback: str, listen_port: int | None = None, opened=None) -> int:
    keep_plain()
    service = t3_service.T3Service(folder, log=log)
    if not service.url():
        log('Set the T3 Code address first: `bridge.py t3 <address>`')
        return 2
    parts = urlsplit(callback.rstrip('/'))
    if parts.scheme not in ('http', 'https') or not parts.hostname:
        log('--callback must be this bridge as your browser reaches it, such as http://zima.local:3781')
        return 2
    public = f'{parts.scheme}://{parts.netloc}'
    server = ThreadingHTTPServer(('0.0.0.0', listen_port or parts.port or 80), Callback)
    server.service, server.public, server.done = service, public, threading.Event()
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        address = service.begin_login(public + '/t3-callback')
        log('Open this address in a browser that is signed in to T3 Code, and approve Tessera:')
        print(address, flush=True)
        if opened:
            opened(address)
        if not server.done.wait(SIGN_IN_SECONDS):
            log('No approval within 10 minutes: run sign-in again')
            return 1
        log('Signed in to T3 Code')
        return 0
    finally:
        server.shutdown()
        server.server_close()


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(prog='bridge.py', description=__doc__.split('\n\n')[0])
    commands = parser.add_subparsers(dest='command')
    commands.add_parser('setup', help="store the editor's setup line").add_argument('line')
    commands.add_parser('t3', help='the T3 Code address').add_argument('url')
    signing = commands.add_parser('sign-in', help='approve the bridge in T3 Code once')
    signing.add_argument('--callback', required=True, help='this bridge as the browser reaches it, e.g. http://zima.local:3781')
    signing.add_argument('--listen', type=int, help='the port to listen on inside the container (default: the callback port)')
    commands.add_parser('run', help='keep the T3 screen up to date (the default)')
    arguments = parser.parse_args(argv)
    folder = data_folder()
    if arguments.command == 'setup':
        try:
            setup = parse_setup(arguments.line)
        except ValueError as exc:
            log(f'Setup: {exc}')
            return 2
        save_private(folder / SETUP_FILE, setup)
        log(f'Stored. The panel is at {setup["panel"] or "its mDNS name"}.')
        return 0
    if arguments.command == 't3':
        try:
            t3_service.T3Service(folder, log=log).set_url(arguments.url)
        except ValueError as exc:
            log(f'T3 Code address: {exc}')
            return 2
        log('Stored. Now run sign-in.')
        return 0
    if arguments.command == 'sign-in':
        return sign_in(folder, arguments.callback, arguments.listen)
    stop = threading.Event()
    for name in ('SIGTERM', 'SIGINT'):
        signal.signal(getattr(signal, name), lambda *_: stop.set())
    return run(folder, stop)


if __name__ == '__main__':
    sys.exit(main())
