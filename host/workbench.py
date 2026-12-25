"""The Workbench (host/editor/bench): its own process and window, and trying a key from it."""
from pathlib import Path
import math
import threading
import time
import webbrowser

from host_runtime import InstanceLock
from platform_support import load

SIZE = (1366, 768)
PAGE_FILES = ('.html', '.css', '.js', '.woff2')
MEDIA_KEYS = ('volumemute', 'volumedown', 'volumeup', 'playpause', 'medianext', 'mediaprev', 'mediastop')  # work everywhere
HIDE_SECONDS = .4  # Windows fades a window out, and gives the focus back only then
HOST_SECONDS = 35.0  # then our window comes back, even if the key still runs
LONGEST_HIDDEN = HOST_SECONDS - 10  # so a key that types has to be done well before that
SETTLE_SECONDS = 1  # a program needs a moment to take what the key typed


def page_file(folder, name):
    """The file of the page with this name, or None. Only files that lie in the folder itself."""
    file = Path(folder) / name
    known = '/' not in name and '\\' not in name and file.suffix in PAGE_FILES
    return file if known and file.is_file() else None


def steps_in(actions, later=False):
    """Every step as (step, later), also the steps a timer runs when it ends; those come `later`."""
    for step in actions if isinstance(actions, list) else ():
        if isinstance(step, dict):
            yield step, later
            yield from steps_in(step.get('actions'), True)


def tap_steps(key):
    """What a tap on the key runs, as in resolved_button of the host: a state's own steps, else those of the key."""
    if not isinstance(key, dict):
        return []
    own = key.get('actions') or []
    states = key.get('states') or [{}]
    first, *others = [state.get('actions', own) for state in states]
    if any(steps != first for steps in others):
        raise ValueError('This key does something else each time, and only the panel knows whose turn it is. Try it on the panel.')
    return first


def needs_focus(step):
    """Whether a step works on the program in front."""
    kind = step.get('type')
    if kind == 'hotkey':
        return str(step.get('keys')).lower() not in MEDIA_KEYS
    return kind in ('text', 'window', 'mouse') or (kind == 'clipboard' and bool(step.get('paste')))


def seconds_of(step):
    """How long a step may take at most. The host checks the numbers; one that is no number counts as nothing here."""
    def number(name, usual):
        value = step.get(name, usual)
        return value if type(value) in (int, float) else 0
    kind = step.get('type')
    if kind == 'delay':
        return number('ms', 100) / 1000
    if kind == 'text':
        text, pause = str(step.get('text')), number('delay_ms', 0)
        if pause and '$(' in text:  # filled in when it runs, for example with the clipboard: it may be any length
            return math.inf
        return pause * len(text) / 1000
    if kind in ('shell', 'script'):
        return number('timeout', 30)  # the usual times are those of act_shell, act_script and act_http
    return number('timeout', 5) if kind == 'http' else 0


def reason_not_to_try(actions, can_hide):
    """Why this key only runs safely from the panel, or None. `can_hide`: our window can get out of the way."""
    steps = list(steps_in(actions))
    if any(step.get('type') in ('press', 'state') for step, _ in steps):
        return 'This key works on another key, and which one depends on the page the panel shows. Try it on the panel.'
    if any(later and needs_focus(step) for step, later in steps):
        return 'This timer types or clicks when it ends, and that could be in the Workbench. Try it on the panel.'
    if not any(needs_focus(step) for step, _ in steps):
        return None
    if not can_hide:
        return 'This key works on the program in front, and that is the Workbench now. Try it on the panel.'
    if sum(seconds_of(step) for step, later in steps if not later) > LONGEST_HIDDEN:
        return 'This key takes too long to try here. Try it on the panel.'
    return None


class KeyTester:
    """Runs a key that may not be saved yet. Our window hides meanwhile, or it would catch what the key types.
    Keys that could still reach our page, or another key than the one that was meant, don't run at all."""

    def __init__(self):
        self.window = None  # stays None where we can't hide it: in a browser tab and on Linux
        self.lock = threading.Lock()

    def run(self, editor, data):
        actions = tap_steps(data.get('key'))
        if not isinstance(actions, list) or not actions:
            raise ValueError('This key does nothing yet.')
        reason = reason_not_to_try(actions, bool(self.window))
        if reason:
            raise ValueError(reason)
        with self.lock:
            if self.window:
                self.window.hide()
                time.sleep(HIDE_SECONDS)
            try:
                editor.host_call('run-actions', {'actions': actions}, HOST_SECONDS, 'The key is still busy.')
                if self.window:
                    time.sleep(SETTLE_SECONDS)
            finally:
                if self.window:
                    self.window.show()
        return {'message': 'Done.'}


def pick_to_open(editor, data):
    """Ask for a file. A program or shortcut comes back with its name and icon, any other file as its path."""
    result = editor.pick_file({'kind': 'file'})
    path = result.get('path', '')
    return editor.program_details(path, allowed_only=False) if path.lower().endswith(('.exe', '.lnk')) else result


def run(editor, make_server, root):
    """Show the Workbench until its window closes. The editor's lock and record are left alone, so both can be open;
    two that save at once are settled by the revision check in Editor.save."""
    lock = InstanceLock(root / 'host/bench.local.lock')
    if not lock.acquire():
        return load('dialogs').tell('The Workbench is already open. Look for its window on the taskbar.')
    server = make_server(editor)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()

    def address():
        return server.launch_url().replace('/#', '/bench/#')

    def opened(window):
        editor.key_tester.window = window

    try:
        if not load('editor_window').open_page_window(address(), opened, SIZE, root):
            editor.key_tester.window = None
            print('The Workbench opens in a browser tab here. Press Ctrl+C to end it.', flush=True)
            lock.release()  # nobody sees a tab close: the next start must not wait for this one
            webbrowser.open(address())
            thread.join()
    except KeyboardInterrupt:
        pass
    finally:
        if thread.is_alive():
            server.shutdown()
        server.server_close()
        lock.release()
