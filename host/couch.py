"""Short, bounded Couch events. Only the active panel reader owns a mouse hold."""
import time

from platform_windows import input as windows

KEYS = ('esc', 'tab', 'win', 'win+d', 'alt+tab', 'volumeup', 'volumedown', 'volumemute',
        'playpause', 'mediaprev', 'medianext', 'enter', 'backspace', 'left', 'right', 'up', 'down', 'delete')
PUNCTUATION = {' ': 'space', ',': 'comma', '.': 'period', '/': 'slash', ';': 'semicolon'}
MODIFIERS = ('ctrl', 'alt', 'shift')


class CouchInput:
    def __init__(self):
        self.deadline = None

    def release(self):
        if self.deadline is not None:
            try:
                windows.set_drag(False)
            except OSError:
                return  # retry on the next idle tick
            self.deadline = None

    def expire(self):
        if self.deadline is not None and time.monotonic() >= self.deadline:
            self.release()

    def receive(self, daemon, panel, event):
        # Never queue keystrokes across a reconnect or block the reader behind a long macro.
        if (panel is not daemon.panel or not daemon.panel_online or daemon.locked or daemon.panel_locked
                or not daemon.device_info.get('couch') or {'k': 'couch'} not in daemon.rail_items):
            self.release()
            return
        if not daemon.input_lock.acquire(blocking=False):
            self.release()
            return
        try:
            if self.apply(event):
                daemon.last_activity = time.monotonic()
        except OSError:
            self.release()
            daemon.log('Windows refused Couch input')
        finally:
            daemon.input_lock.release()

    def apply(self, event):
        op = event.get('do')
        if op in ('move', 'drag'):
            x, y = event.get('x'), event.get('y')
            if not all(type(n) is int and abs(n) <= 4096 for n in (x, y)):
                return False
            if op == 'drag':
                if self.deadline is None:
                    windows.set_drag(True)
                self.deadline = time.monotonic() + 0.75
            else:
                self.release()
            if x or y:
                windows.send_mouse('move', x, y)
            return True
        self.release()
        value, mod = event.get('v'), event.get('mod', '')
        if mod != '' and mod not in MODIFIERS:
            return False
        if op == 'up':
            return True
        if op in ('left', 'right'):
            windows.send_mouse(op)
        elif op == 'scroll' and type(value) is int and 0 < abs(value) <= 32:
            windows.send_mouse('scroll', amount=value)
        elif op == 'key' and value in KEYS:
            windows.send_hotkey(f'{mod}+{value}' if mod else value)
        elif op == 'char' and type(value) is int and 32 <= value <= 126:
            char = chr(value)
            if mod and (char.isalnum() or char in PUNCTUATION):
                windows.send_hotkey(mod + '+' + PUNCTUATION.get(char, char.lower()))
            elif mod == '':
                windows.send_text(char)
            else:
                return False
        else:
            return False
        return True
