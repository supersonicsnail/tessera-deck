"""Local graphical editor for the standalone Tessera."""
from default_profile import seed_path
from process_flags import DETACHED, NEW_CONSOLE, NO_WINDOW
from desktop import open_path
from platform_support import IS_LINUX, IS_WINDOWS, load
from venv_paths import venv_python
import argparse
import contextlib
import zipfile
import copy
import hashlib
from functools import lru_cache
from http.cookies import SimpleCookie
from http.server import BaseHTTPRequestHandler
import json
import os
from pathlib import Path
import secrets
import signal
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
import urllib.parse
import webbrowser

from deck_control import (FIRMWARE_FLAG_PATH, ROOT, Controller, autostart_enabled,
                          save_profiles, set_autostart)
from tesserad import SUPPORTED_PROTOCOLS, Daemon, DeviceRejected, PanelSerial, validate_config
from panel_serial import serial
from deck_assets import Assets
import ambient
import key_grid
import config_store
from control_api import REQUEST_TIMEOUT, ExclusiveServer
import diagnostics
import firmware_update
import iconify
import plugins
import updates
import host_runtime
from host_runtime import ESPRESSIF_VID, InstanceLock, device_name
from action_preview import preview
import html
import t3_link
from t3_service import T3Service
from spotify_service import SpotifyService
from todo_service import TodoService
import discord_rpc
import google_tasks
import grab_app
import spotify_api
from import_review import adapt_to_this_system, export_left_out, redact_secrets, review, strip_executable

WEB = Path(__file__).with_name('editor')


def editor_build_files():
    """Every file the long-lived editor imports or caches. Whole folders, so a new module cannot be left out."""
    host = ROOT / 'host'
    return sorted([*host.glob('*.py'), *host.glob('platform_*/*.py'), host / 'action_packs.json',
                   ROOT / 'vendor/lucide/catalog.json', *(path for path in (host / 'editor').iterdir() if path.is_file())])


def editor_build_id():
    """Fingerprint of editor_build_files(): a running editor with another one is stopped and started again."""
    digest = hashlib.sha256()
    for path in editor_build_files():
        digest.update(path.relative_to(ROOT).as_posix().encode('utf-8') + b'\0')
        digest.update(hashlib.sha256(path.read_bytes()).digest())
    return digest.hexdigest()


def activate_window(pid):
    """Restore the existing native editor instead of opening a duplicate (Windows; elsewhere the editor is a browser tab)."""
    return load('editor_window').activate_window(pid)


@lru_cache(maxsize=1)
def icon_catalog():
    return json.loads((ROOT / 'vendor/lucide/catalog.json').read_text(encoding='utf-8'))


@lru_cache(maxsize=1)
def icon_ids():
    return frozenset(item['id'] for item in icon_catalog()['icons'])


@lru_cache(maxsize=1)
def action_pack_catalog():
    catalog = json.loads((ROOT / 'host/action_packs.json').read_text(encoding='utf-8'))
    if catalog.get('version') != 1 or not isinstance(catalog.get('packs'), list) or not isinstance(catalog.get('templates'), list):
        raise ValueError('Invalid action pack')
    for index, pack in enumerate(catalog['packs'], 1):
        profile = {'match': [], 'pages': {'main': [{
            'id': 1, 'label': pack.get('label', pack.get('name', '')), 'icon': pack.get('icon', 'ok'),
            'color': pack.get('color', '#35D07F'), 'actions': pack.get('actions', []),
            **{field: pack[field] for field in ('confirm', 'states', 'bind') if field in pack}}]}}
        if not isinstance(pack.get('note', ''), str):
            raise ValueError('The action pack note must be text')
        validate_config({'default_profile': 'pakke', 'profiles': {'pakke': profile}})
        pack['id'] = f'pack-{index}'
    for template in catalog['templates']:
        if not isinstance(template.get('description'), str):
            raise ValueError('The profile template needs a description')
        validate_config({'default_profile': template.get('name'),
                         'profiles': {template.get('name'): template.get('profile')}})
    for template in catalog.get('page_templates', []):
        if not isinstance(template.get('name'), str) or not isinstance(template.get('description'), str):
            raise ValueError('The page template needs a name and a description')
        validate_config({'default_profile': 'mal', 'profiles': {'mal': {'match': [], 'pages': {'side': template.get('page')}}}})
    # What a save is checked against, so the editor can hold a step back with a reason instead of sending a file
    # the host refuses whole.
    from input_common import KEY_NAMES
    from script_files import SCRIPT_SUFFIXES
    catalog['rules'] = {'keys': list(KEY_NAMES), 'platform': 'win32' if IS_WINDOWS else 'linux', 'scripts': list(SCRIPT_SUFFIXES)}
    return catalog


def brand_taskbar_identity():
    """Give this process its own Windows identity, so the taskbar shows the editor's own icon."""
    load('editor_window').brand_taskbar_identity()


WINDOW_FILE = ROOT / 'host/window.local.json'
MIN_WINDOW = (1050, 640)
ICON_LISTS = {'favorites': 512, 'recent': 24}  # the most icons each list holds


def window_geometry(screen, saved_file=WINDOW_FILE):
    """Width, height, x and y for the editor window: the last one used, kept on the screen, or one that fits the screen.

    x and y are None when nothing is saved; the window then fills the work area once it is shown.
    """
    sw, sh = screen.width, screen.height
    try:
        saved = json.loads(saved_file.read_text(encoding='utf-8'))
        width = max(min(int(saved['width']), sw), min(MIN_WINDOW[0], sw))  # a minimized window reports a tiny size
        height = max(min(int(saved['height']), sh), min(MIN_WINDOW[1], sh))
        x = min(max(int(saved['x']), screen.x), screen.x + sw - width)  # a window closed off-screen comes back on it
        y = min(max(int(saved['y']), screen.y), screen.y + sh - height)
        return width, height, x, y
    except (OSError, ValueError, KeyError, TypeError):
        return min(1600, int(sw * .92)), min(1000, int(sh * .88)), None, None


def save_window_geometry(geometry, saved_file=WINDOW_FILE):
    if {'width', 'height', 'x', 'y'} <= geometry.keys():
        try:
            saved_file.write_text(json.dumps(geometry), encoding='utf-8')
        except OSError:
            pass


def open_window(launch_url):
    """Open the editor in a native window (Windows: WebView2); anything else, or a failure, opens a browser tab. Returns
    False for the browser. `launch_url()` gives an address with a one-time code: the browser gets one of its own, since
    a window that failed after it had loaded the page has used the first."""
    if load('editor_window').open_native_window(launch_url(), window_geometry, save_window_geometry, MIN_WINDOW, ROOT):
        return True
    webbrowser.open(launch_url())
    return False


def write_json(path, value):
    config_store.write_atomic(path, json.dumps(value).encode('utf-8'))


class Conflict(ValueError):
    pass


PROGRAMS_TTL = 60
_programs_cache = (0.0, None)


def installed_programs():
    """The program list, kept for a minute: each pick of a program asks for it and the scan runs PowerShell."""
    global _programs_cache
    taken, programs = _programs_cache
    if programs is None or time.monotonic() - taken > PROGRAMS_TTL:
        programs = scan_programs()
        _programs_cache = (time.monotonic(), programs)
    return [dict(item) for item in programs]


def scan_programs():
    """Return the programs of the system's menu (Windows: Start menu and Store apps; Linux: .desktop entries)."""
    return load('shell').scan_programs()


def shortcut_target(path):
    return load('shell').shortcut_target(path)


# The user registers this. The sign-in uses the editor's own port: Spotify takes any port of 127.0.0.1 as long as the rest matches.
SPOTIFY_REDIRECT = 'http://127.0.0.1:8000/spotify-callback'


def serial_ports():
    try:
        from serial.tools import list_ports
        return list(list_ports.comports())
    except Exception:  # the same as host_runtime.port_baud: a driver that cannot be listed
        return []


