"""Closing the editor: unsaved edits and unfinished keys must not vanish without a question, and neither closing the
window nor a program update may cut off a firmware install that is running."""
import ctypes
from ctypes import wintypes
import json
import os
import sys
import threading
import types
import unittest
from unittest.mock import Mock, patch

from repo import ROOT, one_page_config, temp_folder
from host_support import idle_editor
import tessera_app
import test_editor
from test_editor import run_editor

# The page's own listeners are kept, so a test can fire the beforeunload the browser would fire.
CATCH = "const listeners = {}; const context = vm.createContext({listeners, document, window: Object.assign(stub(), {addEventListener: (type, fn) => (listeners[type] ||= []).push(fn)}),"
HARNESS = test_editor.EDITOR_HARNESS.replace('const context = vm.createContext({document, window: stub(),', CATCH)
assert HARNESS != test_editor.EDITOR_HARNESS


def run_page(test, script):
    with patch.object(test_editor, 'EDITOR_HARNESS', HARNESS):
        return run_editor(test, script)


PAGE = '''
config = {default_profile: 'Main', profiles: {Main: {match: [], pages: {First: [
  {id: 1, label: 'Copy', icon: 'ok', actions: [{type: 'hotkey', keys: 'ctrl+c'}]}]}}}};
profile = 'Main'; page = 'First'; savedBase = clone(config); revision = 'r1'; dirty = false;
const asked = () => { const event = {prevented: false, preventDefault() { this.prevented = true; }}; listeners.beforeunload.forEach(fn => fn(event)); return event.prevented; };
'''


class UnloadTests(unittest.TestCase):
    def test_leaving_warns_while_a_key_is_an_unfinished_draft(self):
        found = run_page(self, PAGE + '''
const clean = asked();
config.profiles.Main.pages.First[0].label = '';   // the name is cleared: the last save left the key out, so nothing is dirty
const nameless = asked();
config.profiles.Main.pages.First[0].label = 'Open';
config.profiles.Main.pages.First[0].actions = [{type: 'open', target: ''}];
return {clean, nameless, noTarget: asked()};
''')
        self.assertEqual(found, {'clean': False, 'nameless': True, 'noTarget': True})

    def test_closing_the_window_sends_the_edit_that_is_waiting(self):
        found = run_page(self, PAGE + '''
const sent = [];
api = async (path, data) => { sent.push(data.config.profiles.Main.pages.First[0].label); return {revision: 'r2'}; };
config.profiles.Main.pages.First[0].label = 'Renamed'; changed();   // the 650 ms timer has not fired
const unsaved = await flushBeforeClose();
return {unsaved, sent};
''')
        self.assertEqual(found, {'unsaved': False, 'sent': ['Renamed']})

    def test_closing_the_window_reports_a_save_that_failed(self):
        found = run_page(self, PAGE + '''
api = async () => { throw new Error('The PC did not answer'); };
toast = () => {};
config.profiles.Main.pages.First[0].label = 'Renamed'; changed();
return await flushBeforeClose();
''')
        self.assertIs(found, True)


class FakeWindow:
    """pywebview's window as far as the close path sees it: the page answers evaluate_js, and destroy closes the window
    the way pywebview does, by firing closing again, so a handler that holds every close keeps the window open."""
    def __init__(self, unsaved):
        self.unsaved, self.destroyed, self.asked, self.scripts, self.closes = unsaved, threading.Event(), [], [], 0
        self.events = types.SimpleNamespace(closing=Handlers(), resized=Handlers(), moved=Handlers(), shown=threading.Event())

    def evaluate_js(self, script, callback=None):
        self.scripts.append(script)
        threading.Thread(target=callback, args=(self.unsaved,)).start()
        return 'true'

    def create_confirmation_dialog(self, title, message):
        self.asked.append(message)
        return self.answer

    def destroy(self):
        if not self.events.closing.fire():
            self.closes += 1
            self.destroyed.set()


class Handlers:
    def __init__(self):
        self.items = []

    def __iadd__(self, fn):
        self.items.append(fn)
        return self

    def fire(self):
        return any(fn() is False for fn in self.items)


