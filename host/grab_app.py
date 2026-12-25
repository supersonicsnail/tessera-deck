"""The server side of "Make keys from Windows": the last picture of the desktop, trying a key and finding dead ones."""
import os
from pathlib import Path, PurePosixPath, PureWindowsPath
import subprocess
import sys
import threading
import time

from platform_support import load
from process_flags import DETACHED, NO_WINDOW

HIDE_SECONDS = .4  # Windows fades a window out; a picture taken sooner still shows it
PROGRAM_ENDINGS = ('.exe', '.lnk', '.bat', '.cmd', '.com')


class Grab:
    def __init__(self):
        self.last = None  # the last scan, picture included; in memory only, because it shows the user's desktop
        self.number = 0
        self.window = None
        self.finish = None  # ends the process; only a --grab start sets it
        self.lock = threading.Lock()

    def out_of_the_way(self, work, after=0):
        """Do `work` while our own window is hidden, so it neither gets into the picture nor catches the key's typing."""
        with self.lock:
            window = self.window
            if window:
                window.hide()
                time.sleep(HIDE_SECONDS)
            try:
                result = work()
                if window and after:
                    time.sleep(after)
                return result
            finally:
                if window:
                    window.show()

    def scan(self):
        try:
            found = self.out_of_the_way(lambda: load('grab').scan())
        except ImportError:
            raise ValueError('Making keys from the desktop only works on Windows.') from None
        self.last, self.number = found, self.number + 1
        return self.read()

    def read(self):
        if self.last is None:
            return {'things': [], 'width': 0, 'height': 0, 'picture': ''}
        return {**{name: self.last[name] for name in ('things', 'width', 'height')}, 'picture': f'/api/image/grab?{self.number}'}

    def close(self):
        if not self.finish:
            raise ValueError('This page can be closed like any other browser tab.')
        threading.Timer(.2, self.finish).start()  # after the page has its answer
        return {'ok': True}


def is_gone(target):
    """Whether an open target names a file or program that is not here. Web links and network folders are not judged."""
    target = target.strip() if isinstance(target, str) else ''
    if not target or '://' in target or target.startswith('\\\\'):
        return False
    path = os.path.expandvars(target)
    whole = PureWindowsPath(path).is_absolute() or PurePosixPath(path).is_absolute()
    if not whole and not path.lower().endswith(PROGRAM_ENDINGS):
        return False
    return not os.path.exists(path) and not load('programs').locate(target)


def problems(config):
    """{'page/id': reason} for the keys of the default profile that open something that is gone."""
    profile, found = config['profiles'][config['default_profile']], {}
    for page, keys in profile['pages'].items():
        for key in [*keys, *profile.get('pinned', [])]:
            for name in ('actions', 'hold_actions', 'double_actions'):
                for action in key.get(name) or []:
                    if action.get('type') == 'open' and is_gone(action.get('target')):
                        program = PureWindowsPath(action['target']).stem
                        found[f'{page}/{key["id"]}'] = f'{program} is not on this PC any more'
    return {'problems': found}


def run_key(editor, data):
    key = data.get('key')
    actions = key.get('actions') if isinstance(key, dict) else None
    if not isinstance(actions, list) or not actions:
        raise ValueError('This key does nothing yet.')
    editor.grab.out_of_the_way(lambda: editor.host_call(
        'run-actions', {'actions': actions}, 35.0, 'The key is still busy.'), after=1)
    return {'message': 'Done.'}


def pick(editor, data):
    result = editor.pick_file({'kind': data.get('kind', 'file')})
    path = result.get('path', '')
    if path.lower().endswith(('.exe', '.lnk')):
        return editor.program_details(path, allowed_only=False)
    return result


def open_editor(root):
    subprocess.Popen([sys.executable, str(Path(root) / 'host/tessera_app.py'), '--editor'], cwd=root,
                     creationflags=NO_WINDOW | DETACHED)
    return {'ok': True}
