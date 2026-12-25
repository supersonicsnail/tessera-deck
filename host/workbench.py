"""The Workbench (host/editor/bench): its own process and window, and trying a key from it."""
from pathlib import Path
import threading
import time
import webbrowser

from host_runtime import InstanceLock
from platform_support import load

SIZE = (1366, 768)
PAGE_FILES = ('.html', '.css', '.js', '.woff2')
MEDIA_KEYS = ('volumemute', 'volumedown', 'volumeup', 'playpause', 'medianext', 'mediaprev', 'mediastop')  # work everywhere
HIDE_SECONDS = .4  # Windows fades a window out, and gives the focus back only then
SETTLE_SECONDS = 1  # a program needs a moment to take what the key typed


def page_file(folder, name):
    """The file of the page with this name, or None. Only files that lie in the folder itself."""
    file = Path(folder) / name
    known = '/' not in name and '\\' not in name and file.suffix in PAGE_FILES
    return file if known and file.is_file() else None


def needs_focus(actions):
    """Whether one of these steps works on the program in front. Pressing another key counts: it may do so too."""
    def works_on_it(step):
        kind = step.get('type')
        if kind == 'hotkey':
            return str(step.get('keys')).lower() not in MEDIA_KEYS
        return kind in ('text', 'window', 'mouse', 'press') or (kind == 'clipboard' and bool(step.get('paste')))
    return any(isinstance(step, dict) and works_on_it(step) for step in actions)


class KeyTester:
    """Runs a key that may not be saved yet. Our window hides meanwhile, or it would catch what the key types.
    Where it can't hide, such a key doesn't run: Ctrl+Z would undo the last change on the page itself."""

    def __init__(self):
        self.window = None  # stays None where we can't hide it: in a browser tab and on Linux
        self.lock = threading.Lock()

    def run(self, editor, data):
        key = data.get('key')
        actions = key.get('actions') if isinstance(key, dict) else None
        if not isinstance(actions, list) or not actions:
            raise ValueError('This key does nothing yet.')
        if not self.window and needs_focus(actions):
            raise ValueError('This key works on the program in front, and that is the Workbench now. Try it on the panel.')
        with self.lock:
            if self.window:
                self.window.hide()
                time.sleep(HIDE_SECONDS)
            try:
                editor.host_call('run-actions', {'actions': actions}, 35.0, 'The key is still busy.')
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
