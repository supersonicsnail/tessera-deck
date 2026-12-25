#!/usr/bin/env python3
"""Tessera action engine and sole USB owner."""
import argparse
import collections
import contextlib
import copy
import errno
import http.client
import itertools
import json
import os
from pathlib import Path
import queue
import re
import shutil
import subprocess  # noqa: F401  (the tests patch deck.subprocess)
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from ambient import Weather
import calendar_feed
from config_store import migrate, write_atomic
from plugins import EventLog, PluginManager
from live_state import LiveState
import widgets
from action_runner import Busy, CommandFailed, run_command, run_script
from action_preview import toggled
from control_api import ControlServer
from datetime import datetime
import cockpit
import key_grid
from deck_assets import Assets
from substitution import ENV_REFERENCE, check_web_url, expand_environment, substitute
from pc_state import PcState
import remote_devices
from t3_service import T3Service
from discord_rpc import Discord
from spotify_service import SpotifyService
from todo_service import TodoService
from system_audio import MediaReader, control_audio, control_media, read_audio, read_mixer
from host_runtime import (DEFAULT_PORT, InstanceLock, SuspendableRLock, _espressif_ports, _installed_ports,
                          candidate_ports, device_name, pinned_port,
                          is_remembered_panel, remember_port, session_locked)
from system_stats import SystemStats, gauge_state

# The engine's building blocks live in their own modules; the names stay importable from here for the apps,
# the tools and the tests.
from input_common import CHILD_NAMES_SECONDS, IS_WINDOWS, child_names, dry_hotkey  # noqa: F401
from default_profile import seed_path
from platform_support import load
from desktop import (bring_to_front, focus_existing_process, foreground_context, is_neutral_window,  # noqa: F401
                     matches_foreground, open_target, send_hotkey, send_mouse, send_text, set_clipboard, window_action)
from config_check import _check_display, in_quiet_hours, validate_config  # noqa: F401
import daemon_messages
from daemon_display import DisplayMixin
from daemon_presses import DOUBLE_PRESS_SECONDS, PressMixin  # noqa: F401
from daemon_ticks import BackgroundMixin, first_page, home_profile, swipe_pages
from daemon_wifi import WifiMixin
from panel_serial import (OFFLINE_LAYOUT_BYTES, SUPPORTED_PROTOCOLS, DeviceRejected, GridChanged,  # noqa: F401
                          PanelSerial, layout_bytes, note_reply, restart_report, serial)

JOB_QUEUE_SIZE = 128
SLOW_LANE_LIMIT = 4
STALE_PRESS_SECONDS = 5  # a queued press older than this is dropped, never replayed
LOG_PATH = Path(__file__).resolve().parent / 'deck.local.log'
LOG_KEEP_BYTES = 5 * 1024 * 1024
LOG_FILES = 3  # older logs kept as deck.local.log.1 (newest) .. .3


class SafeRedirects(urllib.request.HTTPRedirectHandler):
    """urllib copies the request headers, an Authorization header too, to wherever a redirect points.
    As in curl, a redirect to another host goes there without them, and https never falls back to http."""
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        old, new = urllib.parse.urlsplit(req.full_url), urllib.parse.urlsplit(newurl)
        if new.scheme not in ('http', 'https') or (old.scheme == 'https' and new.scheme != 'https'):
            raise CommandFailed(f'The web request was redirected to {new.scheme}://{new.hostname}, which is not allowed')
        request = super().redirect_request(req, fp, code, msg, headers, newurl)
        if request is not None and new.hostname != old.hostname:
            request.headers.clear()
        return request


WEB_OPENER = urllib.request.build_opener(SafeRedirects)


def shift_logs(path=None, keep=LOG_FILES):
    """Move .1 to .2 and so on, dropping the oldest, so .1 is free for the log being rotated."""
    path = Path(path or LOG_PATH)
    for number in range(keep - 1, 0, -1):
        older = path.with_name(f'{path.name}.{number}')
        if older.exists():
            os.replace(older, path.with_name(f'{path.name}.{number + 1}'))
    return path.with_name(f'{path.name}.1')


def rotate_log():
    """The host runs for weeks: keep the log it writes to (its stdout) under 5 MB, older parts in .1 .. .3."""
    with contextlib.suppress(OSError, ValueError, AttributeError):
        fd = sys.stdout.fileno()
        opened = os.fstat(fd)
        if opened.st_size <= LOG_KEEP_BYTES or not os.path.samestat(opened, os.stat(LOG_PATH)):
            return
        sys.stdout.flush()
        shutil.copyfile(LOG_PATH, shift_logs(LOG_PATH))
        os.ftruncate(fd, 0)
        os.lseek(fd, 0, os.SEEK_SET)  # stdout and stderr share this position: write from the start again


PANEL_JOBS = ('press', 'api-press', 'feedback', 'push', 'force-push', 'brightness', 'dim', 'wake', 'panel-woke',
              'screen-deck', 'quick')
CLOCK_INTERVAL = 600  # seconds between PC clock updates for panels without Wi-Fi
# Silent handshakes before the reconnect loop leaves a device alone until it is plugged in again. A panel that is still
# booting can miss one or two; every open restarts a UART board on Linux, and holds the port from other programs.
SILENT_TRIES = 3
# A UART board that restarts stays on USB and sends nothing on its own, so the host asks who it is this often and
# compares the bootId. Without it the panel kept an old page for up to CLOCK_INTERVAL, with no rail, lock or clock.
BOOT_CHECK_INTERVAL = 5


class ReconnectBackoff:
    """How long to wait before the next USB attempt, and whether this failure is worth a log line."""
    WAITS = (2, 5, 10)

    def __init__(self):
        self.failures, self.last_message = 0, None

    def failed(self, message):
        wait = self.WAITS[min(self.failures, len(self.WAITS) - 1)]
        # An unchanged problem is logged while the wait still grows, then stays quiet until it clears.
        log = message != self.last_message or self.failures < len(self.WAITS)
        self.failures, self.last_message = self.failures + 1, message
        return wait, log

    def recovered(self):
        failures, self.failures, self.last_message = self.failures, 0, None
        return failures


def panel_label(text):
    """A label as the panel shows it and reports it with a press: control characters become spaces, at most 24
    bytes. Never empty, since the panel rejects a layout with an empty label."""
    text = ''.join(c if ord(c) >= 32 else ' ' for c in text) or ' '
    return text.encode('utf-8')[:24].decode('utf-8', 'ignore')


def music_content(title, artist, status, position, duration):
    content = {'label': (title or 'No music')[:24], 'sub': (artist or (status or '').capitalize() or 'Nothing playing')[:40]}
    if (duration or 0) > 0:
        content['progress'] = widgets.percent((position or 0) / duration * 100)
    return content


def port_trouble(port, exc):
    """Why a serial port did not open, in plain words where pyserial says it: its own text names Python exceptions."""
    text, code = str(exc), getattr(exc, 'errno', None)
    # On Windows pyserial ends its text with repr(ctypes.WinError()), whose last number is the Windows error code; once
    # the port is open it puts that in brackets ("WriteFile failed (...)"). Python files several codes under
    # PermissionError, so the class name alone does not mean "in use".
    found = re.search(r', (\d+)\)+$', text)
    windows = int(found.group(1)) if found else None
    if code == errno.ENOENT or 'FileNotFoundError' in text:
        return f'{port} is not there. Check the USB cable.'
    # EAGAIN: another program holds the port's lock (flock); access denied, sharing violation: it is open elsewhere.
    # Only while opening: Windows opens a COM port exclusively, so once it is ours these mean the device went away.
    if code in (errno.EBUSY, errno.EAGAIN, errno.EWOULDBLOCK) or (windows in (5, 32) and text.startswith('could not open port')):
        return f'{port} is in use by another program. Close the serial monitor, flasher or second Tessera that has it open.'
    # the driver lost the device: after sleep, a flaky cable, an absent Bluetooth port, unplugged mid-handshake (1167,
    # or 5 and 32 on a port that is already ours: usbser.sys, the driver of the P4's USB Serial/JTAG, answers 5)
    if windows in (5, 22, 31, 32, 121, 433, 1167):
        return f'The USB device on {port} stopped responding. Unplug it and plug it in again.'
    if code == errno.EACCES:
        return f'{port} may not be opened by your user. Join the group uucp (Arch) or dialout (Debian, Ubuntu) and sign in again.'
    if isinstance(exc, getattr(serial, 'SerialTimeoutException', ())):  # it opened but takes no data: the bootloader of a board without firmware only prints
        return (f'{port} does not take data. If the panel has no firmware yet, install it in the editor: '
                'Panel, then Panel firmware and updates.')
    return f'{port}: {exc}'


USB_CHECK_SECONDS = 2  # on Wi-Fi, how often the USB ports are listed to notice a cable plugged in


