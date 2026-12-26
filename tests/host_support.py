"""Shared set-up for the host tests: the arguments of a test daemon and a daemon with a fake panel.

A test daemon works on a copy of the default profiles in a temporary folder, so the icons, counters and timers it
writes land there and not in host/, and it reads no real Claude Code or Codex sessions.
"""
import atexit
import json
from pathlib import Path
import shutil
import tempfile
import threading
import time
import types
import unittest
from unittest.mock import Mock, patch

from repo import ROOT, default_config, temp_folder
import remote_devices
import tesserad as deck


class _NoRemoteDevices:
    """KDE Connect as seen by the host tests: no paired device. A test daemon must not read (or press) the phone of the
    developer who runs the tests; test_remote_devices.py and test_kdeconnect*.py bring their own fakes."""

    @staticmethod
    def list_devices():
        return []

    @staticmethod
    def read_device(*args):
        raise OSError('no remote devices in the tests')

    write_volume = send_action = read_device


patch.object(remote_devices, '_system', return_value=_NoRemoteDevices).start()

FOLDER = Path(tempfile.mkdtemp(prefix='tessera-tests-'))
atexit.register(shutil.rmtree, FOLDER, True)
PROFILES = FOLDER / 'profiles.default.json'
shutil.copyfile(ROOT / 'host/profiles.default.json', PROFILES)


def tray_app(controller):
    """A TrayApp with a Mock for its tray icon. A real pystray icon keeps its window class until it is garbage
    collected, so the next test that builds one can fail with "Class already exists"."""
    import tessera_tray
    with patch.object(tessera_tray.pystray, 'Icon'):
        return tessera_tray.TrayApp(controller)


def args(path=PROFILES, port='TEST', no_focus=True):
    return types.SimpleNamespace(profiles=str(path), port=port, verbose=False,
                                 no_focus=no_focus, deck_only=True)


def test_daemon(path=PROFILES, port='TEST', no_focus=True):
    if path == PROFILES:  # a test that met a panel of another grid left it behind; each daemon starts on the 7 x 4 panel
        (FOLDER / 'deck-grid.local.json').unlink(missing_ok=True)
        path.with_suffix('.place.local.json').unlink(missing_ok=True)
    daemon = deck.Daemon(args(path, port=port, no_focus=no_focus))
    daemon.pc._media = dict  # reads nothing: the player on this PC is not the test's, and its open WinRT session crashes Python's exit
    daemon.pc_idle = lambda: float('inf')  # the PC running the tests is not idle; tests that need it set their own
    return daemon


def mock_daemon(path=PROFILES, **kwargs):
    """A test daemon whose panel, log and runtime file are Mocks."""
    daemon = test_daemon(path, **kwargs)
    daemon.panel, daemon.log, daemon.publish_runtime = Mock(), Mock(), Mock()
    return daemon


def profiles_file(test, config=None):
    """A profiles.json in a folder of its own: `config`, or the default profiles."""
    path = temp_folder(test) / 'profiles.json'
    path.write_text(json.dumps(config or default_config()), encoding='utf-8')
    return path


def idle_editor(path):
    """The editor of these profiles while no host runs."""
    import tessera_app
    return tessera_app.Editor(path, dashboard=lambda: {'running': False, 'device': {}})


def logged_daemon(path):
    """A test daemon of these profiles with a Mock for its log."""
    daemon = test_daemon(path)
    daemon.log = Mock()
    return daemon


def save_and_reload(daemon, config):
    """What the host does when the editor saves `config`."""
    Path(daemon.args.profiles).write_text(json.dumps(config), encoding='utf-8')
    daemon.profile_stamp = -1
    daemon.reload_profiles()


def trigger_clock(test, day, clock):
    """The day and the time (`day` and `clock` of the result) that daily triggers see during the test."""
    now = types.SimpleNamespace(day=day, clock=clock)
    test.enterContext(patch('daemon_ticks.time', types.SimpleNamespace(
        time=time.time, strftime=lambda pattern: now.day if pattern == '%Y-%m-%d' else now.clock)))
    return now


def run_until_stopped(test, daemon):
    """The main loop of the host, without its threads for the PC's state, its API and its plugins. Its own files (stop
    and command) are looked for next to the profiles; after five seconds it is stopped, as it would wait for a panel."""
    daemon.pc.start, daemon.pc.stop = Mock(), Mock()
    daemon.agent_scan_at = daemon.stats_scan_at = float('inf')
    timer = threading.Timer(5, daemon.stop.set)
    timer.start()
    test.addCleanup(timer.cancel)
    with patch.object(deck, '__file__', str(Path(daemon.args.profiles).with_name('tesserad.py'))), \
            patch.object(deck, 'ControlServer'), \
            patch.object(deck, 'PluginManager', return_value=Mock(**{'status.return_value': []})):
        daemon.run()


class HostCase(unittest.TestCase):
    def setUp(self):
        """A test never opens a real file, folder or program (the host log in an editor, the data folder in the file
        manager): the two launchers of the systems are replaced; `self.opened` lists what a test asked to open."""
        super().setUp()
        self.opened = Mock(name='opened')
        for target in ('platform_linux.programs.launch', 'platform_windows.processes.open_path'):
            self.enterContext(patch(target, self.opened))

    def daemon(self, config=None):
        daemon = mock_daemon()
        if config is not None:
            daemon.config = config
        return daemon