class PanelFirmware:
    """The editor's part that finds the panel, on USB or Wi-Fi, and installs its firmware. Editor holds the state."""

    def firmware_folders(self):
        return [ROOT / 'dist', ROOT / 'firmware', ROOT / 'host/firmware']

    def firmware_list(self):
        status = self.status().get('device', {})
        version_file = ROOT / 'VERSION'
        return {'packages': firmware_update.find_packages(self.firmware_folders(), SUPPORTED_PROTOCOLS),
                'device': {'firmware': status.get('firmware'), 'protocol': status.get('protocol'), 'board': status.get('board'),
                           'connected': bool(status.get('connected')),
                           'link': 'wifi' if str(status.get('port') or '').startswith('wifi:') else 'usb'},
                'host': version_file.read_text(encoding='utf-8').strip() if version_file.is_file() else None,
                'names': firmware_update.BOARD_NAMES, 'job': dict(self.firmware_job)}

    @staticmethod
    def identify_panel(port):
        # get_info of the panel on the USB port `port`; None when it stays silent; PackageError for another device.
        try:
            panel = PanelSerial(port, lambda *_: None)
        except DeviceRejected as exc:
            if exc.kind == 'silent':
                return None
            if exc.kind == 'protocol':  # for example the Wi-Fi beta: only a full install replaces it
                info = exc.info or {}
                return {'boardId': info.get('boardId', firmware_update.BOARD_ID), 'firmwareVersion': None, 'protocolUnknown': True}
            raise firmware_update.PackageError(str(exc)) from exc
        except OSError as exc:
            if isinstance(exc, getattr(serial, 'SerialTimeoutException', ())):
                return None  # the port opened but takes no data: a blank board, whose bootloader only prints
            raise firmware_update.InstallError(f'{port} could not be opened: {exc}') from exc
        info = dict(panel.info)
        panel.close()
        return info

    def install_firmware(self, data):
        path, mode, force = data.get('package'), data.get('mode', 'app'), data.get('force', False)
        if not isinstance(path, str) or mode not in ('app', 'full') or type(force) is not bool:
            raise ValueError('Choose a firmware package and an install mode')
        package = firmware_update.load_package(Path(path), SUPPORTED_PROTOCOLS)
        if not self.firmware_lock.acquire(blocking=False):
            raise ValueError('A firmware install or a Tessera update is already running. Try again when it is done.')
        self.firmware_job = {'state': 'running', 'stage': 'checking', 'percent': 0, 'version': package.version}
        try:
            threading.Thread(target=self.run_firmware_install, args=(package, mode, force),
                             name='firmware-install', daemon=True).start()
        except Exception as exc:
            self.firmware_job = {'state': 'failed', 'error': str(exc) or type(exc).__name__}
            self.firmware_lock.release()
            raise
        return {'message': f'Installing firmware {package.version} ...'}

    def ask_panel(self, port):
        """identify_panel for the port an install uses. A pinned port that does not open is named as the pinned one:
        the panel is not looked for elsewhere, so a panel that now has another port name is the likeliest cause."""
        try:
            return self.identify_panel(port)
        except firmware_update.InstallError as exc:
            if port != host_runtime.pinned_port(self.path.parent):
                raise
            raise firmware_update.InstallError(
                f'{exc}. Tessera is set to use only {port}. If the panel has another port now, choose it in '
                'Program settings.') from exc

    def firmware_port(self):
        # The first candidate is only COM4 when no panel is remembered, so it is not trusted: the port whose device
        # answers as a panel wins. Without an answer (a blank panel) only a lone Espressif port is used, so an install
        # on a panel that does not answer never writes to another device or a second ESP32.
        # A port the user pinned is the only one used, whatever answers there: install() still checks what it is.
        pinned = host_runtime.pinned_port(self.path.parent)
        if pinned:
            return pinned
        try:
            installed = host_runtime._installed_ports()
            espressif = sorted(host_runtime._espressif_ports())
        except (ImportError, OSError):
            installed, espressif = {}, []
        ports = [port for port in host_runtime.candidate_ports(host_runtime.DEFAULT_PORT,
                                                               ROOT / 'host/deck-device.local.json', installed, espressif)
                 if port in installed]
        rejected = set()
        for port in ports:
            try:
                if self.identify_panel(port) is not None:
                    return port
            except firmware_update.PackageError:
                rejected.add(port)  # another device answered: never flash it, not even as the lone Espressif port
            except firmware_update.InstallError:
                continue  # a port that is busy: try the next one
        if len(espressif) == 1 and espressif[0] not in rejected:
            return espressif[0]
        if not ports:
            raise firmware_update.InstallError('No USB port was found. Connect the panel with the USB cable.')
        raise firmware_update.InstallError(f'No Tessera panel answered on {", ".join(ports)}. Unplug the other '
                                           'USB serial devices, or connect only the panel, and try again.')

    def open_wifi_panel(self):
        """The panel over this computer's own Wi-Fi link (docs/WIFI.md). The host must be stopped: one link per device."""
        import panel_link
        return panel_link.open_wifi(self.path.parent, lambda *_: None)[0]

    def wifi_port(self):
        """'wifi:<address>' when this computer is paired and the panel answers on the network. None when it is not
        paired, or a USB port is pinned (then only that port counts, as for the host)."""
        if host_runtime.pinned_port(self.path.parent) or self.wifi_unpaired():
            return None
        try:
            with contextlib.closing(self.open_wifi_panel()) as panel:
                return panel.ser.port
        except (OSError, ValueError) as exc:
            raise firmware_update.InstallError(str(exc)) from exc

    def install_target(self, mode):
        """Where the panel is: its USB port when a cable is in, otherwise its Wi-Fi address (an update only)."""
        try:
            port, usb = self.firmware_port(), None
        except firmware_update.InstallError as exc:
            port, usb = None, exc
        if mode != 'app':  # everything, bootloader included: only the cable can do that
            if usb:
                raise usb
            return port
        # A lone USB device that stays silent is something else when the panel answers on Wi-Fi
        if port and (self.wifi_unpaired() or self.answers(port)):
            return port
        try:
            wifi = self.wifi_port()
        except firmware_update.InstallError as exc:
            if port:
                return port
            raise firmware_update.InstallError(f'{usb} {exc}') from exc
        if wifi or port:
            return wifi or port
        raise usb

    def wifi_unpaired(self):
        try:
            import panel_link
        except ImportError:  # no cryptography package: USB only
            return True
        return not panel_link.LinkSettings(self.path.parent).paired()

    def answers(self, port):
        try:
            return self.identify_panel(port) is not None
        except (firmware_update.PackageError, firmware_update.InstallError):
            return True  # something is there: install() asks again and says what is wrong

    def usb_ports(self):
        """What Program settings shows for the USB port: the pinned port and the serial ports that are there. Opens none of them."""
        listed = sorted((item for item in serial_ports() if item.vid is not None), key=lambda item: item.device)  # USB devices: not the PC's 32 ttyS names, not COM1
        ports = [{'port': item.device, 'name': item.description or item.device,
                  'panel': item.vid in host_runtime.PANEL_VIDS} for item in listed]
        if IS_LINUX:
            # A ttyUSB number goes to whichever device is plugged in first. A link keeps its name: the one under
            # by-id that the system makes, and one in /dev from a udev rule of the user's own (/dev/ttyTesseraDeck).
            for link in sorted(Path('/dev').glob('*')) + sorted(Path('/dev/serial/by-id').glob('*')):
                device = next((item for item in ports if link.is_symlink() and item['port'] == os.path.realpath(link)), None)
                if device:
                    ports.append({'port': str(link), 'name': f'{link} · fixed name of {device["port"]}', 'panel': device['panel']})
        pinned = host_runtime.stored_pin(self.path.parent)
        # a udev link the user wrote is not in the list, yet the device behind it may be
        present = bool(pinned) and any(item.device == device_name(pinned) for item in listed)
        return {'pinned': pinned, 'present': present, 'variable': os.environ.get('TESSERA_PORT', '').strip() or None,
                'example': host_runtime.PORT_EXAMPLE, 'ports': ports}

    def pin_usb_port(self, data):
        port = data.get('port')
        if not isinstance(port, str):
            raise ValueError('Choose a USB port')
        if self.firmware_job.get('state') == 'running':
            raise ValueError('The panel firmware is being installed. Change the USB port when it is done.')
        variable = os.environ.get('TESSERA_PORT', '').strip()
        with self.lock:
            pinned = host_runtime.pin_port(self.path.parent, port)
            # A connected host keeps its port: start it again so the choice counts now. With TESSERA_PORT set the
            # host uses that port either way, so it is left running.
            if not variable and self.controller.processes():
                self.controller.stop()
                self.controller.start()
        if variable:
            message = (f'Saved, but Tessera keeps using {variable}: the environment variable TESSERA_PORT is set. '
                       'Remove it and start Tessera again to use the port chosen here.')
        else:
            message = f'Tessera now uses only {pinned}.' if pinned else 'Tessera finds the panel by itself again.'
        return dict(self.usb_ports(), message=message)

    @staticmethod
    def usb_device(port):
        # The pyserial listing entry of `port` (vid, description), or None when it cannot be listed.
        device = device_name(port)
        return next((item for item in serial_ports() if item.device == device), None)

    def detect_panel(self, restart=False):
        """What is on the USB port when the host has no panel: the board and firmware if it answers, otherwise the
        chip from the ROM bootloader and the boards it can be. The host is stopped meanwhile, as for an install.

        Asking the chip restarts the device. A silent USB serial adapter (CH340) may be an Arduino or a 3D printer,
        so for one the answer is {'port', 'ask': its description} until the user agrees (restart=True)."""
        if not self.firmware_lock.acquire(blocking=False):
            raise ValueError('A firmware install or a Tessera update is already running. Try again when it is done.')
        was_running = False
        try:
            was_running = bool(self.controller.processes())
            self.pause_host(was_running)
            port = self.install_target('app')
            self.restart_agreed = port if restart else None
            info = self.identify_wifi() if port.startswith('wifi:') else self.ask_panel(port)
            if info is not None:
                board = info.get('boardId', firmware_update.BOARD_ID)
                found = {'port': port, 'board': board, 'firmware': info.get('firmwareVersion'), 'boards': [board]}
            else:
                device = self.usb_device(port)
                if device is not None and device.vid != ESPRESSIF_VID and not restart:
                    return {'port': port, 'ask': device.description or port}
                found = dict(firmware_update.detect_chip(port), port=port)
            self.found_boards = found['boards']
            return found
        finally:
            try:
                self.resume_host(was_running)
            finally:
                self.firmware_lock.release()

    def pause_host(self, running):
        # the tray greys out Start host and holds its "host is not running" notice while this file exists; the editor
        # still refuses Start without it, so a file that cannot be written does not stop the work
        with contextlib.suppress(OSError):
            FIRMWARE_FLAG_PATH.write_text(json.dumps({'pid': os.getpid()}), encoding='utf-8')
        if running:
            self.controller.stop()  # the host is the only owner of the link to the panel

    def resume_host(self, was_running):
        FIRMWARE_FLAG_PATH.unlink(missing_ok=True)  # before the restart, which the flag would refuse
        if was_running:
            self.controller.start()

    def identify_wifi(self):
        try:
            with contextlib.closing(self.open_wifi_panel()) as panel:
                return dict(panel.info)
        except (OSError, ValueError) as exc:
            raise firmware_update.InstallError(f'The panel did not answer on Wi-Fi: {exc}') from exc

    def identify_for_install(self, port):
        # identify_panel for an install, which restarts the device: a silent USB serial adapter only after the user
        # agreed to that in the look (detect_panel), as it may be an Arduino or a 3D printer.
        if port.startswith('wifi:'):
            return self.identify_wifi()
        info = self.ask_panel(port)
        device = self.usb_device(port) if info is None and port != self.restart_agreed else None
        if device is not None and device.vid != ESPRESSIF_VID:
            name = device.description or port
            raise firmware_update.InstallError(
                f'{name if port in name else f"{name} on {port}"} does not answer as a Tessera panel, and installing '
                'restarts it. If it is the panel, choose "Look for the panel again" and agree to the restart. If it is '
                'a 3D printer or another device, unplug it and connect only the panel.')
        return info

    def run_firmware_install(self, package, mode, force):
        was_running = False
        outcome = {'state': 'failed', 'error': 'The install was interrupted'}
        try:
            was_running = bool(self.controller.processes())
            self.pause_host(was_running)

            def progress(stage, percent):
                self.firmware_job = dict(self.firmware_job, stage=stage, percent=round(percent))

            port, ota = self.install_target(mode), None
            if port.startswith('wifi:'):
                def ota(_, data, percent):
                    firmware_update.wifi_ota(self.open_wifi_panel, data, percent, package.version)
                self.firmware_job = dict(self.firmware_job, link='wifi')
            result = firmware_update.install(package, port, self.identify_for_install, mode, force, progress, ota=ota)
            outcome = {'state': 'done', 'stage': 'done', 'percent': 100, 'result': result}
        except Exception as exc:  # whatever went wrong, the job must not stay "running" forever
            outcome = {'state': 'failed', 'error': str(exc) or type(exc).__name__}
        finally:
            # the outcome is published after the restart, so the dialog never says the host is back before it is
            try:
                self.resume_host(was_running)
                if was_running:
                    outcome['restarted'] = True
            except Exception as exc:
                outcome['restart_error'] = str(exc) or type(exc).__name__
            self.firmware_job = dict(self.firmware_job, **outcome)
            self.firmware_lock.release()