class Daemon(DisplayMixin, BackgroundMixin, PressMixin, WifiMixin):
    def __init__(self, args, panel_factory=PanelSerial):
        self.args = args
        self.config = self.load_profiles(args.profiles)
        self.profile_stamp = Path(args.profiles).stat().st_mtime_ns
        self.stop = threading.Event()
        self._init_view()
        self._init_jobs()
        self._init_link(panel_factory)
        self._init_display()
        self._init_runtime_file()
        self._init_services()
        self.restore_place()

    def _init_view(self):
        """The profile, page and folder on show, and what was sent of them."""
        self.profile = home_profile(self.config)
        self.page = first_page(self.config, self.profile)
        self.folder_stack = []
        self.auto_profile = None
        self.profile_locked = False
        self.profile_before_auto = None  # restored when the program behind an auto switch loses focus
        self.view_before_auto = None  # (profile, page, folder stack) shown when the automatic switch happened
        self.resume_view = None  # that view, handed back to switch_profile once when the switch is undone
        # A profile chosen from a physical button stays selected while the same
        # foreground app remains active. Focus automation resumes on app change.
        self.manual_focus_exe = ''
        self.foreground = {'exe': '', 'title': '', 'processes': []}
        self.before_shortcut = None  # (profile, page) the first rail shortcut left; Keys goes back there
        self.rail_moving = False  # a rail shortcut is switching the page, which must not clear before_shortcut
        self.last_push = None
        self.ahead_for = None  # (profile, page, folders, grid) the pages kept ahead on the panel were sent for
        # Labels of the last two acknowledged pushes of the shown page: a press
        # carries the label the panel showed, which a dynamic label may have
        # changed since. Another page's labels never match.
        self.pushed_labels = []
        self.row_profile = None, None  # the stored profile display_profile last converted, and the result
        self.button_states = {}
        self.custom_vars = {}
        self.place_path = Path(self.args.profiles).with_suffix('.place.local.json')
        self.saved_place = None

    def _init_jobs(self):
        """Queued work, running presses and triggers."""
        self.jobs = queue.Queue(maxsize=JOB_QUEUE_SIZE)
        self.dropped_jobs = 0
        self.enqueue_lock = threading.Lock()
        self.state_lock = SuspendableRLock()
        self.input_lock = threading.Lock()  # keyboard and mouse sequences never interleave
        self.local = threading.local()
        self.worker_ident = None  # set by worker_loop
        self.slow_slots = threading.BoundedSemaphore(SLOW_LANE_LIMIT)
        self.slow_running = set()
        self.slow_lock = threading.Lock()
        self.pending_single = {}  # (profile, page, button) -> token of a first tap that may still become a double tap
        self.single_tokens = itertools.count(1)
        self.last_action = None
        self.beta_steps_logged = set()  # the keys whose skipped Home Assistant step was logged
        self.trigger_state = {}
        self.file_stats = {}  # path -> the last os.stat of a file trigger, see file_mtime

    def _init_link(self, panel_factory):
        """The panel and the way to it."""
        self.panel_factory = panel_factory
        self.panel = None
        self.port = self.args.port
        self.device_info = {}
        self.connection_failed = threading.Event()
        self.link_lock = threading.Lock()  # take_link and fail_link: which panel is connected, and whether it failed
        self.reconnect = ReconnectBackoff()
        self.retry_at, self.connect_error = 0.0, None  # the next attempt to connect, and why the last one failed
        self.passed_over = {}  # port -> [its USB serial number, why it is not the panel, silent answers so far]
        self.usb_ports_seen, self.usb_checked_at = None, float('-inf')
        self.device_state_path = Path(self.args.profiles).with_name('deck-device.local.json')
        # the grid of the panel, or of the last panel seen: what typed key numbers count in without a panel
        self.grid_path = Path(self.args.profiles).with_name(key_grid.LAST_GRID_FILE)
        self.grid = key_grid.load_last_grid(self.grid_path)
        self.clock_sent_at, self.clock_hours_sent = float('-inf'), None
        self.boot_asked_at = float('-inf')
        self.images_asked = {}  # image -> when the panel last asked for it again

    def _init_display(self):
        """The backlight, the lock, the ambient clock and the cockpit screens."""
        self.panel_locked = False  # panel_lock: the panel ignores taps until a 2 s hold on its lock badge
        self.dimmed = False
        self.locked = False
        self.last_activity = time.monotonic()
        self.sent_brightness = None  # the brightness last sent to the panel, to notice when quiet hours begin or end
        self.night_sent, self.rotation_sent = None, None  # what apply_brightness last sent on this link
        self.weather = Weather()
        self.ambient_active = False
        self.ambient_requested = False  # the clock was asked for by a screen action rather than by being idle
        self.ambient_sent = ''
        self.panel_view = None  # the number of the panel's screen, when the panel says (daemon_messages.py)
        self.cockpit_sent, self.cockpit_at, self.mixer_at, self.discord_at = {}, 0.0, 0.0, 0.0
        self.cockpit_mixer = []
        self.rail_items = []

    def _init_runtime_file(self):
        """What publish_runtime writes for the editor, the tray and the terminal UI, and the log."""
        self.runtime_path = Path(self.args.profiles).with_name('deck-runtime.local.json')
        self.runtime_lock = threading.Lock()  # publish_runtime runs on the main, reader and worker threads: one file
        self.runtime_written, self.runtime_body = 0.0, None
        # Each snapshot takes a number under the state lock; one older than the last written is not written over it
        self.runtime_turn, self.runtime_published = 0, 0
        self.notices = collections.deque(maxlen=5)
        self.logged = 0
        self.problems = {}  # topic -> the message log_problem wrote last

    def _init_services(self):
        """Where live values come from. T3, to-do, Discord and Spotify run on their own threads, so a slow server never
        delays a key."""
        folder = Path(self.args.profiles).parent
        self.agents = dict.fromkeys(('codex', 'claude', 'zcode'), False)
        self.agent_scan_at = 0.0
        self.stats = SystemStats()
        self.stats_scan_at = 0.0
        self.pc = PcState(audio=self.page_audio, media=MediaReader(),
                          remote=lambda: remote_devices.poll(self.config))
        self.calendar = calendar_feed.Feed()
        self.live = LiveState(folder / 'state.local.json')
        self.assets = Assets(self.args.profiles)
        self.events = EventLog()
        self.plugins = None
        self.plugins_checked = 0.0
        self.t3 = T3Service(folder, log=self.log, notify=self.notify)
        self.discord = Discord(folder)
        self.todo = TodoService(folder, log=self.log)
        self.spotify = SpotifyService(folder, log=self.log)

    def restore_place(self):
        """Start on the page shown when the host last ran, if it still exists."""
        with contextlib.suppress(OSError, ValueError, KeyError, TypeError):
            saved = json.loads(self.place_path.read_bytes())
            pages = self.config['profiles'][saved['profile']]['pages']
            folders = saved['folders']
            if (saved['page'] in pages and isinstance(folders, list) and len(folders) <= 16
                    and all(name in pages for name in folders)):
                self.profile, self.page, self.folder_stack = saved['profile'], saved['page'], folders
                self.saved_place = saved

    def remember_place(self):
        if self.auto_profile:
            return
        place = dict(profile=self.profile, page=self.page, folders=list(self.folder_stack))
        if place != self.saved_place:
            try:
                write_atomic(self.place_path, json.dumps(place).encode())
                self.saved_place = place
            except OSError as exc:
                self.log(f'Could not remember the current page: {exc}')

    @staticmethod
    def load_profiles(path):
        path = Path(path)
        if not path.exists():
            seed = seed_path(path.parent)
            if seed.exists():
                path.write_bytes(seed.read_bytes())
        return validate_config(migrate(json.loads(path.read_bytes())))  # bytes: a BOM or UTF-16 file reads too

    @property
    def active_press(self):
        """The chain of buttons this thread is pressing (nested 'press' actions), for loop detection."""
        if not hasattr(self.local, 'active_press'):
            self.local.active_press = []
        return self.local.active_press

    @property
    def state_set_by_action(self):
        """Toggle keys this thread's press set with a 'state' action. Per thread, so a slow key's own set
        survives the worker running other presses while the slow key waits on a shell or delay."""
        if not hasattr(self.local, 'state_set_by_action'):
            self.local.state_set_by_action = set()
        return self.local.state_set_by_action

    def log(self, message):
        print(f'[{time.strftime("%H:%M:%S")}] {message}', flush=True)
        self.logged += 1
        if self.logged % 200 == 0:
            rotate_log()

    def log_problem(self, topic, message=None):
        """Log a problem that can come back every second only when it starts or changes; without a message it is over."""
        if message is not None and message != self.problems.get(topic):
            self.log(message)
        self.problems[topic] = message

    def runtime_state(self, connected, error, now, services):
        """What the editor, the tray and the terminal UI show of the host. The caller holds the state lock, for one
        snapshot: the worker may switch the page between reading the keys and the page name."""
        buttons, hidden = self.current_buttons(), len(self.placement().hidden)
        panel, info = self.panel, self.device_info
        layout_max = getattr(panel, 'layout_max', None)
        grids = panel.grids if isinstance(getattr(panel, 'grid', None), key_grid.Grid) else [self.grid]
        return {
            'pid': os.getpid(), 'updated': now, 'connected': bool(connected), 'error': str(error) if error else None,
            'port': self.port, 'profile': self.profile, 'page': self.page, 'dimmed': self.dimmed,
            'gauges': {str(item['id']): dict(item['gauge'], color=item['color']) for item in buttons if 'gauge' in item},
            # what each widget key shows, so the editor tile can show the same text
            'widgets': {str(item['id']): {key: item[key] for key in ('label', 'sub', 'progress') if key in item}
                        for item in buttons if 'span' in item and 'sub' in item},
            'buttons': len(buttons),
            'layout_bytes': layout_bytes(buttons, self.grid if self.grid != key_grid.DEFAULT else None),
            'layout_max': layout_max if type(layout_max) is int else OFFLINE_LAYOUT_BYTES,
            # the grid of the panel, or of the last panel seen; the keys of this page it cannot show
            'grid': key_grid.stamp(self.grid), 'grids': [key_grid.stamp(grid) for grid in grids], 'hidden': hidden,
            'foreground': self.foreground.get('exe', ''), 'auto_profile': self.auto_profile,
            'firmware': info.get('firmwareVersion'), 'protocol': info.get('protocol'), 'board': info.get('boardId'),
            'reset': info.get('reset'),
            'stats_max': cockpit.stats_limit(info) if info else None,  # None: no panel yet
            'agents': self.agents, 'discord': {'status': self.discord.status}, **services, 'mixer': self.cockpit_mixer,
            'remote_devices': [{'id': item['id'], 'name': item['name']} for item in remote_devices.known()],
            'stats': self.stats.display, 'sensor_hint': self.stats.hint, 'vars': self.custom_vars,
            'notices': list(self.notices), 'variables': self.variables(),
            'plugins': self.plugins.status(self.config.get('plugins')) if self.plugins else [],
            'last_action': self.last_action}

    def publish_runtime(self, connected, error=None, force=False):
        now = time.time()
        if not force and now - self.runtime_written < 1.5:
            return
        # These read files and the system's secret store, so they come before the lock
        services = {'t3': self.t3_status(), 'todo': self.todo.status(), 'spotify': self.spotify.status()}
        with self.state_lock:
            # What the caller knew of the link may be over by now: the panel can go, or come back, at any time
            if connected:
                connected = self.panel_online
            elif self.panel_online and not self.stop.is_set():
                return
            state = self.runtime_state(connected, error, now, services)
            body = json.dumps(dict(state, updated=0), ensure_ascii=False)
            text = json.dumps(state, ensure_ascii=False)
            self.runtime_turn += 1
            turn = self.runtime_turn
        # Never the state lock inside this one: a press publishes while it holds the state lock
        with self.runtime_lock:  # two threads writing the one .tmp file at once could publish a mix of both
            if turn < self.runtime_published:
                return
            self.runtime_published = turn
            # Nothing changed: write it anyway before readers call it stale (5 s), not every 1.5 s.
            if not force and body == self.runtime_body and now - self.runtime_written < 3:
                return
            # Not write_atomic: a press publishes under the state lock, so it must not wait for a flush to disk, nor a
            # second for a reader to let go of the file. A write that fails is made good by the next one.
            temporary = self.runtime_path.with_suffix('.tmp')
            try:
                temporary.write_text(text, encoding='utf-8')
                os.replace(temporary, self.runtime_path)
                self.runtime_written, self.runtime_body = now, body
                self.log_problem('runtime')
            except OSError as exc:
                self.log_problem('runtime', f'The host state could not be published: {exc}')

    @property
    def twelve_hour(self):
        return self.clock_format() == '12h'

    def variables(self):
        return dict(time=widgets.clock_text(datetime.now(), self.twelve_hour), date=time.strftime('%d.%m'),
                    profile=self.profile, page=self.page, profile_lock='LOCKED' if self.profile_locked else 'AUTO',
                    **{f'agent:{name}': 'ON' if running else 'OFF' for name, running in self.agents.items()},
                    **{f'stat:{name}': value for name, value in self.stats.display.items()},
                    **self.pc.variables(),
                    **self.live.variables(),
                    **{f'var:{k}': str(v) for k, v in self.custom_vars.items()})

    def substitute(self, text, mode=None):
        return substitute(text, self.variables(), mode)

    def display_profile(self):
        item = self.config['profiles'][self.profile]
        if self.grid != key_grid.PANEL_DEFAULT:
            return item
        if self.row_profile[0] is not item:
            self.row_profile = item, key_grid.shared_row(item)
        return self.row_profile[1]

    def placement(self, page=None):
        """The page (the one shown, or `page` of this profile) and the pinned keys as the panel grid shows them
        (docs/GRID.md). The keys are copies whose `id` is the panel slot; `_from` names the stored key: ('page' or
        'pinned', its id in its own grid)."""
        placed = key_grid.place_profile_page(self.display_profile(), page or self.page, self.grid, deep=False)
        for button in placed.buttons:
            button['_from'] = placed.stored(button['id'])
        return placed

    def effective_buttons(self, page=None):
        """The keys on show (or on `page`), numbered by panel slot."""
        return self.placement(page).buttons

    def stored_button(self, ref):
        """The key ('page' or 'pinned', stored id) names on the current page, shown or hidden; None if there is none.
        A shown key comes as it is placed (its panel slot as `id`), a hidden one as stored, with `id` None."""
        placed = self.placement()
        shown = next((b for b in placed.buttons if b['_from'] == ref), None)
        if shown is not None:
            return shown
        item = self.display_profile()
        kind, number = ref
        keys = item.get('pinned', []) if kind == 'pinned' else item['pages'][self.page]
        found = next((b for b in keys if b.get('id') == number), None)
        return dict(found, id=None, _from=ref) if found is not None else None

    def find_button(self, target):
        """A key by panel slot (int) or by stored key (a ('page' or 'pinned', id) tuple), or None."""
        if isinstance(target, tuple):
            return self.stored_button(target)
        return next((b for b in self.effective_buttons() if b['id'] == target), None)

    def action_target(self, number, pinned=None):
        """The stored key a press or state action's number means: a slot in the grid of the list that holds the
        pressing key, read as a cell; the pinned key that starts there, else the page key (docs/GRID.md).
        `pinned` says whether a pinned key holds the action; by default, whether the key being pressed is pinned."""
        if pinned is None:
            pinned = bool(self.active_press) and self.active_press[-1][1] == '*'
        item = self.display_profile()
        grid = key_grid.grid_of_pinned(item) if pinned else key_grid.grid_of_page(item, self.page)
        if not 1 <= number <= grid.keys:
            return ('page', number)  # names nothing: reported as an unknown button
        row, col = key_grid.cell(number, grid)
        pinned = key_grid.key_at(item.get('pinned', []), key_grid.grid_of_pinned(item), row, col)
        if pinned is not None:
            return ('pinned', pinned['id'])
        page = key_grid.key_at(item['pages'][self.page], key_grid.grid_of_page(item, self.page), row, col)
        return ('page', page['id'] if page is not None else number)

    def state_key(self, button, page=None):
        """Where a toggle key's state is kept: per page, or per profile for a pinned key; by its stored id."""
        kind, number = button.get('_from') or ('page', button['id'])
        return (self.profile, '*' if kind == 'pinned' else page or self.page, number)

    def resolved_button(self, button, page=None):
        states = button.get('states', [])
        index = self.button_states.get(self.state_key(button, page), 0)
        if states and button.get('bind'):
            bound = button['bind']  # follows the PC or a timer, not the presses
            index = int(self.live.is_running(bound[14:]) if bound.startswith('timer-running:') else self.pc.flag(bound))
        return dict(button, **states[index % len(states)]) if states else button

    def set_button_state(self, target, value):
        """Set a toggle button's state ('next' or a 0-based index) and refresh the panel. `target` is a panel slot
        or a stored key (see find_button)."""
        button = self.find_button(target)
        name = target[1] if isinstance(target, tuple) else target
        if button is None:
            raise ValueError(f'Button {name} does not exist on this page')
        states = button.get('states', [])
        if not states:
            raise ValueError(f'Button {name} has no states')
        key = self.state_key(button)
        index = (self.button_states.get(key, 0) + 1) % len(states) if value == 'next' else value
        if not 0 <= index < len(states):
            raise ValueError(f'Button {name} has no state {index + 1}')
        self.button_states[key] = index
        self.state_set_by_action.add(key)
        self.push_page()

    def resolve_icon(self, button):
        """Icon the panel can show; 'app' and missing images come from the open action."""
        name = self.assets.icon_for(button)
        size = getattr(self.panel, 'image_size', None)
        return self.assets.panel_icon(name, size) if isinstance(size, int) else name

    def page_audio(self):
        """On the PC polling thread, read sessions only for pages with mixer widgets."""
        profile = self.config['profiles'].get(self.profile, {})
        keys = profile.get('pages', {}).get(self.page, [])
        if any(b.get('live') in ('mic_level', 'discord_volume') for b in (*keys, *profile.get('pinned', []))):
            try:
                levels = {f['id'].lower().removesuffix('.exe'): f for f in read_mixer(['Discord.exe'])}
            except (OSError, ImportError):
                pass  # keep ordinary volume and mute bindings working without a mixer
            else:
                speaker = levels['speaker']
                mic = levels.get('mic', {})
                return {'volume': speaker['level'], 'speaker_muted': speaker['muted'],
                        'mic_muted': mic.get('muted', False), 'mic_level': mic.get('level'),
                        'discord_volume': levels.get('app:discord', {}).get('level')}
        return dict(read_audio(), mic_level=None, discord_volume=None)

    def live_content(self, live):
        """What a wide key shows: the music that plays (title, artist, how far it is), a timer (time left, ring), the
        next meeting or a widget."""
        if live == 'media':
            media = self.pc.snapshot()
            return music_content(*(media.get(key) for key in ('title', 'artist', 'status', 'position', 'duration')))
        if live == 'remote_media':  # the same, for the player of a paired device (KDE Connect)
            remote = self.pc.snapshot()
            return music_content(*(remote.get(key) for key in ('remote:track', 'remote:artist', 'remote_status',
                                                               'remote_position', 'remote_duration')))
        if isinstance(live, str) and live.startswith('timer:'):
            name = live[6:]
            timer = self.live.timers.get(name)
            left = self.live.remaining(name)
            result = {'label': self.live.variables().get(f'timer:{name}', '--:--'), 'sub': name[:40], 'ring': True}
            if timer and left is not None and timer['duration']:
                result['progress'] = widgets.percent(left / timer['duration'] * 100)
                result['sub'] = f'{name} · {timer["state"]}'[:40]
            return result
        if live == 'calendar':
            now = datetime.now()
            events, error = self.calendar.events(self.config.get('calendar'), now)
            return calendar_feed.content(events, now, error, self.twelve_hour)
        live = widgets.OLD_WIDGETS.get(live, live)
        if live in widgets.WIDGETS:
            return widgets.content(live, datetime.now(), self.stats.raw, self.pc.snapshot(), self.t3.state,
                                   self.twelve_hour)
        return {}

    def key_color(self, button):
        """A key's color: its own, or the one its sensor, its variable or the profile lock gives it now."""
        color = button.get('color', '#35D07F')
        spec = button.get('stat')
        if isinstance(spec, dict):
            value = self.stats.raw.get(spec.get('key'))
            if value is not None and value >= spec.get('critical', float('inf')):
                color = '#FF5252'
            elif value is not None and value >= spec.get('warn', float('inf')):
                color = '#FFB74D'
        status = button.get('status')
        if isinstance(status, dict):
            color = status.get('colors', {}).get(str(self.custom_vars.get(status['var'], '')), color)
        if self.profile_locked and any(action.get('type') == 'profile_lock' for key in key_grid.ACTION_LISTS
                                       for action in button.get(key, [])):
            color = '#FFB13B'
        return color

    def current_buttons(self, page=None):
        """What the panel shows for the page on show, or for `page` of this profile (a page sent ahead)."""
        result = []
        for button in (self.resolved_button(b, page) for b in self.effective_buttons(page)):
            color = self.key_color(button)
            # panel_label: a label that is only an unset $(var:…) must not block the whole page
            entry = dict(id=button['id'], label=panel_label(self.substitute(button['label'])),
                         icon=self.resolve_icon(button), color=color, title=button.get('title', {}))
            if button.get('hold_actions'):
                entry['hold'] = True  # the panel reports long presses for this key
            if button.get('double_actions'):
                entry['double'] = True  # the panel draws a mark; the host tells one tap from two
            if button.get('confirm') is True:
                entry['cf'] = 1  # the panel sends the press only after a 600 ms hold
            if button.get('live'):
                entry['live'] = True  # the panel keeps it 2 slots wide when it rearranges its saved layout
            if button.get('span', 1) > 1:
                entry['span'] = button['span']
                entry.update(self.live_content(button.get('live')))
                # a live label goes through the same steps, or the label a press reports would not match
                entry['label'] = panel_label(entry['label'])
            entry.update(self.config.get('theme', {}))  # the theme is the default look; a key's own colors win
            entry.update({key: button[key] for key in ('bg', 'text_color', 'border') if key in button})
            gauge = button.get('gauge')
            if isinstance(gauge, dict):
                state = gauge_state(gauge, dict(self.stats.raw, **self.live.raw()), color)
                entry.update(color=state['color'], gauge={'p': state['p'], 't': state['t']})
                if 'badge' in gauge:
                    entry['gauge']['b'] = gauge['badge']
            result.append(entry)
        return result

    def push_images(self, buttons):
        if hasattr(self.panel, 'push_assets'):
            self.panel.push_assets(buttons, self.assets)

    def push_page(self, force=False):
        if not self.panel_online:
            self.last_push = None  # nothing to draw on; the page is pushed in full when a panel connects
            return
        grid = getattr(self.panel, 'grid', None)  # a stand-in panel in the tests may have none
        if isinstance(grid, key_grid.Grid) and grid != self.grid:
            self.note_grid(grid)
        buttons = self.current_buttons()
        payload = json.dumps(buttons, sort_keys=True)
        ahead = self.panel_keeps_pages_ahead()
        if force or payload != self.last_push:
            self.push_images(buttons)
            if not self.dimmed:
                self.panel.send_line('AD_DISPLAY_WAKE')
            named = {'page': self.page} if ahead else {}  # the panel drops a page a swipe has just left
            try:
                self.panel.push_buttons(buttons, **named)
            except GridChanged as exc:  # the grid was switched on the panel: place the page again and push it once more
                self.note_grid(exc.grid)
                buttons = self.current_buttons()
                payload = json.dumps(buttons, sort_keys=True)
                self.push_images(buttons)
                self.panel.push_buttons(buttons, **named)
                force = True  # the pages kept ahead were placed on the old grid
            self.panel.send_line('AD_CONTEXT ' + json.dumps({'profile': self.profile, 'page': self.page,
                                                             'canBack': bool(self.folder_stack), **self.swipe_position()}))
            self.remember_place()
            self.last_push = payload
            path = (self.profile, self.page)
            labels = {b['id']: b['label'] for b in buttons}
            fresh = force or not self.pushed_labels or self.pushed_labels[-1][0] != path
            self.pushed_labels = [entry for entry in self.pushed_labels if entry[0] == path][-1:] + [(path, labels)]
            if fresh:  # live values refresh the page every few seconds; that is not news for the log
                self.log(f'{self.profile} / {self.page}: {len(buttons)} buttons acknowledged')
        if ahead:
            self.push_pages_ahead(force)

    def panel_keeps_pages_ahead(self):
        keeps = getattr(self.panel, 'keeps_pages_ahead', None)
        return bool(keeps and keeps() is True)

    def push_pages_ahead(self, force=False):
        """The pages a sideways swipe goes to, sent ahead so the panel shows them under the finger at once
        (docs/PROTOCOL.md, "Pages kept ahead"). Sent again when the page or the profile changes, or on a full push;
        live values on them are brought up to date by the push that follows the swipe."""
        where = (self.profile, self.page, tuple(self.folder_stack), self.grid)
        if not force and self.ahead_for == where:
            return
        self.ahead_for = None
        pages = swipe_pages(self.config['profiles'][self.profile])
        place = pages.index(self.page) if not self.folder_stack and self.page in pages else None
        try:
            for step in (-1, 1):
                target = pages[place + step] if place is not None and 0 <= place + step < len(pages) else None
                buttons = self.current_buttons(target) if target is not None else None
                if buttons is not None:
                    self.push_images(buttons)
                self.panel.push_ahead(step, buttons, target, self.page)
        except (TimeoutError, ValueError) as exc:  # the swipe then waits for the host, as without pages ahead
            self.log(f'Could not send the pages either side: {exc}')
            return
        self.ahead_for = where

    def note_grid(self, grid):
        """The panel shows `grid` now: keep it (also on disk, for when no panel is connected)."""
        if grid != self.grid:
            self.log(f'The panel shows {grid} keys')
        self.grid = grid
        key_grid.save_last_grid(self.grid_path, grid)

    def choose_grid(self, grid):
        """Switch the panel to another of its grids, then show the page on it."""
        if not self.panel_online:
            raise ValueError('No panel is connected')
        self.panel.choose_grid(grid)
        self.note_grid(grid)
        self.push_page(force=True)

    @contextlib.contextmanager
    def view_change(self):
        """Go back to the old profile, page and folder when the panel refuses the new layout (too large): it still
        shows the old one."""
        before = (self.profile, self.page, list(self.folder_stack))
        try:
            yield
        except ValueError:
            self.profile, self.page, self.folder_stack[:] = before
            raise

    def switch_page(self, page, folder=False):
        if not self.rail_moving:
            self.before_shortcut = None  # you moved on your own: Keys no longer goes back to before a shortcut
        if page not in self.config['profiles'][self.profile]['pages']:
            raise ValueError(f'Unknown page: {page}')
        if folder and len(self.folder_stack) >= 16:
            raise ValueError('Folders are nested more than 16 levels deep')
        with self.view_change():
            if folder:
                self.folder_stack.append(self.page)
            else:
                self.folder_stack.clear()
            self.page = page
            self.push_page(force=True)
        self.events.add('page', profile=self.profile, page=page)
        return True

    def leave_folder(self):
        with self.view_change():
            self.page = self.folder_stack.pop()
            self.push_page(force=True)

    def push_first_page(self):
        """The page a panel gets when it connects. A layout or picture the panel refuses is that page's problem and
        not the link's, so the host stays connected and another page can still be shown."""
        try:
            self.push_page(force=True)
        except ValueError as exc:
            self.log(f'The panel refused the page {self.profile} / {self.page}: {exc}')

    def switch_profile(self, profile, auto=False, page=None):
        if not self.rail_moving:
            self.before_shortcut = None
        if profile not in self.config['profiles']:
            raise ValueError(f'Unknown profile: {profile}')
        resume, self.resume_view = self.resume_view, None
        if profile != self.profile:
            with self.view_change():
                self.folder_stack.clear()
                self.profile = profile
                pages = self.config['profiles'][profile]['pages']
                self.page = next(iter(pages))
                if auto and resume and resume[0] == profile and resume[1] in pages:
                    self.page = resume[1]
                    self.folder_stack.extend(name for name in resume[2] if name in pages)
                if page in pages:  # straight to this page: the profile's first page is never sent in between
                    self.page = page
                self.push_page(force=True)  # an identical-looking page must still send the new profile name and path
            self.events.add('profile', profile=profile, page=self.page)
        if not auto:
            self.auto_profile = None
            self.manual_focus_exe = self.foreground.get('exe', '')
        return True

    def go_home(self):
        profile = home_profile(self.config)
        moved = profile != self.profile
        self.switch_profile(profile)
        if moved:  # switch_profile already pushed the first page
            return True
        page = first_page(self.config, profile)
        if self.page != page:
            self.switch_page(page)
        else:
            self.push_page(force=True)
        return True

    def check_plugin(self, plugin_id):
        """A plugin step fails when no running plugin can read it, so the key flashes red instead of green."""
        manager = self.plugins
        if manager is None:  # the plugin manager starts with the main loop
            return
        manifest = manager.manifests.get(plugin_id)
        if manifest is None:
            raise ValueError(f'The {plugin_id} plugin is not installed')
        if not (self.config.get('plugins') or {}).get(plugin_id, {}).get('enabled'):
            raise ValueError(f'{manifest.name} is off: turn it on in More → Plugins')
        state = manager.history.get(plugin_id, {}).get('state')
        # advice first, as in action_preview: the 100-character banner cuts a long plugin name, not what to do
        if state == 'failed':
            raise ValueError(f'Plugin stopped: turn it off and on in More → Plugins ({manifest.name})')
        if state == 'crashed':
            raise ValueError(f'{manifest.name} has stopped')
        if state == 'waiting':
            raise ValueError(f'Unlock the keyring or type the secret again in the editor ({manifest.name})')

    def run_action(self, action):
        """Run one step of a key, trigger or timer: the act_* method named after its type."""
        kind = action['type']
        run = getattr(self, f'act_{kind}', None)
        if run is None:
            raise ValueError(f'Unknown action: {kind}')
        run(action)
        return True

    def act_hotkey(self, action):
        with self.input_turn():
            send_hotkey(action['keys'])

    def act_text(self, action):
        text, pause = self.substitute(action['text']), action.get('delay_ms', 0) / 1000
        if pause:  # typing slowly can take minutes: let other keys, the API and the main loop run meanwhile
            with self.waiting(), self.input_lock:
                send_text(text, pause, self.stop.wait)  # a stopping host ends the typing
        else:
            with self.input_turn():
                send_text(text)

    def act_open(self, action):
        target = self.substitute(action['target'])
        if not (action.get('reuse', False) and focus_existing_process(action.get('process', ''))):
            open_target(target)

    def act_shell(self, action):
        command = self.substitute(action['command'], 'shell')
        with self.waiting():  # the panel and API stay responsive while it runs
            run_command(command, action.get('timeout', 30), self.stop)

    def act_script(self, action):
        with self.waiting():
            run_script(action['path'], action.get('timeout', 30), self.stop)

    def act_http(self, action):
        # $(env:NAME) is expanded before the variables, so a variable's value can never pull in a secret
        # the address and the headers carry the credential; a value in the body may be left empty on purpose
        used = ' '.join([action['url'], *action.get('headers', {}).values()])
        missing = [name for name in dict.fromkeys(ENV_REFERENCE.findall(used)) if not os.environ.get(name)]
        if missing:  # sent empty, it failed as "must start with http://" or as HTTP 404
            raise CommandFailed(f'The environment variable {missing[0]} is not set (restart Tessera after setting it)')
        headers = {name: self.substitute(expand_environment(value)) for name, value in action.get('headers', {}).items()}
        if not any(name.lower() == 'user-agent' for name in headers):  # some services (Discord) refuse Python-urllib
            headers['User-Agent'] = 'Tessera-Deck'
        request = urllib.request.Request(
            check_web_url(expand_environment(self.substitute(action['url'], 'url'))),
            method=action.get('method', 'GET'), headers=headers,
            data=self.substitute(expand_environment(action.get('body', ''))).encode() or None)
        with self.waiting():
            try:
                with WEB_OPENER.open(request, timeout=action.get('timeout', 5)) as response:
                    response.read(65536)
            except urllib.error.HTTPError as exc:  # the server answered, but with an error page
                raise CommandFailed(f'The web request failed with HTTP {exc.code} {exc.reason}'.strip()) from exc
            except http.client.InvalidURL:  # its message quotes the path, which can hold a webhook token
                raise CommandFailed('The web address is not valid') from None

    def act_delay(self, action):
        with self.waiting():
            self.stop.wait(action.get('ms', 100) / 1000)

    def act_page(self, action):
        self.switch_page(action['page'])

    def act_folder(self, action):
        self.switch_page(action['page'], folder=True)

    def act_back(self, action):
        if self.folder_stack:
            self.leave_folder()

    def act_home(self, action):
        self.go_home()

    def act_profile(self, action):
        page = action.get('page')
        self.switch_profile(action['profile'], page=page)
        if page in self.config['profiles'][self.profile]['pages'] and self.page != page:
            self.switch_page(page)  # the profile was already the current one

    def act_profile_lock(self, action):
        self.profile_locked = not self.profile_locked
        self.manual_focus_exe = ''
        self.push_page(force=True)

    def act_panel_lock(self, action):
        mode = action.get('mode', 'toggle')
        self.panel_locked = not self.panel_locked if mode == 'toggle' else mode == 'on'
        if self.panel is not None:
            self.panel.send_line(f'AD_PANEL_LOCK {int(self.panel_locked)}')

    def act_press(self, action):
        if not self.dispatch_press(self.action_target(int(action['id']), action.get('_timer_pinned'))):  # the child's own reason says more than that it failed
            raise ValueError((self.last_action or {}).get('error') or 'The child button failed')

    def act_state(self, action):
        self.set_button_state(self.action_target(int(action['button']), action.get('_timer_pinned')), action.get('state', 'next'))

    def act_mouse(self, action):
        with self.input_turn():
            send_mouse(action['op'], action.get('x', 0), action.get('y', 0), action.get('amount', 0))

    def act_plugin(self, action):
        self.check_plugin(action['plugin'])
        slot = self.active_press[-1][3] if self.active_press else None
        key = {'button': slot} if slot is not None else {}  # lets the plugin flash the key
        self.events.add('command', plugin=action['plugin'], command=action['command'], args=action.get('args', {}), **key)

    def act_counter(self, action):
        self.live.apply_counter(action)
        self.push_page()

    def act_timer(self, action):
        # At expiry the press stack is gone. Keep the origin on the timer's own copy,
        # including steps of nested timers that may survive a host restart.
        if self.active_press and self.active_press[-1][1] == '*' and action.get('actions'):
            action = copy.deepcopy(action)
            for step, _ in key_grid.action_targets(action['actions']):
                step['_timer_pinned'] = True
        self.live.apply_timer(action)
        self.push_page()

    def act_screen(self, action):
        self.show_screen(action['show'])

    def act_audio(self, action):
        control_audio(action['target'], action.get('op', 'toggle'), action.get('value'), action.get('step', 5))
        self.pc.poll()
        self.push_page()

    def act_set(self, action):
        self.custom_vars[action['variable']] = self.substitute(str(action.get('value', '')))
        self.push_page()

    def act_toggle(self, action):
        self.custom_vars[action['variable']] = toggled(action, self.custom_vars.get(action['variable']))
        self.push_page()

    def act_media(self, action):
        control_media(action['op'])

    def act_remote_media(self, action):
        remote_devices.control_media(action['op'], action.get('device', 'first'), action.get('step', remote_devices.DEFAULT_STEP))

    def act_clipboard(self, action):
        with self.input_turn():  # the paste must not land in the middle of another key's typing
            set_clipboard(self.substitute(action['text']))
            if action.get('paste'):
                send_hotkey('ctrl+v')

    def act_window(self, action):
        with self.input_turn():
            if not window_action(action['op'], action.get('process', '')):
                raise ValueError('There is no such window')

    def act_button(self, action):
        with self.waiting():  # the program may take a moment to answer; press() has a thread with COM of its own
            load('grab').press(action)

    def act_homeassistant(self, action):
        """From the Wi-Fi beta, where the panel sends it: skipped, the other steps still run."""
        key = self.active_press[-1] if self.active_press else None
        if key not in self.beta_steps_logged:
            self.beta_steps_logged.add(key)
            self.log('Skipped a Home Assistant step' + (f' on button {key[3]}' if key and key[3] else '')
                     + ': these run only on the beta panel firmware with Wi-Fi')

    def heartbeat(self, panel, now):
        """One beat: keeps the panel's PC indicator lit and its clock right without Wi-Fi."""
        panel.send_line('AD_PING')
        local = time.localtime()
        # The format and the offset from UTC: the panel keeps real UTC with it, so its network clock stays right
        # while the computer is away. A daylight-saving switch changes the offset and is sent at once, like a new format.
        hours = f'{self.clock_format()} {local.tm_gmtoff // 60:+d}'
        if now - self.clock_sent_at >= CLOCK_INTERVAL or hours != self.clock_hours_sent:  # a new format shows at once
            panel.send_line(f'AD_TIME {time.strftime("%Y-%m-%dT%H:%M:%S", local)} {hours}')
            self.clock_sent_at, self.clock_hours_sent = now, hours
        if now - self.boot_asked_at >= BOOT_CHECK_INTERVAL:  # the reader loop compares the answer's bootId
            panel.send_line('{"cmd":"get_info"}')
            self.boot_asked_at = now

    def heartbeat_loop(self, panel):
        # A thread of its own: slow sensor or focus ticks must not make the
        # panel report a lost PC.
        try:
            while not self.stop.is_set() and panel is self.panel and not self.connection_failed.is_set():
                self.heartbeat(panel, time.monotonic())
                self.stop.wait(1)
        except Exception as exc:  # any error: a heartbeat thread that ends quietly leaves the panel on "PC lost"
            if not self.stop.is_set() and self.fail_link(panel):  # without a heartbeat the panel shows a lost PC
                self.log(f'Heartbeat failed: {exc!r}')

    def submit(self, *jobs):
        """Queue jobs all-or-nothing; raises Busy when the queue cannot take them, so callers can report it."""
        with self.enqueue_lock:
            if self.jobs.maxsize - self.jobs.qsize() < len(jobs):
                self.dropped_jobs += len(jobs)
                raise Busy('The host is busy: the action queue is full')
            for job in jobs:
                self.jobs.put_nowait(job)

    def schedule_job(self, job, delay):
        timer = threading.Timer(delay, self.enqueue_later, args=(job,))
        timer.daemon = True
        timer.start()

    def enqueue_later(self, job):
        """A timer's job. A dropped 'single-due' forgets its waiting tap, or a tap minutes later would count as
        the second of a double tap. The single tap itself is dropped, like any press a full queue cannot take."""
        if not self.enqueue(job) and job[0] == 'single-due':
            _, identity, token = job
            with self.state_lock:
                self.forget_tap(identity, token)

    def enqueue(self, job):
        """Queue a job from inside the host; a full queue is logged and counted. Returns whether it was queued."""
        try:
            self.submit(job)
        except Busy as exc:
            self.log(f'{exc}; dropped {job[0]}')
            return False
        return True

    def drop_queued_presses(self):
        """Forget key presses queued before a reconnect so they are never replayed against the new session."""
        kept, dropped = [], 0
        with self.enqueue_lock:
            while True:
                try:
                    job = self.jobs.get_nowait()
                except queue.Empty:
                    break
                self.jobs.task_done()
                if job[0] in ('press', 'api-press'):
                    dropped += 1
                else:
                    kept.append(job)
            for job in kept:
                self.jobs.put_nowait(job)
        if dropped:
            self.log(f'Dropped {dropped} queued key press(es) from before the reconnect')

    def reader_loop(self, panel):
        try:
            while not self.stop.is_set() and panel is self.panel:
                for line in panel.read_lines():
                    if self.note_answer(panel, line):  # AD_WIFI_* and AD_LINK_*: for wifi_ask
                        continue
                    note_reply(panel, line)
                    if line.startswith('AD_IMG_DATA OK '):
                        continue  # one every 2 KB of an upload, too many for the verbose log
                    if line.startswith('{'):
                        try:
                            message = json.loads(line)
                        except ValueError:
                            continue
                        if isinstance(message, dict):
                            daemon_messages.handle(self, panel, message)
                    elif self.args.verbose and line:
                        self.log('Panel: ' + line[:200])
        except Exception as exc:
            current = self.fail_link(panel)  # first: publishing waits for the state lock, the reconnect must not
            if current and not self.stop.is_set():  # the reader of a replaced link says nothing about the new one
                link = 'Wi-Fi' if self.on_wifi_link() else 'USB'
                self.log(f'{link} disconnected: {exc if isinstance(exc, OSError) else repr(exc)}')
                self.publish_runtime(False, exc, force=True)
        finally:
            self.fail_link(panel)

    JOBS = {  # the first item of a queued job -> the method that gets the rest of it
        'press': 'panel_press', 'single-due': 'run_single_tap', 'api-press': 'api_press', 'feedback': 'give_feedback',
        # picked through the API, a command file or the editor: the focus rules wait, as for a profile picked on the panel
        'profile': 'switch_profile', 'show': 'show_view', 'page': 'switch_page', 'focus-profile': 'follow_focus',
        'actions': 'start_actions', 'var': 'set_variable', 'state': 'set_button_state', 'grid': 'choose_grid',
        'push': 'refresh_page', 'force-push': 'redraw_page', 'image-missing': 'resend_image',
        'brightness': 'apply_brightness', 'panel-brightness': 'save_panel_brightness', 'dim': 'dim_display',
        'wake': 'wake_display', 'panel-woke': 'note_panel_woke', 'screen-deck': 'note_ambient_left',
        'panel-unlocked': 'note_panel_unlocked',
        'notify': 'show_notice',  # not a PANEL_JOB: without a panel it becomes a Windows notification
        'rail': 'touch_rail', 'nav': 'touch_nav', 'fader': 'move_fader', 'mute': 'touch_mute', 'quick': 'quick_audio'}

    def handle_job(self, job):
        method = self.JOBS.get(job[0])
        if method:
            getattr(self, method)(*job[1:])

    def panel_press(self, slot, label, hold=False, at=None):
        """A press the panel reported: the label it showed there and when the line arrived."""
        if self.dimmed:
            self.wake_display()  # the press that wakes the panel is not an action
            return
        if at is not None and time.monotonic() - at > STALE_PRESS_SECONDS:
            self.dropped_jobs += 1
            self.log(f'Dropped a stale key press for button {slot}')
            self.give_feedback(slot, False)
            return
        self.last_activity = time.monotonic()
        current = next((b for b in self.current_buttons() if b['id'] == slot), None)
        path = (self.profile, self.page)
        shown = label is None or label == (current or {}).get('label') or any(
            entry_path == path and labels.get(slot) == label for entry_path, labels in self.pushed_labels)
        if not (current and shown):  # the panel showed another key there (a page change crossed the press)
            self.log(f'Ignored a press on button {slot}: the panel showed a different key')
            self.give_feedback(slot, False)
        elif not hold and any(b['id'] == slot and b.get('double_actions') for b in self.effective_buttons()):
            self.tap_with_double(slot, at)
        else:
            self.start_press(slot, hold=hold)

    def run_single_tap(self, identity, token):
        """The wait for a second tap is over: run the first one, unless another tap or page came in between."""
        if self.forget_tap(identity, token) and identity[:2] == (self.profile, self.page):
            self.start_press(identity[2])

    def forget_tap(self, identity, token):
        """Drop the tap waiting for a second one; False when `token` is not the one that waits."""
        if (self.pending_single.get(identity) or (None,))[0] != token:
            return False
        del self.pending_single[identity]
        return True

    def api_press(self, slot):
        self.wake_display()
        self.start_press(slot)

    def follow_focus(self, profile):
        if not self.profile_locked:
            self.switch_profile(profile, auto=True)

    def show_view(self, profile, page):
        self.switch_profile(profile, page=page)
        if page != self.page:
            self.switch_page(page)

    def refresh_page(self):
        # Live values are not refreshed under a dark screen or the clock: the next push after waking sends them.
        if not (self.dimmed or self.ambient_active):
            self.push_page()

    def redraw_page(self):
        self.push_page(force=True)

    def set_variable(self, name, value):
        # text cut in the middle of an emoji holds a lone surrogate, which no file or label can hold: it becomes ?
        self.custom_vars[name] = str(value).encode('utf-8', 'replace').decode('utf-8')
        self.push_page()

    def resend_image(self, name):
        """The panel dropped an image from its cache that the host thought it had: send it again, at most once a minute
        per image, so an image that cannot be shown does not loop."""
        now = time.monotonic()
        if self.panel is not None and now - self.images_asked.get(name, float('-inf')) > 60:
            self.images_asked[name] = now
            self.panel.assets_sent.pop(name, None)
            self.push_page(force=True)

    def touch_wakes(self):
        """Count a touch. True when it only woke a dimmed panel, as the first touch on a key does."""
        self.last_activity = time.monotonic()
        if self.dimmed:
            self.wake_display()
            return True
        return False

    def touch_rail(self, index):
        if not self.touch_wakes():
            self.use_rail_shortcut(index)

    def touch_nav(self, what, step):
        """A swipe or the Back button on the panel."""
        if not self.touch_wakes():
            try:
                self.navigate(what, step)
            except ValueError as exc:  # the panel refused the page (too large): it still shows the old one
                self.log(f'Could not move there: {exc}')

    def move_fader(self, target, level):
        self.last_activity = time.monotonic()
        if remote_devices.is_fader(target):
            remote_devices.set_volume(target, level)
        else:
            control_audio(target, 'volume', level)

    def touch_mute(self, target):
        self.last_activity = time.monotonic()
        if remote_devices.is_fader(target):
            remote_devices.toggle_mute(target)
        else:
            control_audio(target, 'toggle')
        self.cockpit_at = 0.0  # show the new state on the panel at once

    def quick_audio(self, what):
        """Quick settings: name both default sound devices ('read'), or move one ('output', 'input') to the next."""
        from system_audio import quick_device
        for device in ('output', 'input'):
            if what not in ('read', device):
                continue
            try:
                name = quick_device(device == 'input', what == device)
            except (ImportError, OSError, ValueError, AttributeError) as exc:
                self.log(f'Audio {device}: {exc}')
                name = 'Unavailable'
            if self.panel is not None:
                self.panel.send_line(f'AD_{device.upper()} ' + ' '.join(name.split())[:60])
        self.cockpit_at = 0.0

    def note_panel_woke(self):
        """The panel already restored its backlight after a touch."""
        self.last_activity = time.monotonic()
        self.leave_ambient()
        if self.dimmed:
            self.log('Panel woke by touch')
        self.dimmed = False

    def note_ambient_left(self):
        """A touch on the ambient screen already returned the panel to the deck."""
        self.last_activity = time.monotonic()
        self.ambient_active = self.ambient_requested = False

    def note_panel_unlocked(self):
        self.panel_locked = False  # by a hold on its lock badge
        self.log('Panel unlocked by touch')

    def worker_loop(self):
        self.worker_ident = threading.get_ident()  # input_turn refuses to wait for the keyboard on this thread
        while not self.stop.is_set():
            try:
                job = self.jobs.get(timeout=.2)
            except queue.Empty:
                continue
            try:
                with self.state_lock:
                    if job[0] in PANEL_JOBS and not self.panel_online:
                        self.dropped_jobs += 1
                        self.log(f'The panel is not connected; dropped {job[0]}')
                    else:
                        self.handle_job(job)
            except Exception as exc:
                self.log(f'Action failed: {exc}')
            finally:
                self.jobs.task_done()

    def focus_tick(self):
        if self.profile_locked or self.args.no_focus or not self.config.get('auto_profiles', True):
            return
        with self.state_lock.suspended():  # on Linux this can wait for the desktop to answer
            context = foreground_context()
        self.foreground = context
        if self.profile_locked:  # locked in the meantime
            return
        if not context.get('exe') or is_neutral_window(context):
            return
        if self.manual_focus_exe:
            if context['exe'] == self.manual_focus_exe:
                return
            self.manual_focus_exe = ''
        profiles = self.config['profiles'].items()
        # The window's own program wins over a child process: Chrome runs claude.exe for its extension, and is still Chrome.
        # Without .exe on both sides: Linux names the program 'chrome' where the rule says chrome.exe
        exe = context['exe'].lower().removesuffix('.exe')
        own = next((name for name, p in profiles if any(
            pattern.strip().lower().removeprefix('process:').strip().removesuffix('.exe') == exe
            for pattern in p.get('match', []))), None)
        match = own or next((name for name, p in profiles
                             if any(matches_foreground(pattern, context) for pattern in p.get('match', []))), None)
        if match:
            if match != self.profile:
                if self.auto_profile is None:
                    self.profile_before_auto = self.profile
                    self.view_before_auto = (self.profile, self.page, list(self.folder_stack))
                self.auto_profile = match
                self.enqueue(('focus-profile', match))
        elif self.auto_profile is not None:
            self.auto_profile = None
            before, self.profile_before_auto = self.profile_before_auto, None
            self.resume_view, self.view_before_auto = self.view_before_auto, None
            self.enqueue(('focus-profile', before if before in self.config['profiles'] else home_profile(self.config)))

    def note_panel_restart(self, previous_boot):
        # A new bootId on reconnect means the panel itself restarted; a crash or power dip is worth telling the user.
        report = restart_report(previous_boot, self.device_info)
        if report:
            self.log(report[0])
            if report[1]:
                self.notify('Tessera panel', report[1])

    def take_command(self, path):
        """The command file the editor, the tray and the terminal UI write: show a profile or a page, maybe run a key."""
        taken = path.with_name('deck-command.taken.local.json')
        try:
            os.replace(path, taken)  # a command written while this one is read gets its own turn
        except OSError as exc:  # held open by a scanner or the writer: tried again next second
            self.log_problem('command', f'The command file could not be taken; trying again: {exc}')
            return
        self.log_problem('command')
        try:
            command = json.loads(taken.read_text(encoding='utf-8'))
            if 'grid' in command:  # the editor's grid choice
                self.enqueue(('grid', key_grid.parse_grid(command['grid'])))
            if command.get('profile') in self.config['profiles']:
                self.enqueue(('wake',))
                if command.get('page') not in self.config['profiles'][command['profile']]['pages']:
                    self.enqueue(('profile', command['profile']))
                else:  # one job: the profile's first page never shows in between
                    self.enqueue(('show', command['profile'], command['page']))
                    # the editor's Run now: a press the host finds more than 10 s late is skipped, not run by surprise
                    if type(command.get('press')) is int and 1 <= command['press'] <= self.grid.keys \
                            and abs(time.time() - float(command.get('at', 0))) < 10:
                        self.enqueue(('api-press', command['press']))
        except (OSError, ValueError, AttributeError, TypeError, KeyError) as exc:  # dropped, not retried forever
            self.log(f'Dropped a command that could not be read: {exc!r}')
        with contextlib.suppress(OSError):  # one that stays is replaced by the next command
            taken.unlink(missing_ok=True)

    def take_link(self, panel, port):
        """Make `panel` the connected one. Under link_lock, so a thread of the old link cannot fail this one, and under
        state_lock (always the outer of the two), so nobody sees the new panel with the old one's port or grid."""
        with self.state_lock, self.link_lock:
            self.connection_failed.set()  # also on the first link: the API refuses presses until the old ones are dropped
            self.panel, self.port = panel, port
            previous_boot = self.device_info.get('bootId')
            self.device_info = getattr(panel, 'info', {}) or {}
            grid = getattr(panel, 'grid', None)  # a stand-in panel in the tests may have none
            self.note_grid(grid if isinstance(grid, key_grid.Grid) else key_grid.DEFAULT)
            self.note_panel_restart(previous_boot)
            self.cockpit_sent = {}
            if not str(port).startswith('wifi:'):  # a USB port; the Wi-Fi address is kept in link.local.json
                remember_port(port, self.device_state_path)
            self.drop_queued_presses()
            self.connection_failed.clear()

    def panel_services(self):
        """The services that write their screen's lines themselves, and the get_info field of firmware with that screen."""
        return ((self.t3, 't3Max'), (self.todo, 'todoMax'), (self.spotify, 'spotifyRows'))

    def attach_t3(self):
        """Give the T3, to-do and Spotify screens the panel's line, if its firmware has them."""
        for service, field in self.panel_services():
            if self.panel is not None and self.device_info.get(field):
                service.attach(self.panel.send_line)
            else:
                service.detach()

    def t3_status(self):
        state = self.t3.state
        return {'url': self.t3.url(), 'signed_in': self.t3.signed_in(),
                **{key: state[key] for key in ('connected', 'problem', 'waiting', 'working', 'lanes')}}

    def fail_link(self, panel):
        """Mark the link down if `panel` is still the connected one; the check and the flag cannot be split by a reconnect."""
        with self.link_lock:
            if panel is self.panel:
                self.connection_failed.set()
                for service, _ in self.panel_services():
                    service.detach()
                return True
        return False

    def forget_unplugged(self, installed):
        """A device that was unplugged, or another one on its port, is asked again."""
        self.passed_over = {port: entry for port, entry in self.passed_over.items()
                            if port in installed and installed[port] == entry[0]}

    def port_tick(self):
        """Each second while no panel is connected: the wait between attempts grows to 10 s, and a replug inside it
        must still count. Listing the ports opens none of them. A replug quicker than a second can be missed: pyserial
        gives no id per connection, and a reset (also a flasher's) keeps the port in the list."""
        if self.passed_over and not self.panel_online:
            with contextlib.suppress(ImportError, OSError):
                self.forget_unplugged(_installed_ports())
        self.usb_tick()

    def usb_tick(self):
        """On Wi-Fi, a panel's USB port that appears (the cable was plugged in) moves the host to USB: the Wi-Fi link is
        let go and the reconnect tries USB first. A port that was already there, or that failed before, does not."""
        if not self.on_wifi_link() or not self.panel_online:
            self.usb_ports_seen = None
            return
        if pinned_port(self.device_state_path.parent) or self.args.port:
            return
        now = time.monotonic()
        if now - self.usb_checked_at < USB_CHECK_SECONDS:
            return
        self.usb_checked_at = now
        try:
            ports = set(_espressif_ports()) - set(self.passed_over)
        except (ImportError, OSError):
            return
        seen, self.usb_ports_seen = self.usb_ports_seen, ports
        if seen is not None and ports - seen:
            self.log(f'USB cable plugged in ({", ".join(sorted(ports - seen))}): moving the panel to USB')
            self.fail_link(self.panel)

    def open_panel(self):
        """USB first, when a panel is plugged in; otherwise the panel over Wi-Fi, if this computer is paired with it."""
        try:
            return self.open_usb()
        except OSError as usb:
            if pinned_port(self.device_state_path.parent) or self.args.port or not self.wifi_paired():
                raise
            try:
                return self.open_wifi()
            except OSError as wifi:
                raise OSError(f'{usb}; {wifi}') from wifi

    def open_usb(self):
        """Open the first candidate port that completes the identity and protocol handshake."""
        failures = []
        # the user named the panel's port: no other device is opened, and the panel is not followed to another port
        pinned = pinned_port(self.device_state_path.parent)
        try:
            installed = _installed_ports()
        except (ImportError, OSError):
            installed = {}  # a list that failed says nothing about what was unplugged: the records stay
        else:
            self.forget_unplugged(installed)
        for port in [pinned] if pinned else candidate_ports(self.args.port, self.device_state_path, installed):
            device = device_name(port)  # the port list's name; a pinned port on Linux may be a link to it
            entry = self.passed_over.get(device)
            if entry and entry[2] >= SILENT_TRIES:
                failures.append(entry[1])
                continue
            try:
                return self.panel_factory(port, self.log), port
            except DeviceRejected as exc:
                failures.append(str(exc))
                # A silent remembered or named panel is always asked again: it may hang and come back without leaving USB.
                # Firmware this host does not speak stays so until it is flashed. The editor's install restarts the host,
                # which forgets this; after another flasher the panel is asked again once it is unplugged or the host restarts.
                if device in installed and (exc.kind in ('board', 'protocol') or exc.kind == 'silent' and port != pinned
                                            and not is_remembered_panel(port, self.device_state_path, installed)):
                    silent = (entry[2] if entry else 0) + 1
                    self.passed_over[device] = [installed[device], str(exc), silent if exc.kind == 'silent' else SILENT_TRIES]
            except OSError as exc:
                failures.append(port_trouble(port, exc))
        if pinned:  # the likeliest cause is a panel that now has another port name, which a pinned host does not follow
            failures.append(f'Tessera is set to use only {pinned}')
        raise OSError('; '.join(failures) or 'No USB port found')

    def start_services(self):
        threading.Thread(target=self.worker_loop, daemon=True).start()
        self.api = ControlServer(self, Path(self.args.profiles).with_name('deck-api.local.json'))
        self.api.start()
        self.plugins = PluginManager(Path(__file__).resolve().parents[1] / 'plugins', Path(__file__).with_name('plugins'),
                                     lambda: f'http://127.0.0.1:{self.api.server.server_port}', self.api.add_grant,
                                     self.api.remove_grant, log=self.log)
        for service in (self.pc, self.t3, self.discord, self.todo, self.spotify):
            service.start()

    def stop_services(self):
        self.stop.set()
        if self.plugins is not None:
            self.plugins.stop_all()
        self.api.stop()
        self.t3.stop(wait=2)
        self.discord.stop.set()
        self.todo.stop(wait=2)
        self.spotify.stop(wait=2)
        self.pc.stop()
        self.live.flush()
        self.publish_runtime(False, 'The host has stopped', force=True)
        if self.panel:
            self.panel.close()

    def stop_requested(self):
        """Whether the stop file (deck_control.Controller.stop) names this process."""
        path = Path(__file__).with_name('deck-stop.local.json')
        if path.exists():
            with contextlib.suppress(ValueError, OSError, AttributeError):
                return json.loads(path.read_text(encoding='utf-8')).get('pid') == os.getpid()
        return False

    def set_up_link(self):
        """Open the panel and bring it up to date: its threads, brightness, lock and page."""
        self.take_link(*self.open_panel())
        self.attach_t3()
        self.connect_error = None
        threading.Thread(target=self.reader_loop, args=(self.panel,), daemon=True).start()
        self.clock_sent_at, self.night_sent, self.rotation_sent = float('-inf'), None, None
        threading.Thread(target=self.heartbeat_loop, args=(self.panel,), daemon=True).start()
        self.ambient_active, self.ambient_requested, self.ambient_sent = False, False, ''
        with self.state_lock:
            self.last_activity = time.monotonic()
            self.apply_brightness()
            self.locked = False  # the panel is lit again: lock_tick dims it once more if the PC is locked
            if self.panel_locked:  # a restarted panel boots unlocked
                self.panel.send_line('AD_PANEL_LOCK 1')
            self.push_first_page()
            self.panel.send_line('AD_SCREEN deck')  # a restarted host may find the ambient clock showing
        self.publish_runtime(True, force=True)
        missed = self.reconnect.recovered()
        self.log(f'{"Wi-Fi" if self.on_wifi_link() else "USB"} ready on {self.port}'
                 + (f' after {missed} failed attempts' if missed > 1 else ''))

    def drop_panel(self):
        """Let go of the panel, if there is one: its services stop writing to it and its port is closed."""
        with self.state_lock:  # the worker and the control API read self.panel under this lock
            self.fail_link(self.panel)
            old, self.panel = self.panel, None
        if old:
            with contextlib.suppress(Exception):  # a port that is gone can fail to close, with any error
                old.close()

    def connect(self):
        """One attempt to connect; when it fails, retry_at says when to try again."""
        self.drop_panel()
        try:
            self.set_up_link()
        except Exception as exc:  # whatever went wrong, try again: an error here used to end the host
            reason = str(exc) if isinstance(exc, (OSError, ValueError)) else f'{type(exc).__name__}: {exc}'
            wait, show = self.reconnect.failed(reason)
            if show:
                self.log(f'USB: {reason}; retrying in {wait} seconds')
            self.drop_panel()  # it may have opened before something else failed: the next attempt needs its port
            self.retry_at, self.connect_error = time.monotonic() + wait, exc
            try:  # after the retry is set: what failed above can fail again here, and must not end the loop
                self.publish_runtime(False, exc, force=True)
            except Exception as report:
                self.log(f'USB: the state could not be published: {report!r}')

    @contextlib.contextmanager
    def background_task(self, locked=False):
        """A part of the main loop that may fail without ending it, under state_lock when `locked`."""
        try:
            with self.state_lock if locked else contextlib.nullcontext():
                yield
        except Exception as exc:  # e.g. the cable was pulled while dimming, a full disk, a locked file
            self.log(f'Background task failed: {exc!r}')

    def run_ticks(self):
        now = time.monotonic()
        # Ticks that change what the worker also changes (profile, ambient screen, rail, panel) run under
        # state_lock; their slow parts (sound sessions) let go of it. The others only read or keep their own.
        for tick, arguments, locked in ((self.agent_tick, (now,), False), (self.stats_tick, (now,), False),
                                        (self.ambient_tick, (now,), True), (self.plugin_tick, (now,), False),
                                        (self.cockpit_tick, (now,), True), (self.live_tick, (), False),
                                        (self.brightness_tick, (), True), (self.focus_tick, (), True),
                                        (self.port_tick, (), False), (self.reload_profiles, (), False)):
            with self.background_task(locked):
                tick(*arguments)
        command_path = Path(__file__).with_name('deck-command.local.json')
        if command_path.exists():
            self.take_command(command_path)
        locked = None
        with self.background_task():  # not under the state lock: Linux asks other programs, which may be slow
            locked = session_locked()
        with self.background_task(locked=True):
            self.trigger_tick(time.monotonic())
            if locked is not None:
                self.lock_tick(locked)
            self.idle_tick(time.monotonic())

    def run(self):
        self.start_services()
        startup_fired = False
        try:  # triggers, timers and plugins keep running while no panel is connected
            while not self.stop.is_set():
                if self.stop_requested():
                    break
                if not self.panel_online and time.monotonic() >= self.retry_at:
                    self.connect()
                if not startup_fired:  # after the first try to connect, with or without a panel
                    self.fire_trigger({'type': 'startup'})
                    startup_fired = True
                self.run_ticks()
                online = self.panel_online
                with self.background_task():
                    self.publish_runtime(online, None if online else self.connect_error)
                if online:
                    self.enqueue(('push',))
                self.stop.wait(1)
        except KeyboardInterrupt:
            pass
        finally:
            self.stop_services()


def main():
    load('processes').name_process('Tessera')  # so that `killall Tessera` finds it
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', default=DEFAULT_PORT)
    parser.add_argument('--profiles', default=str(Path(__file__).with_name('profiles.json')))
    parser.add_argument('--no-focus', action='store_true')
    parser.add_argument('--selftest', '--validate', dest='validate', action='store_true',
                        help='Validate the configuration without USB or key presses')
    parser.add_argument('-v', '--verbose', action='store_true')
    args = parser.parse_args()
    Daemon.load_profiles(args.profiles)
    if args.validate:
        print('Configuration and hotkeys are valid. No actions were run.')
        return
    lock = InstanceLock(Path(__file__).with_name('deck-host.local.lock'))
    if not lock.acquire():
        print('Another Tessera host is already running; exiting.')
        return
    try:
        Daemon(args).run()
    finally:
        lock.release()


if __name__ == '__main__':
    main()