class WindowCloseTests(unittest.TestCase):
    def close_with(self, unsaved, answer=True, workbench=False):
        from platform_windows import editor_window
        window = FakeWindow(unsaved)
        window.answer = answer
        window.events.shown = Handlers() if workbench else window.events.shown
        outcome = {}

        def start(*args, **kwargs):
            outcome['cancelled'] = window.events.closing.fire()
            outcome['closed'] = window.destroyed.wait(2)
        fake = types.SimpleNamespace(settings={}, screens=[types.SimpleNamespace(width=1920, height=1080)],
                                     create_window=lambda *a, **k: window, start=start)
        saved = []
        with patch.dict(sys.modules, {'webview': fake}), patch('os.name', 'nt'), patch.object(editor_window, 'brand_taskbar_identity'):
            if workbench:
                editor_window.open_page_window('http://127.0.0.1:1/', lambda window: None, (1400, 900), ROOT)
            else:
                editor_window.open_native_window('http://127.0.0.1:1/', lambda screen: (900, 700, None, None), saved.append, (1050, 640), ROOT)
        return window, outcome

    def test_the_window_asks_the_page_before_it_closes(self):
        window, outcome = self.close_with(unsaved=False)
        self.assertEqual(window.scripts, ['flushBeforeClose()'])
        self.assertTrue(outcome['cancelled'])  # the close is held until the page has answered
        self.assertTrue(outcome['closed'])
        self.assertEqual(window.closes, 1)
        self.assertEqual(window.asked, [])

    def test_unsaved_work_is_asked_about_and_the_window_stays_on_no(self):
        for workbench in (False, True):
            with self.subTest(workbench=workbench):
                window, outcome = self.close_with(unsaved=True, answer=False, workbench=workbench)
                self.assertEqual(len(window.asked), 1)
                self.assertFalse(outcome['closed'])
                self.assertEqual(window.closes, 0)

    def test_the_workbench_saves_before_it_closes(self):
        window, outcome = self.close_with(unsaved=False, workbench=True)
        self.assertEqual(window.scripts, ['flushBeforeClose()'])
        self.assertTrue(outcome['cancelled'])
        self.assertTrue(outcome['closed'])
        self.assertEqual(window.asked, [])

    def test_unsaved_work_is_dropped_only_on_yes(self):
        window, outcome = self.close_with(unsaved=True, answer=True)
        self.assertEqual(len(window.asked), 1)
        self.assertTrue(outcome['closed'])
        self.assertEqual(window.closes, 1)
        self.assertEqual(window.scripts, ['flushBeforeClose()'])  # the second closing, from destroy, does not ask the page again


class WindowHandleTests(unittest.TestCase):
    """Finding the editor's window among others with the same title, by a handle that does not fit in 32 bits."""
    EXPLORER, EDITOR = 0x1_0000_0010, 0x1_0000_0020

    def setUp(self):
        owners = {self.EXPLORER: os.getpid() + 1, self.EDITOR: os.getpid()}
        self.user32 = user32 = Mock()

        def owner(hwnd, pid):
            pid._obj.value = owners[hwnd]
            return 1

        def text(hwnd, buffer, size):
            buffer.value = 'Tessera'
            return 7
        user32.EnumWindows.side_effect = lambda visit, value: all(visit(hwnd, value) for hwnd in owners)
        user32.GetWindowThreadProcessId.side_effect = owner
        user32.GetWindowTextLengthW.return_value = 7
        user32.GetWindowTextW.side_effect = text
        for name, value in (('WinDLL', Mock(return_value=user32)), ('WINFUNCTYPE', getattr(ctypes, 'WINFUNCTYPE', ctypes.CFUNCTYPE))):
            patcher = patch.object(ctypes, name, value, create=True)
            patcher.start()
            self.addCleanup(patcher.stop)

    def test_the_first_size_goes_to_the_editors_own_window(self):
        from platform_windows import editor_window
        window = types.SimpleNamespace(events=types.SimpleNamespace(shown=threading.Event()))
        window.events.shown.set()
        editor_window.fit_to_work_area(window)
        self.assertEqual([call.args[0] for call in self.user32.SetWindowPos.call_args_list], [self.EDITOR])
        self.assertEqual(self.user32.SetWindowPos.argtypes[0], wintypes.HWND)

    def test_a_running_editor_is_raised_by_its_whole_handle(self):
        from platform_windows import editor_window, input as windows_input
        with patch('os.name', 'nt'), patch.object(windows_input, 'bring_to_front') as front:
            self.assertTrue(editor_window.activate_window(os.getpid()))
            front.assert_called_once_with(self.user32, self.EDITOR)
            self.assertFalse(editor_window.activate_window(os.getpid() + 2))
        for name in ('IsIconic', 'ShowWindow', 'SetForegroundWindow', 'BringWindowToTop'):
            self.assertEqual(getattr(self.user32, name).argtypes[0], wintypes.HWND, name)
        self.assertEqual(self.user32.GetForegroundWindow.restype, wintypes.HWND)