def check_editor_fields(config):
    """Bound editor-only fields before they reach the shared action engine."""
    for name, profile in config['profiles'].items():
        if not name.strip() or len(name) > 100:
            raise ValueError('Use a profile name of 1-100 characters')
        if any(not isinstance(item, str) for item in profile.get('match', [])):
            raise ValueError('Program rules must be text')
        for page, buttons in profile['pages'].items():
            if not page.strip() or len(page) > 100:
                raise ValueError('Use a page name of 1-100 characters')
            for button in buttons:
                icon = button.get('icon', 'ok')
                if not isinstance(icon, str):
                    raise ValueError('The icon must be a name')
                if icon.startswith('lc:') and icon not in icon_ids():
                    raise ValueError('The icon is not in the installed icon pack')
                for action in button.get('actions', []):
                    if action['type'] == 'delay' and type(action.get('ms', 100)) is not int:
                        raise ValueError('The delay must be a whole number of milliseconds')


def without_tray_settings(config):
    """A copy without what the tray menu writes (display.brightness and notifications), and those values."""
    config, taken = copy.deepcopy(config), {}
    if not isinstance(config, dict):
        return config, taken
    display = config.get('display')
    if isinstance(display, dict) and 'brightness' in display:
        taken['brightness'] = display.pop('brightness')
        if display == {}:
            del config['display']
    if 'notifications' in config:
        taken['notifications'] = config.pop('notifications')
    return config, taken


class Editor(PanelFirmware):
    def __init__(self, profiles=None, controller=None, dashboard=None):
        self.path = Path(profiles or ROOT / 'host/profiles.json')
        if not self.path.exists():  # first run: the window may open before the host has created the file
            Daemon.load_profiles(self.path)
        self.controller = controller or Controller()
        self.dashboard = dashboard
        self.lock = threading.RLock()
        self.assets = Assets(self.path)
        self.firmware_job = {'state': 'idle'}
        self.last_release = None  # what the last update check found; downloads never trust client-sent URLs
        self.found_boards = []  # what the last look at a panel that does not answer found (detect_panel)
        self.restart_agreed = None  # the port the user agreed to restart in the last look (detect_panel)
        self.firmware_lock = threading.Lock()
        self.served = {}  # revision -> the configuration read then, so a save can follow a tray brightness change
        self.port = 0  # the editor's own port, for the address T3 Code sends the browser back to (make_server sets it)
        self.open_url = webbrowser.open
        # The T3 Code sign-in runs here, so it answers at once and works while the host is stopped. It is never
        # started: the host's own T3Service sees the changed t3.local.json and signs in with it.
        self.t3 = T3Service(self.path.parent, log=lambda text: None)
        # The Google Tasks sign-in for the to-do screen, the same way: the host's TodoService reads todo.local.json.
        self.todo = TodoService(self.path.parent, log=lambda text: None)
        self.spotify = SpotifyService(self.path.parent, log=lambda text: None)  # and Spotify's
        self.grab = grab_app.Grab()  # the picture of the desktop for /grab/

    def _raw(self):
        # The file as it is on disk; empty when it is missing or locked, so a restore can still replace it.
        try:
            return self.path.read_bytes()
        except OSError:
            return b''

    def read(self):
        raw = self.path.read_bytes()
        config = validate_config(config_store.migrate(json.loads(raw)))
        revision = hashlib.sha256(raw).hexdigest()
        with self.lock:  # GET handlers run on several server threads
            self.served[revision] = copy.deepcopy(config)
            while len(self.served) > 16:
                del self.served[next(iter(self.served))]
        return {'config': self.assets.heal(config), 'revision': revision}

    def rebase(self, data, raw):
        """`data` on top of a file changed only in what the tray menu writes (display.brightness and
        notifications) since the editor read it: the editor keeps its edits, and the tray's value stays
        for each one the editor did not change itself. Anything else conflicts."""
        base = self.served.get(data.get('revision'))
        try:
            disk = config_store.migrate(json.loads(raw))
        except (ValueError, TypeError, KeyError, AttributeError):
            disk = None
        if base is None or disk is None or without_tray_settings(base)[0] != without_tray_settings(disk)[0]:
            raise Conflict('The configuration was changed in another window. Reload before saving.')
        config = copy.deepcopy(data['config'])
        if isinstance(config, dict):
            mine, before, tray = without_tray_settings(config)[1], without_tray_settings(base)[1], without_tray_settings(disk)[1]
            for key in ('brightness', 'notifications'):
                if mine.get(key, Conflict) != before.get(key, Conflict):
                    continue  # changed in the editor: the editor's value wins
                target = config.setdefault('display', {}) if key == 'brightness' else config
                if not isinstance(target, dict):
                    continue
                if key in tray:
                    target[key] = tray[key]
                else:
                    target.pop(key, None)
        return dict(data, config=config, revision=hashlib.sha256(raw).hexdigest())

    def read_for_editor(self):
        """read(), or the bundled defaults with an `error` when profiles.json is broken or from a newer Tessera.

        The editor needs some configuration to open at all, and opening is how the user reaches Restore backup.
        The revision is the broken file's, and save() refuses to overwrite it except by a restore.
        """
        # the grid of the last panel the host saw: what the editor shows and makes new pages for until the host reports one
        grid = key_grid.stamp(key_grid.load_last_grid(self.path.with_name(key_grid.LAST_GRID_FILE)))
        try:
            return dict(self.read(), grid=grid)
        except (ValueError, TypeError, KeyError, AttributeError) as exc:
            raw = self._raw()
            defaults = validate_config(config_store.migrate(json.loads(seed_path(ROOT / 'host').read_bytes())))
            return {'config': defaults, 'revision': hashlib.sha256(raw).hexdigest(), 'grid': grid,
                    'error': f'profiles.json could not be read ({str(exc)[:200]}). Restore a backup or fix the file.'}

    def save(self, data, force_backup=False):
        with self.lock:
            raw = self._raw()
            if data.get('revision') != hashlib.sha256(raw).hexdigest():
                data = self.rebase(data, raw)
            try:
                previous = self.read()
            except (OSError, ValueError, TypeError, KeyError, AttributeError) as exc:
                # A broken (or newer) file may only be replaced by a restore, which keeps its bytes below.
                if not force_backup:
                    raise ValueError('profiles.json could not be read, so it is not overwritten. Restore a backup or fix the file.') from exc
                previous = None
            config = config_store.migrate(data['config'])
            validate_config(config)
            check_editor_fields(config)
            config_store.backup(self.path, force=force_backup)
            backup = self.path.with_name(self.path.stem + '-previous.local.json')
            if previous is not None:
                save_profiles(previous['config'], backup)
            elif raw:
                backup.write_bytes(raw)  # the unreadable file, kept byte for byte
            if self._raw() not in (raw, b''):
                # The tray, the host or the terminal saved during the checks above (the lock only holds this
                # program back), so this save starts over against their file and keeps or refuses their change.
                return self.save(data, force_backup)
            save_profiles(config, self.path)
            return self.read()

    def status(self):
        result = self.dashboard() if self.dashboard else self.controller.status()
        # The sign-in comes from the file, so it shows at once and while the host is stopped; lanes come from the host.
        t3 = {'connected': False, 'problem': '', 'waiting': 0, 'working': 0, 'lanes': [], **(result.get('t3') or {}),
              **self.account_state('t3')}
        todo = {'items': [], 'problem': '', 'synced': '', **(result.get('todo') or {}), **self.account_state('todo')}
        discord = {**(result.get('discord') or {}), **discord_rpc.setup(self.path.parent)}
        spotify = {'problem': '', **(result.get('spotify') or {}), **self.account_state('spotify')}
        return dict(result, discord=discord, t3=t3, todo=todo, spotify=spotify, autostart=autostart_enabled(), host_version=self.version())

    def wifi_command(self, command, data):
        """The Wi-Fi window: the running host owns the panel, so these go to its control API (docs/WIFI.md)."""
        # A status asks the panel twice; a change asks up to four times (5 s each) and may wait for a status first.
        return self.host_call(command, {key: data[key] for key in WIFI_COMMANDS[command] if key in data},
                              15.0 if command == 'wifi' else 45.0,
                              'The panel is slow to answer. Close this window and open it again to see whether it took the change.')

    def host_call(self, command, sent, timeout, slow):
        """A command only the running host can do; `slow` is the message when it does not answer in time."""
        import deckctl
        try:
            info = deckctl.load_info()
        except deckctl.DeckctlError:
            raise ValueError('The Tessera background service is not running. Start it from the tray icon.') from None
        try:
            return deckctl.call(info, 'POST', '/v1/' + command, sent, timeout=timeout)
        except deckctl.DeckctlError as exc:
            cause = exc.__cause__
            if isinstance(cause, TimeoutError) or isinstance(getattr(cause, 'reason', None), TimeoutError):
                raise ValueError(slow) from None
            raise ValueError(str(exc).removeprefix('The host rejected the request: ')) from None

    def account_state(self, name):
        service = getattr(self, name)
        state = {'url': service.url()} if name == 't3' else {'client_id': service.client_id()}
        state.update(signed_in=service.signed_in(), pending=service.login_waiting())
        if name == 'spotify':
            state['redirect'] = SPOTIFY_REDIRECT
        return state

    def account_command(self, command, data):
        """The T3 Code, To-do and Spotify pages: the address or client of the account, the sign-in in the browser, and
        signing out. T3 Code's sign-in is finished here with the address the user copies, the others' by their callback."""
        name, _, action = command.partition('-')
        service = getattr(self, name)

        def text(key):
            return str(data.get(key, ''))
        if action == 'sign-in':
            if not self.port:
                raise ValueError('Open the editor from Tessera to sign in')
            address = service.begin_login(f'http://127.0.0.1:{self.port}/{name}-callback')
            # The default browser, not this window: the user is signed in to the account there and approves there.
            with contextlib.suppress(Exception):  # no browser: the page shows the address to open by hand
                self.open_url(address)
            return dict(self.account_state(name), address=address)
        if action == 'address':
            service.set_url(text('url'))
        elif action == 'finish':
            service.finish_login(text('address'))
        elif command == 'todo-client':
            service.set_client(text('client_id'), text('client_secret'))
        elif command == 'spotify-client':
            service.set_client(text('client_id'))
        elif action == 'cancel':
            service.cancel_login()
        elif action == 'sign-out':
            service.sign_out()
        return self.account_state(name)

    def programs(self):
        return {'programs': installed_programs()}

    def program_details(self, target, allowed_only=True):
        if not isinstance(target, str) or not target.strip() or len(target) > 2048:
            raise ValueError('Choose a valid program')
        programs = installed_programs()
        allowed = {item['target'] for item in programs}
        if allowed_only and target not in allowed:
            raise ValueError('The program is not in the local program list')
        info = load('programs').describe(target)
        matched = next((item for item in programs if item['target'] == target), None)
        try:
            icon = self.assets.import_program_icon(target)['id']
        except (ValueError, OSError):
            icon = 'folder'
        return {'name': matched['name'] if matched else info['name'], 'target': target, 'process': info['process'],
                'icon': icon, 'reuse': bool(info['process'])}

    def icon_preferences(self, data=None):
        path = self.path.with_name('icon-library.local.json')
        if data is None:
            try:
                data = json.loads(path.read_text(encoding='utf-8'))
            except (OSError, ValueError):
                data = {}
            stored = {key: data.get(key) if isinstance(data, dict) else None for key in ICON_LISTS}
            return {key: [value for value in (stored[key] if isinstance(stored[key], list) else [])
                          if isinstance(value, str) and value in icon_ids()][:limit] for key, limit in ICON_LISTS.items()}
        result = {}
        for key, limit in ICON_LISTS.items():
            values = data.get(key, [])
            if not isinstance(values, list) or len(values) > limit or any(not isinstance(v, str) or v not in icon_ids() for v in values):
                raise ValueError('Invalid icon list')
            result[key] = list(dict.fromkeys(values))
        with self.lock:
            write_json(path, result)
        return result

    def dry_run(self, data):
        # What pressing a button would do, explained without doing any of it.
        groups = {key: data.get(key) for key in ('actions', 'hold_actions', 'double_actions') if data.get(key) is not None}
        if not groups or any(not isinstance(value, list) or len(value) > 50
                             or any(not isinstance(item, dict) for item in value) for value in groups.values()):
            raise ValueError('Send the button actions as lists of at most 50 steps')
        status = self.status()
        variables = status.get('variables') or {}
        return {key: preview(value, variables, plugins=status.get('plugins')) for key, value in groups.items()}

    def version(self):
        version_file = ROOT / 'VERSION'
        return version_file.read_text(encoding='utf-8').strip() if version_file.is_file() else '0.0.0'

    def check_updates(self):
        try:
            # without a panel that says which board it is: the one board the chip on the USB port can be, if it was looked up
            found = self.found_boards[0] if len(self.found_boards) == 1 else None
            self.last_release = updates.check(self.version(), board=self.status().get('device', {}).get('board') or found)
        except OSError as exc:
            raise ValueError('GitHub could not be reached. Check your internet connection.') from exc
        return self.last_release

    def download_firmware(self):
        if not self.last_release:
            raise ValueError('Check for updates first')
        try:
            path = updates.download_firmware(self.last_release, ROOT / 'firmware')
        except OSError as exc:
            raise ValueError('The download failed. Check your internet connection and try again.') from exc
        return {'path': str(path), 'message': f'Downloaded and verified {path.name}. Choose it in the firmware list.'}

    def install_host_update(self):
        """Download the program of the release the check found and unpack it over this folder. Profiles, icons and
        backups are not in a release and stay. The running programs keep the old code until they are started again."""
        if not self.last_release:
            raise ValueError('Check for updates first')
        if not self.last_release.get('newer'):
            raise ValueError('This is already the newest version')
        if os.environ.get('TESSERA_PACKAGED'):
            raise ValueError('This Tessera comes from a package. Update it with your package manager, '
                             'for example yay -Syu tessera-deck for the AUR package.')
        if not self.firmware_lock.acquire(blocking=False):
            # the restart ends this editor, and with it the install: esptool would be cut off mid-write
            raise ValueError('The panel firmware is being installed. Update Tessera when it is done.')
        try:
            import tempfile
            try:
                with tempfile.TemporaryDirectory() as folder:
                    written = updates.install_host(updates.download_host(self.last_release, Path(folder)), ROOT)
            except PermissionError as exc:
                raise ValueError(f'A file is in use and could not be replaced: {Path(exc.filename or "").name}. '
                                 'Quit Tessera from the tray icon, start it again and update once more.') from exc
            except OSError as exc:
                raise ValueError('The update could not be downloaded or written. Check your internet connection and try again.') from exc
            except zipfile.BadZipFile as exc:
                raise ValueError('The update file cannot be read as a zip; nothing was changed.') from exc
            latest = self.last_release['latest']
            # the restart has no console, so a failed package step would go unseen: run it here, where the dialog can say so
            step = subprocess.run([str(venv_python(ROOT)), str(ROOT / 'host/setup_tool.py'), 'ensure'], capture_output=True, text=True,
                                  errors='replace', creationflags=NO_WINDOW, stdin=subprocess.DEVNULL)
            if step.returncode != 0:
                detail = ' '.join((step.stdout + step.stderr).split())[-300:]
                raise ValueError(f'Tessera {latest} is in place, but its packages could not be installed: {detail} '
                                 'The update will finish when Tessera is started with a network connection.')
            self.restart_soon()
        except BaseException:
            self.firmware_lock.release()
            raise
        # the lock stays held on success: the restart ends this editor in a moment and would cut off an install started now
        return {'version': latest, 'files': written,
                'message': f'Tessera {latest} is in place. This window closes and opens again in a few seconds. '
                           'Then update the panel here if this dialog offers newer firmware.'}

    @staticmethod
    def restart_soon():
        """Start Tessera again from the files that were just unpacked: its own process, so it outlives this one."""
        subprocess.Popen([sys.executable, str(ROOT / 'host/setup_tool.py'), 'restart'], cwd=str(ROOT),
                         creationflags=NO_WINDOW | DETACHED, start_new_session=not IS_WINDOWS,
                         stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def export_diagnostics(self):
        try:
            config = self.read()['config']
        except (OSError, ValueError, TypeError, KeyError, AttributeError):
            config = None  # a broken profile file is when the bundle is needed most
        target = diagnostics.build(ROOT / 'diagnostics', config, self.status(), self.version(),
                                   ROOT / 'host/deck.local.log')
        open_path(target.parent)
        return {'path': str(target), 'message': f'Saved {target.name} in the diagnostics folder. It contains no button contents.'}

    def plugin_list(self):
        # Installed plugins with their configuration and, when the host runs, their live state.
        manifests, problems = plugins.discover(ROOT / 'plugins')
        live = {item['id']: item for item in self.status().get('plugins', [])}
        configured = self.read()['config'].get('plugins', {})
        rows = []
        for manifest in manifests:
            entry = configured.get(manifest.id, {})
            enabled = bool(entry.get('enabled'))
            state = live.get(manifest.id, {})
            rows.append({'id': manifest.id, 'name': manifest.name, 'version': manifest.version,
                         'permissions': sorted(manifest.permissions), 'command': list(manifest.command), 'settings': manifest.settings, 'enabled': enabled,
                         'values': entry.get('settings', {}),
                         'state': state.get('state', 'starting' if enabled else 'disabled') if enabled else 'disabled',
                         'error': state.get('error', '')})
        return {'plugins': rows, 'problems': problems}

    def restore_backup(self, name):
        # Put a backup back in place; the configuration it replaces is backed up first.
        config = config_store.read_backup(self.path, name)
        validate_config(config)
        # The raw hash, not read(): the file being replaced may be the broken one this restore is for.
        return self.save({'config': config, 'revision': hashlib.sha256(self._raw()).hexdigest()}, force_backup=True)

    SETUP_KEYS = {'welcome_done': bool, 'key_edited': bool, 'key_pressed': bool, 'firmware_hint_dismissed': str}

    def setup_state(self, changes=None):
        """First-run flags in setup.local.json. The first read writes the file, so the answer stays put:
        a deck that still equals the starter set is a first run, an edited one (an upgrade) is not."""
        path = self.path.with_name('setup.local.json')
        with self.lock:
            try:
                state = json.loads(path.read_text(encoding='utf-8'))
                if not isinstance(state, dict):
                    raise ValueError
            except (OSError, ValueError):
                seed = seed_path(self.path.parent)
                state = {'welcome_done': not seed.exists() or self._raw() != seed.read_bytes()}
                changes = changes or {}
            state = {key: value for key, value in state.items() if type(value) is self.SETUP_KEYS.get(key)}
            if changes is not None:
                for key, value in changes.items():
                    if type(value) is not self.SETUP_KEYS.get(key):
                        raise ValueError('Unknown setup setting')
                state.update(changes)
                write_json(path, state)
            return state

    def send_to_host(self, command):
        with self.lock:
            write_json(ROOT / 'host/deck-command.local.json', command)

    def host_log(self, data):
        lines = data.get('lines')
        return {'log': diagnostics.log_tail(ROOT / 'host/deck.local.log', lines if isinstance(lines, int) else 200)}

    def choose_grid(self, data):
        """The editor's grid choice: the host sends it to the panel, which keeps it."""
        grid = key_grid.parse_grid(data.get('grid'))
        if grid not in [key_grid.parse_grid(item) for item in self.status().get('device', {}).get('grids') or []]:
            raise ValueError('Connect a panel that offers this grid, and start the host first.')
        self.send_to_host({'grid': str(grid)})
        return {'message': f'The panel switches to {grid.cols} × {grid.rows} keys.'}

    def chosen_page(self, data):
        profiles = self.read()['config']['profiles']
        profile, page = data.get('profile'), data.get('page')
        if profile not in profiles or page not in profiles[profile]['pages']:
            raise ValueError('Choose a valid profile and page')
        return {'profile': profile, 'page': page}

    def show_page(self, data):
        self.send_to_host(self.chosen_page(data))
        return {'message': 'The page was sent to the host. The panel updates when USB is connected.'}

    def run_key(self, data):
        """Run now in the editor: the host shows the page and presses the key, as the panel would."""
        sent = self.chosen_page(data)
        button = data.get('button')
        grid = key_grid.load_last_grid(self.path.with_name(key_grid.LAST_GRID_FILE))  # a slot of the panel grid
        if type(button) is not int or not 1 <= button <= grid.keys:
            raise ValueError(f'Choose a key from 1 to {grid.keys}')
        if not self.status().get('device', {}).get('connected'):
            raise ValueError('Connect the panel and start the host first. The host runs the key.')
        self.send_to_host(dict(sent, press=button, at=time.time()))
        return {'message': f'Key {button} was sent to the host. The panel shows this page and runs it.'}

    def switch_host(self, command):
        if self.firmware_job.get('state') == 'running':
            # a host started between the panel check and esptool takes the COM port and breaks the flash
            raise ValueError('The panel firmware is being installed. The host starts again when it is done.')
        with self.lock:
            getattr(self.controller, command)()
        return {'message': 'The host has started.' if command == 'start' else 'The host has stopped.'}

    def open_terminal(self):
        subprocess.Popen([sys.executable, str(ROOT / 'host/tessera_terminal.py')], cwd=ROOT, creationflags=NEW_CONSOLE)
        return {'message': 'The deck terminal has been opened.'}

    def choose_autostart(self, data):
        enabled = data.get('enabled')
        if type(enabled) is not bool:
            raise ValueError('Choose whether automatic startup is on or off')
        set_autostart(enabled)
        return {'message': ('The USB host starts automatically at sign-in.' if enabled
                            else 'Automatic startup is turned off.')}

    def pick_file(self, data):
        kind = data.get('kind', 'file')
        if kind not in ('file', 'program', 'script'):
            raise ValueError('Unknown file picker')
        result = subprocess.run([sys.executable, str(ROOT / 'host/editor_file_picker.py'), kind],
                                capture_output=True, text=True, encoding='utf-8', timeout=180,
                                env=dict(os.environ, PYTHONUTF8='1'), creationflags=NO_WINDOW)
        if result.returncode:
            raise ValueError('The file picker could not be opened. You can paste the path into the field.')
        path = result.stdout.strip()
        if kind == 'program' and path:
            return self.program_details(path, allowed_only=False)
        return {'path': path}

    def edit_script(self, data):
        from action_runner import edit_script
        edit_script(str(data.get('path', '')))
        return {'message': 'The script was opened in your editor.'}

    def review_import(self, data):
        config, adjusted = adapt_to_this_system(data.get('config') or {})
        return {'findings': review(validate_config(config)), 'config': config, 'adjusted': adjusted}

    def command(self, command, data):
        run = COMMANDS.get(command)
        if run is None:
            raise ValueError('Unknown command')
        try:
            return run(self, command, data)
        except OSError as exc:
            if command in UNREACHABLE:
                raise ValueError(UNREACHABLE[command]) from exc
            raise


# The editor's Wi-Fi commands and the fields each passes on to the host.
WIFI_COMMANDS = {'wifi': (), 'wifi-pair': ('ssid', 'password', 'name'), 'wifi-forget': ('id',), 'wifi-clear': (),
                 'wifi-address': ('address',), 'wifi-server': ('name',), 'wifi-scan': ()}
# Each POST /api/command/<name>: (editor, name, data) -> the answer
COMMANDS = {
    'setup-state': lambda editor, name, data: editor.setup_state(),
    'setup-done': lambda editor, name, data: editor.setup_state(data),
    'host-log': lambda editor, name, data: editor.host_log(data),
    'update-check': lambda editor, name, data: editor.check_updates(),
    'update-download-firmware': lambda editor, name, data: editor.download_firmware(),
    'update-install-host': lambda editor, name, data: editor.install_host_update(),
    'diagnostics': lambda editor, name, data: editor.export_diagnostics(),
    **dict.fromkeys(('t3', 't3-address', 't3-sign-in', 't3-finish', 't3-cancel', 't3-sign-out',
                     'todo', 'todo-client', 'todo-sign-in', 'todo-cancel', 'todo-sign-out',
                     'spotify-client', 'spotify-sign-in', 'spotify-cancel', 'spotify-sign-out'), Editor.account_command),
    'discord-setup': lambda editor, name, data: discord_rpc.setup(editor.path.parent, data),
    'discord-browse': lambda editor, name, data: editor.host_call(
        name, {'server': data['server']} if data.get('server') else {}, 15.0, 'Discord did not answer. Try again.'),
    'plugins': lambda editor, name, data: editor.plugin_list(),
    'backups': lambda editor, name, data: {'backups': config_store.list_backups(editor.path)},
    'restore-backup': lambda editor, name, data: editor.restore_backup(data.get('name')),
    'keep-backup': lambda editor, name, data: {
        'name': config_store.keep_backup(editor.path, data.get('name'), data.get('keep') is True)},
    'dryrun': lambda editor, name, data: editor.dry_run(data),
    'iconify-search': lambda editor, name, data: {'icons': iconify.search(str(data.get('query', '')))},
    'iconify-svg': lambda editor, name, data: {'svg': iconify.svg(str(data.get('id', '')), str(data.get('color', '#FFFFFF')))},
    'weather-search': lambda editor, name, data: {'places': ambient.search_places(str(data.get('query', '')))},
    'usb-ports': lambda editor, name, data: editor.usb_ports(),
    'usb-port-pin': lambda editor, name, data: editor.pin_usb_port(data),
    'firmware-list': lambda editor, name, data: editor.firmware_list(),
    'firmware-detect': lambda editor, name, data: editor.detect_panel(data.get('restart') is True),
    'firmware-install': lambda editor, name, data: editor.install_firmware(data),
    'firmware-progress': lambda editor, name, data: {'job': dict(editor.firmware_job)},
    'review': lambda editor, name, data: editor.review_import(data),
    'sanitize': lambda editor, name, data: {
        'config': strip_executable(validate_config(adapt_to_this_system(data.get('config') or {})[0]))},
    **dict.fromkeys(WIFI_COMMANDS, Editor.wifi_command),
    'grid': lambda editor, name, data: editor.choose_grid(data),
    'activate': lambda editor, name, data: editor.show_page(data),
    'run-key': lambda editor, name, data: editor.run_key(data),
    **dict.fromkeys(('start', 'stop'), lambda editor, name, data: editor.switch_host(name)),
    'terminal': lambda editor, name, data: editor.open_terminal(),
    'autostart': lambda editor, name, data: editor.choose_autostart(data),
    'pick': lambda editor, name, data: editor.pick_file(data),
    'edit-script': lambda editor, name, data: editor.edit_script(data),
    'program': lambda editor, name, data: editor.program_details(data.get('target', '')),
    'grab-scan': lambda editor, name, data: editor.grab.scan(),
    'grab-run': lambda editor, name, data: grab_app.run_key(editor, data),
    'grab-problems': lambda editor, name, data: grab_app.problems(editor.read()['config']),
    'grab-pick': lambda editor, name, data: grab_app.pick(editor, data),
    'grab-editor': lambda editor, name, data: grab_app.open_editor(ROOT),
    'grab-close': lambda editor, name, data: editor.grab.close(),
}
UNREACHABLE = {
    **dict.fromkeys(('iconify-search', 'iconify-svg'), 'The icon service could not be reached. Check your internet connection.'),
    'weather-search': 'The city search could not be reached. Check your internet connection.'}


LAUNCH_CODE_SECONDS = 600  # an address nobody opened stops working; --no-browser prints one for you or a test
MAX_LAUNCH_CODES = 16
MAX_REQUEST = 1024 * 1024
MAX_IMAGE_REQUEST = 12 * MAX_REQUEST


class Keys:
    """Three kinds of key, so none is a long-lived bearer secret that a browser hands out:

    - token: the launcher's key. It stays in the private record file and travels only in the X-Deck-Token header.
    - launch codes: one-time codes in the address the window opens (#code). A copy left in the browser's history
      or on its command line is worthless once the page has used it.
    - sessions: what a page gets for its code. It keeps it in sessionStorage, which is per port, and sends it as
      the X-Deck-Session header. Cookies are shared by every port on 127.0.0.1, so a page another account serves
      on a free port would receive them; the cookie therefore only opens the icon previews, which an <img> needs.
    """

    def __init__(self, token):
        self.token = token
        self.launches = {}  # code -> time it was issued
        self.sessions = set()
        self.previews = set()
        self.lock = threading.Lock()

    def launch_code(self):
        now = time.monotonic()
        with self.lock:
            for code, issued in list(self.launches.items()):
                if now - issued > LAUNCH_CODE_SECONDS:
                    del self.launches[code]
            while len(self.launches) >= MAX_LAUNCH_CODES:
                del self.launches[next(iter(self.launches))]
            code = secrets.token_urlsafe(32)
            self.launches[code] = now
            return code

    def redeem(self, code):
        """(session, preview cookie) for a launch code, or None."""
        code = code.encode('utf-8', 'replace')
        with self.lock:
            issued = None
            for known_code in list(self.launches):  # constant-time compares; a code works once
                if secrets.compare_digest(known_code.encode(), code):
                    issued = self.launches.pop(known_code)
            if issued is None or time.monotonic() - issued > LAUNCH_CODE_SECONDS:
                return None
            session, preview = secrets.token_urlsafe(32), secrets.token_urlsafe(32)
            self.sessions.add(session)
            self.previews.add(preview)
            return session, preview

    def known(self, keys, supplied):
        supplied = supplied.encode('utf-8', 'replace')  # str raises on non-ASCII
        with self.lock:
            return bool(supplied) and any(secrets.compare_digest(key.encode(), supplied) for key in keys)

    def is_token(self, supplied):
        return secrets.compare_digest(supplied.encode('utf-8', 'replace'), self.token.encode('utf-8'))


def export_bundle(editor):
    config = editor.read()['config']
    shared, secrets_used = redact_secrets(config)
    return dict(shared, assets=editor.assets.export(config), redacted=secrets_used, left_out=export_left_out(config))


def process_names(editor):
    import psutil
    return {'names': sorted({process.info['name'].lower() for process in psutil.process_iter(['name'])
                             if process.info.get('name')})}


# What a page with a session can read
API_READS = {
    '/api/config': lambda editor: editor.read_for_editor(),
    '/api/status': lambda editor: editor.status(),
    '/api/icons': lambda editor: dict(icon_catalog(), preferences=editor.icon_preferences()),
    '/api/action-packs': lambda editor: action_pack_catalog(),
    '/api/export': export_bundle,
    '/api/processes': process_names,
    '/api/programs': lambda editor: editor.programs(),
    '/api/grab': lambda editor: editor.grab.read(),
}
CONTENT_TYPES = {'.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css', '.svg': 'image/svg+xml'}
GRAB_FILES = ('index.html', 'grab.css', 'model.js', 'words.js', 'desktop-api.js', 'grab.js', 'bricolage.woff2', 'commissioner.woff2')
SHARED_FILES = ('model.js', 'words.js', 'desktop-api.js')  # the Workbench uses these from the grab folder
# The pages with a folder of their own: the address -> {file name: its folder in WEB}
PAGES = {'grab': dict.fromkeys(GRAB_FILES, 'grab'),
         'bench': {**dict.fromkeys(('index.html', 'bench.css', 'data.js', 'gl.js', 'state.js', 'motion.js', 'scene.js', 'jobs.js',
                                    'input.js', 'frame.js', 'paper.js', 'bench.js', 'rubik.woff2'), 'bench'),
                   **dict.fromkeys(SHARED_FILES, 'grab')}}
# The accounts whose sign-in ends in the browser: the name on the page, what the panel then shows, the account's own error
ACCOUNTS = {'todo': ('Google Tasks', 'tasks', google_tasks.GoogleError),
            'spotify': ('Spotify', 'music', spotify_api.SpotifyError)}


def refuse_number(_):
    raise ValueError('Invalid number')


class Handler(BaseHTTPRequestHandler):
    timeout = REQUEST_TIMEOUT  # a client that stalls before or during its request must not hold a thread forever

    def log_message(self, *_):
        pass  # Never log user actions, paths or session tokens.

    def reply(self, raw, content_type, code=200, cache=False, cookie=None):
        self.send_response(code)
        # An image's name is the hash of its bytes, so it never changes; everything else is live.
        self.send_header('Cache-Control', 'private, max-age=86400, immutable' if cache else 'no-store')
        self.send_header('X-Content-Type-Options', 'nosniff')
        self.send_header('Referrer-Policy', 'no-referrer')
        self.send_header('Content-Security-Policy', "default-src 'self'; script-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' data:; connect-src 'self'; frame-ancestors 'none'; object-src 'none'; base-uri 'none'")
        self.send_header('Content-Type', content_type)
        self.send_header('Content-Length', str(len(raw)))
        if cookie:
            self.send_header('Set-Cookie', f'{self.preview_cookie()}={cookie}; HttpOnly; SameSite=Strict; Path=/api/image/')
        self.end_headers()
        self.wfile.write(raw)

    def json(self, value, code=200, cookie=None):
        raw = json.dumps(value, ensure_ascii=False, allow_nan=False).encode('utf-8')
        self.reply(raw, 'application/json; charset=utf-8', code, cookie=cookie)

    def page(self, service, content):
        """A page of its own for the browser tab a sign-in ends in; `content` is HTML."""
        self.reply(('<!doctype html><meta charset="utf-8"><meta name="viewport" content="width=device-width">'
                    f'<title>Tessera · {service}</title><body style="font:16px system-ui,sans-serif;max-width:40em;margin:3em auto;'
                    f'padding:0 16px;background:#101418;color:#e8eef2">{content}</body>').encode('utf-8'), 'text/html; charset=utf-8')

    def allowed(self):
        host = f'127.0.0.1:{self.server.server_port}'
        if self.headers.get('Host') != host:
            self.json({'error': 'Invalid local address'}, 403)
            return False
        origin = self.headers.get('Origin')
        if origin and origin != 'http://' + host:
            self.json({'error': 'Invalid origin'}, 403)
            return False
        return True

    def authenticated(self):
        keys = self.server.keys
        return keys.known(keys.sessions, self.headers.get('X-Deck-Session', ''))

    def preview_cookie(self):
        return f'deck_preview_{self.server.server_port}'

    def may_preview(self):
        cookie = SimpleCookie()
        try:
            cookie.load(self.headers.get('Cookie', ''))
            supplied = cookie[self.preview_cookie()].value
        except Exception:  # none, or one that cannot be read
            supplied = ''
        return self.server.keys.known(self.server.keys.previews, supplied)

    def do_GET(self):
        if not self.allowed():
            return
        path, question, query = self.path.partition('?')
        if path == '/t3-callback':
            return self.t3_callback()
        if path == '/todo-callback':
            return self.account_callback('todo', query)
        if path == '/spotify-callback' and question:
            return self.account_callback('spotify', query)
        if self.path.startswith('/api/image/'):
            return self.image()
        if self.path in API_READS:
            return self.api_read()
        page, slash, name = path[1:].partition('/')
        if slash and page in PAGES:
            return self.page_file(page, name or 'index.html')
        files = {'/': 'index.html', '/core.js': 'core.js', '/app.js': 'app.js', '/dialogs.js': 'dialogs.js',
                 '/style.css': 'style.css',
                 '/streamdeck.css': 'streamdeck.css', '/cockpit.css': 'cockpit.css', '/logo-mark.svg': 'logo-mark.svg'}
        if self.path not in files:
            return self.json({'error': 'Not found'}, 404)
        file = WEB / files[self.path]
        self.reply(file.read_bytes(), CONTENT_TYPES[file.suffix] + '; charset=utf-8')

    def page_file(self, page, name):
        folder = PAGES[page].get(name)
        file = WEB / (folder or page) / name
        if not folder or not file.is_file():
            return self.json({'error': 'Not found'}, 404)
        self.reply(file.read_bytes(), 'font/woff2' if file.suffix == '.woff2' else CONTENT_TYPES[file.suffix] + '; charset=utf-8')

    def image(self):
        if not self.may_preview() and not self.authenticated():
            return self.json({'error': 'Invalid session'}, 401)
        if self.path.partition('?')[0] == '/api/image/grab':  # under /api/image/, where the preview cookie is sent
            shot = self.server.editor.grab.last
            return self.reply(shot['image'], 'image/png') if shot else self.json({'error': 'There is no picture yet'}, 404)
        try:
            raw = self.server.editor.assets.preview(self.path.removeprefix('/api/image/'))
        except (ValueError, OSError):
            return self.json({'error': 'The image does not exist'}, 404)
        self.reply(raw, 'image/png', cache=True)

    def api_read(self):
        if not self.authenticated():
            return self.json({'error': 'Open the editor from Tessera.cmd'}, 401)
        try:
            self.json(API_READS[self.path](self.server.editor))
        except (ValueError, OSError, TypeError) as exc:
            message = str(exc) if isinstance(exc, ValueError) else ''
            self.json({'error': message or 'Could not read the local configuration'}, 400)

    def t3_callback(self):
        """Where T3 Code sends the browser after the approval. It changes nothing: the user copies the address
        into the editor's T3 Code page, which checks it against the sign-in it started."""
        address = html.escape(f'http://127.0.0.1:{self.server.server_port}{self.path}'[:t3_link.MAX_REDIRECT])
        denied = 'error=' in self.path and 'code=' not in self.path
        self.page('T3 Code', (
            '<h1>T3 Code did not approve Tessera</h1><p>Go back to Tessera and start the sign-in again.</p>' if denied else
            '<h1>Approved</h1><p>Copy the whole address below (or from the address bar) and paste it into '
            'Tessera’s T3 Code page, then press <b>Finish</b>. You can close this tab afterwards.</p>')
            + f'<p><textarea readonly rows="4" style="width:100%;font:13px monospace;background:#1b2228;color:#e8eef2;'
              f'border:1px solid #3a4950;border-radius:6px;padding:8px">{address}</textarea></p>')

    def account_callback(self, name, query):
        """Where Google or Spotify sends the browser after the sign-in. The answer carries the state of the sign-in the
        editor started (unguessable, checked by the account's finish_login), so it is finished here, no copying needed."""
        service, shown, account_error = ACCOUNTS[name]
        try:
            getattr(self.server.editor, name).finish_login(query)
            title, message = f'Signed in to {service}', f'Tessera can now show your {shown} on the panel. You can close this tab.'
        except (account_error, ValueError, OSError) as error:
            title, message = 'The sign-in did not finish', f'{error}. Go back to Tessera and start it again.'
        self.page(service, f'<h1>{html.escape(title)}</h1><p>{html.escape(message)}</p>')

    def open_session(self, issued, data):
        if issued:
            session, preview = issued
            return self.json({'ok': True, 'session': session}, cookie=preview)
        # the launcher asks for a code when it opens a window on this editor
        self.json({'ok': True, 'launch': self.server.keys.launch_code()} if data.get('launch') is True else {'ok': True})

    def do_POST(self):
        if not self.allowed():
            return
        session, issued = self.path == '/api/session', None
        if session:
            launch = self.headers.get('X-Deck-Launch')
            if launch is not None:  # the page trades its one-time code for a session
                issued = self.server.keys.redeem(launch)
                accepted = issued is not None
            else:
                accepted = self.server.keys.is_token(self.headers.get('X-Deck-Token', ''))
        else:
            accepted = self.authenticated() and self.headers.get('X-Deck-Request') == '1'
        if not accepted:
            return self.json({'error': 'Invalid session'}, 403)
        try:
            length = int(self.headers.get('Content-Length', 0))
            if not 0 <= length <= (MAX_IMAGE_REQUEST if self.path == '/api/image' else MAX_REQUEST):
                return self.json({'error': 'The configuration is too large'}, 413)
            if self.headers.get_content_type() != 'application/json':
                return self.json({'error': 'Expected JSON'}, 415)
            data = json.loads(self.rfile.read(length), parse_constant=refuse_number)
            if not isinstance(data, dict):
                raise ValueError('Invalid configuration')
            if session:
                return self.open_session(issued, data)
            editor = self.server.editor
            if self.path == '/api/config':
                return self.json(editor.save(data))
            if self.path == '/api/icon-preferences':
                return self.json(editor.icon_preferences(data))
            if self.path == '/api/image':
                return self.json(editor.assets.import_image(data['data']))
            if self.path.startswith('/api/command/'):
                return self.json(editor.command(self.path.removeprefix('/api/command/'), data))
            return self.json({'error': 'Not found'}, 404)
        except Conflict as exc:
            self.json({'error': str(exc)}, 409)
        except (ValueError, KeyError, TypeError, AttributeError, RecursionError) as exc:
            self.json({'error': str(exc) if isinstance(exc, ValueError) else 'Invalid configuration'}, 400)
        except RuntimeError as exc:  # for example the host could not start; RecursionError is caught above
            self.json({'error': str(exc)}, 400)
        except (OSError, subprocess.SubprocessError) as exc:
            self.json({'error': f'The operation could not be completed: {exc}'}, 400)


def make_server(editor, port=0, token=None):
    server = ExclusiveServer(('127.0.0.1', port), Handler)
    server.daemon_threads = True
    server.token = token or secrets.token_urlsafe(32)
    server.keys = Keys(server.token)
    server.launch_url = lambda: f'http://127.0.0.1:{server.server_port}/#{server.keys.launch_code()}'
    server.editor = editor
    editor.port = server.server_port
    return server


# This PC's own editor is never behind a proxy, whatever HTTP_PROXY or the Windows settings say.
LOCAL = urllib.request.build_opener(urllib.request.ProxyHandler({}))


def show_running_editor(record, build, open_if_hidden=False):
    """Bring the running editor to the front. False when there is none yet; an editor of another build is stopped.

    The editor's server answers a moment before its window is on screen, so the caller waits and asks again instead of
    opening a window of its own, which is how a double click made two. None says that case:
    the editor answered, but its window could not be raised (yet, or ever on a Wayland desktop without focus).
    """
    import psutil

    def ask(body):
        request = urllib.request.Request(previous['url'] + 'api/session', data=body,
                                         headers={'Content-Type': 'application/json', 'X-Deck-Token': previous['token']})
        return LOCAL.open(request, timeout=2)

    def launch_url():  # a one-time code: the record's token never goes into an address
        with ask(b'{"launch": true}') as response:
            return previous['url'] + '#' + json.loads(response.read())['launch']

    try:
        previous = json.loads(record.read_text())
        process = psutil.Process(previous['pid'])
        command = process.cmdline()
        address = urllib.parse.urlsplit(previous['url'])
        own_process = len(command) > 1 and Path(command[1]).resolve() == Path(__file__).resolve()
        local_address = address.scheme == 'http' and address.hostname == '127.0.0.1' and address.port and address.path == '/'
        if not (own_process and local_address and abs(process.create_time() - previous['created']) < .01):
            return False
        with ask(b'{}') as response:
            if response.status != 200:
                return False
        if previous.get('build') == build:
            if previous.get('browser'):  # the editor runs in a browser tab, which has no window of its own to raise
                webbrowser.open(launch_url())
                return True
            if activate_window(previous['pid']):
                return True
            if open_if_hidden:
                open_window(launch_url)
                return True
            return None
        # A launcher reopening an updated editor must not reuse a stale API server. The independent USB host stays up.
        process.terminate()
        process.wait(timeout=3)
    except (FileNotFoundError, psutil.NoSuchProcess, urllib.error.URLError, ConnectionError, TimeoutError):
        pass  # no editor runs, or it does not answer yet
    except (OSError, ValueError, KeyError, TypeError, psutil.Error) as exc:
        print(f'The running editor could not be shown: {type(exc).__name__}: {exc}', file=sys.stderr, flush=True)
    return False


def another_editor_is_open(lock, record, build):
    """One editor window: a second start (a double click on the tray icon, a click while the first is still starting)
    waits for the first one and brings its window to the front. False when this one, now holding `lock`, may open."""
    deadline = time.monotonic() + 20
    while not lock.acquire():
        shown = show_running_editor(record, build)
        if shown:
            return True
        if time.monotonic() > deadline:
            if shown is None:
                message = ('The Tessera editor is already open, but Tessera could not show its window. If you '
                           'cannot find it, quit Tessera and start it again.')
            else:
                message = ('The editor could not open: the Tessera editor that is already running did not answer '
                           'within 20 seconds. Close it and start Tessera again.')
            print(message, file=sys.stderr, flush=True)
            # pythonw and the tray throw stderr away, so a message box (a notification on Linux) says it too.
            # Not the host log: on Windows the running host writes over lines other programs add to it.
            load('dialogs').tell(message)
            return True
        time.sleep(.3)
    if show_running_editor(record, build, open_if_hidden=True):  # an editor from before the lock existed
        lock.release()
        return True
    return False


def write_record(record, details):
    from control_api import write_private
    temporary = record.with_suffix('.tmp')
    write_private(temporary, json.dumps(details))  # the token opens the editor's API: other accounts must not read it
    os.replace(temporary, record)


def serve_with_window(server, opened_in_browser):
    """Serve until the window closes. In a browser tab, which nobody sees close, until this process is stopped."""
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    if open_window(server.launch_url):
        while server.editor.firmware_lock.locked():  # the install runs in this process: leaving now would cut esptool off mid-write
            time.sleep(.5)
        server.shutdown()
        thread.join(timeout=3)
        return
    opened_in_browser()
    while thread.is_alive():
        thread.join(timeout=.5)


def run_grab(profiles):
    """"Make keys from Windows": a window over the whole screen, with a picture of the desktop."""
    run_page('grab', profiles, prepare=scan_desktop)


def run_bench(profiles):
    """The Workbench: a normal window."""
    run_page('bench', profiles, size=(1366, 768))


def scan_desktop(editor):
    try:
        editor.grab.scan()  # before our window covers the desktop
    except (ValueError, OSError, RuntimeError) as exc:
        print(f'The desktop could not be read: {exc}', flush=True)


def run_page(page, profiles, prepare=None, size=None):
    """One of PAGES in its own process, server and window. It leaves the editor's lock and record alone, so both can be
    open; two that save at once are settled by the revision check in Editor.save."""
    lock = InstanceLock(ROOT / f'host/{page}.local.lock')
    if not lock.acquire():
        return  # it is already open, or was asked for twice
    editor = Editor(profiles, Controller())
    if prepare:
        prepare(editor)
    server = make_server(editor)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()

    def opened(window):
        editor.grab.window, editor.grab.finish = window, window.destroy

    def address():
        return server.launch_url().replace('/#', f'/{page}/#')

    try:
        if not load('editor_window').open_page_window(address(), opened, ROOT, size):
            editor.grab.window, editor.grab.finish = None, server.shutdown
            print('This opens in a browser tab here. Choose Close on the page, or press Ctrl+C, to end it.', flush=True)
            lock.release()  # nobody sees a tab close: the next start must not wait for this one
            webbrowser.open(address())
            while thread.is_alive():
                thread.join(timeout=.5)
    except KeyboardInterrupt:
        pass
    finally:
        if thread.is_alive():
            server.shutdown()
        server.server_close()
        lock.release()


def main():
    load('processes').name_process('Tessera')  # so that `killall Tessera` finds it
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--terminal', action='store_true')
    parser.add_argument('--editor', action='store_true', help='Open the graphical drag-and-drop editor')
    parser.add_argument('--check', action='store_true')
    parser.add_argument('--grab', action='store_true', help='Make keys by clicking things on the desktop')
    parser.add_argument('--bench', action='store_true', help='Open the Workbench')
    parser.add_argument('--no-browser', action='store_true')
    parser.add_argument('--port', type=int, default=0)
    parser.add_argument('--profiles', type=Path)
    args = parser.parse_args()
    if args.terminal or args.check:
        return subprocess.call([sys.executable, str(ROOT / 'host/tessera_terminal.py')]
                               + (['--check'] if args.check else []), cwd=ROOT)
    if args.grab:
        return run_grab(args.profiles)
    if args.bench:
        return run_bench(args.profiles)
    controller = Controller()
    record = ROOT / 'host/editor.local.json'
    build = editor_build_id()
    lock = InstanceLock(ROOT / 'host/editor.local.lock')
    if not args.profiles and not args.no_browser and another_editor_is_open(lock, record, build):
        return
    if not IS_WINDOWS:  # "Quit" in the tray stops an editor in a browser tab: shut down normally
        def terminate(*_):
            raise KeyboardInterrupt
        signal.signal(signal.SIGTERM, terminate)
    editor = Editor(args.profiles, controller)
    if args.no_browser:  # nothing opens by itself: the T3 Code page shows the approval page's address instead
        editor.open_url = lambda address: None
    server = make_server(editor, args.port)
    details = {}

    def save_record(**changes):
        if not args.profiles:
            details.update(changes)
            write_record(record, details)

    import psutil
    save_record(pid=os.getpid(), created=psutil.Process().create_time(), url=f'http://127.0.0.1:{server.server_port}/',
                token=server.token, build=build)
    print('The Tessera editor is open. Keep this window open.', flush=True)
    if args.no_browser:  # no window opens: this address (with a one-time code) is the way in, for you or a test
        print(f'Open {server.launch_url()}', flush=True)
    try:
        if args.no_browser:
            server.serve_forever()
        else:
            serve_with_window(server, lambda: save_record(browser=True))  # the next start opens another browser tab at once
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
        lock.release()
        if not args.profiles:
            try:
                if json.loads(record.read_text()).get('pid') == os.getpid():
                    record.unlink(missing_ok=True)
            except (OSError, ValueError):
                pass


if __name__ == '__main__':
    raise SystemExit(main())