class FirmwareInstallTests(unittest.TestCase):
    def setUp(self):
        self.temp = temp_folder(self)
        self.profiles = self.temp / 'profiles.json'
        self.profiles.write_text(json.dumps(one_page_config()))

    def test_the_program_update_is_refused_while_the_panel_firmware_is_installing(self):
        editor = idle_editor(self.profiles)
        editor.last_release = {'newer': True, 'latest': '9.9.9'}
        editor.firmware_lock.acquire()
        self.addCleanup(editor.firmware_lock.release)
        with patch('updates.download_host') as download, patch.object(tessera_app.Editor, 'restart_soon') as restart:
            with self.assertRaises(ValueError) as raised:
                editor.install_host_update()
        download.assert_not_called()  # the restart would cut esptool off mid-write
        restart.assert_not_called()
        self.assertIn('firmware', str(raised.exception))

    def test_a_firmware_install_is_refused_while_the_program_update_runs(self):
        import firmware_update
        from test_firmware_update import fake_build
        folder = self.temp
        package = firmware_update.build_package(fake_build(folder), folder / 'dist', '1.2.3', 5)
        editor = tessera_app.Editor(self.profiles, Mock(**{'processes.return_value': []}),
                                    dashboard=lambda: {'running': False, 'device': {}})
        editor.last_release = {'newer': True, 'latest': '9.9.9'}
        downloading, go_on, refused = threading.Event(), threading.Event(), []

        def download(release, target):
            downloading.set()
            go_on.wait(5)
            return target / 'tessera.zip'

        def press_install():
            try:
                editor.command('firmware-install', {'package': str(package)})
            except ValueError as exc:
                refused.append(str(exc))
        no_port = firmware_update.InstallError('No USB port was found.')  # an install let through ends here, before any port
        with patch('updates.download_host', download), patch('updates.install_host', return_value=3), \
                patch('tessera_app.subprocess.run', return_value=Mock(returncode=0, stdout='', stderr='')), \
                patch.object(tessera_app.Editor, 'restart_soon'), patch.object(tessera_app.Editor, 'firmware_port', side_effect=no_port), \
                patch('tessera_app.FIRMWARE_FLAG_PATH', folder / 'firmware-install.local.json'):
            update = threading.Thread(target=editor.install_host_update)
            update.start()
            self.assertTrue(downloading.wait(5))
            press_install()  # while the new version downloads
            go_on.set()
            update.join(5)
            press_install()  # after the restart was set off: it ends this editor in a moment
        self.assertEqual(len(refused), 2, 'an install ran while the program update could restart the editor')
        self.assertIn('Tessera update', refused[0])  # the refusal names the update, not only a firmware install
        self.assertEqual(editor.firmware_job, {'state': 'idle'})

    def test_the_update_button_is_off_while_the_firmware_installs(self):
        found = run_editor(self, '''
api = async () => ({job: {state: 'running', stage: 'writing', percent: 40}});
await pollFirmware();
const during = $('#host-update').disabled === true;
api = async () => ({job: {state: 'done', stage: 'done', percent: 100, result: {installed: '1.2.3'}}});
await pollFirmware();
return {during, after: $('#host-update').disabled};
''')
        self.assertEqual(found, {'during': True, 'after': False})

    def test_closing_the_window_waits_for_a_running_firmware_install(self):
        servers, install, real = [], {}, tessera_app.make_server

        def make_server(*args, **kwargs):
            servers.append(real(*args, **kwargs))
            return servers[-1]

        def window(launch_url):
            # the install is running when the window closes, and ends a second and a half later
            lock = servers[0].editor.firmware_lock
            lock.acquire()
            install['lock'] = lock
            threading.Timer(1.5, lock.release).start()
            return True
        with patch.object(sys, 'argv', ['tessera_app.py', '--profiles', str(self.profiles)]),                 patch.object(tessera_app, 'make_server', make_server), patch.object(tessera_app, 'open_window', window):
            tessera_app.main()
        self.assertFalse(install['lock'].locked(), 'the editor ended while the install still ran')
