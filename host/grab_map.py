"""Turning what is on the Windows desktop into keys: the part that needs no Windows, so it is tested everywhere."""
from __future__ import annotations

import ntpath
import re

MAX_THINGS = 150
MAX_NAME = 200
WINDOW_BUTTONS = {'minimise', 'minimize', 'maximise', 'maximize', 'restore', 'restore down', 'close', 'system'}
KINDS = {'Slider': 'slider', 'TabItem': 'tab', 'Hyperlink': 'link', 'CheckBox': 'toggle', 'RadioButton': 'toggle'}
MEDIA = (('medianext', 'Next track', 'lc:e160', r'next( track| song)?|skip forward'),
         ('mediaprev', 'Previous track', 'lc:e15f', r'(previous|prev)( track| song)?|skip back'),
         ('playpause', 'Play / pause', 'lc:e13c', r'play|pause|play ?/ ?pause'))
MEDIA_PROGRAMS = ('spotify', 'vlc', 'wmplayer', 'itunes', 'applemusic', 'foobar2000', 'tidal', 'deezer', 'media player')
LOOKS = ((r'\b(un)?mute|microphone|\bmic\b', 'lc:e118', '#E57373'), (r'deafen|headphone', 'lc:e0f1', '#E57373'),
         (r'hang up|disconnect|leave call|end call', 'lc:e138', '#E57373'), (r'camera|video', 'lc:e064', '#64B5F6'),
         (r'settings|options|preferences', 'lc:e154', '#90A4AE'), (r'search|find', 'lc:e151', '#64B5F6'),
         (r'\bhome\b', 'lc:e0f5', '#64B5F6'), (r'delete|remove|\bbin\b', 'lc:e18e', '#E57373'),
         (r'\bsave\b', 'lc:e14d', '#81C784'), (r'\bsend\b', 'lc:e152', '#81C784'), (r'\bcopy\b', 'lc:e09e', '#64B5F6'),
         (r'download', 'lc:e0b2', '#81C784'), (r'refresh|reload', 'lc:e145', '#64B5F6'), (r'shuffle', 'lc:e15e', '#81C784'),
         (r'repeat|loop', 'lc:e146', '#81C784'), (r'\bback\b', 'lc:e048', '#90A4AE'), (r'forward', 'lc:e049', '#90A4AE'),
         (r'print', 'lc:e141', '#90A4AE'), (r'like|favou?rite|heart', 'lc:e0f2', '#F06292'),
         (r'notification|bell', 'lc:e059', '#FFD54F'), (r'\b(new|add|create)\b', 'lc:e13d', '#81C784'))
KIND_LOOKS = {'tab': ('lc:e435', '#9575CD'), 'link': ('lc:e102', '#64B5F6'), 'toggle': ('lc:e18b', '#4DB6AC'),
              'program': ('lc:e426', '#64B5F6'), 'file': ('lc:e0c0', '#FFD54F'), 'button': ('lc:e120', '#64B5F6')}
SHELL_PLACES = {'recycle bin': 'shell:RecycleBinFolder', 'this pc': 'shell:MyComputerFolder'}
PAIRS = (('Mute', 'Unmute'), ('Deafen', 'Undeafen'), ('Play', 'Pause'))


def label(text: str) -> str:
    """At most 24 bytes, which is what fits on a key, and never half a letter."""
    return text.strip().encode()[:24].decode(errors='ignore').strip()


def look(name: str, kind: str) -> tuple[str, str]:
    for pattern, icon, color in LOOKS:
        if kind not in ('file', 'program') and re.search(pattern, name, re.I):
            return icon, color
    return KIND_LOOKS.get(kind, KIND_LOOKS['button'])


def make_key(name, icon, color, action):
    return {'label': label(name), 'icon': icon, 'color': color, 'actions': [action]}


def contains(rect, x, y) -> bool:
    left, top, right, bottom = rect
    return left <= x < right and top <= y < bottom


def in_sight(rect, above, screen) -> bool:
    """Big enough to click, on the screen, and its middle not under a window above."""
    left, top, right, bottom = rect
    x, y = (left + right) / 2, (top + bottom) / 2
    return (right - left >= 8 and bottom - top >= 8 and contains((0, 0, *screen), x, y)
            and not any(contains(window, x, y) for window in above))


def button_action(element) -> dict:
    action = {'type': 'button', 'process': element['process'], 'name': element['name'],
              'control': element['control'], 'automation_id': element.get('automation_id', '')[:MAX_NAME],
              'window': element.get('window', '')[:MAX_NAME]}
    for pair in PAIRS:  # the button changes its name when pressed
        if element['name'] in pair:
            action['names'] = list(pair)
    return action


def _taskbar(element):
    """(kind, KEY) for a taskbar item with a sturdier action than pressing it, else None."""
    name, app_id = element['name'], element.get('automation_id', '')
    if app_id.lower().startswith('appid:'):
        app_id = app_id[6:].strip()
        title = re.sub(r'( - \d+ running windows?.*| pinned)$', '', name, flags=re.I)
        plain = re.sub(r'\W', '', title).lower()
        process = ntpath.basename(app_id) if app_id.lower().endswith('.exe') else next(
            (running for running in element.get('running', ())
             if len(running) > 6 and re.sub(r'\W', '', running[:-4]).lower() in plain), '')
        action = {'type': 'open', 'target': 'shell:AppsFolder\\' + app_id, 'process': process, 'reuse': bool(process)}
        return 'program', make_key(title, *KIND_LOOKS['program'], action)
    if re.search(r'\bvolume\b|\bspeakers?\b', name, re.I):
        return 'button', make_key('Mute sound', 'lc:e1ac', '#B388FF', {'type': 'audio', 'target': 'speaker', 'op': 'toggle'})
    return None


def to_key(element):
    """(kind, KEY) for one element, or None when a key could do nothing useful with it."""
    name, control = element['name'], element['control']
    kind = KINDS.get(control, 'button')
    if element.get('place') == 'taskbar':
        found = _taskbar(element)
        if found:
            return found
    path = element.get('path') or (SHELL_PLACES.get(name.lower()) if element.get('place') == 'desktop' else None)
    if path:
        icon = 'lc:e0d7' if element.get('folder') else KIND_LOOKS['file'][0]
        return 'file', make_key(name, icon, '#FFD54F', {'type': 'open', 'target': path})
    if any(program in element['process'].lower() for program in MEDIA_PROGRAMS):
        for keys, title, icon, pattern in MEDIA:
            if re.fullmatch(pattern, name, re.I):
                return 'button', make_key(title, icon, '#81C784', {'type': 'hotkey', 'keys': keys})
    if kind == 'slider':  # a key cannot slide; muting the program is the useful press for its volume
        if 'volume' not in name.lower() or not element['process']:
            return None
        return kind, make_key('Mute ' + element['app'], 'lc:e1ac', '#B388FF',
                              {'type': 'audio', 'target': 'app:' + element['process'], 'op': 'toggle'})
    return (kind, make_key(name, *look(name, kind), button_action(element))) if element['process'] else None


def to_things(elements, screen) -> list[dict]:
    """THINGs of the elements, topmost window first. An element's `above` holds the windows drawn over it."""
    things, seen = [], set()
    width, height = screen
    for element in elements:
        name = element['name'] = ' '.join((element.get('name') or '').split())[:MAX_NAME]
        rect = element['rect']
        spot = (name, *(round(side / 6) for side in rect))
        if (not name or name.lower() in WINDOW_BUTTONS or spot in seen
                or not in_sight(rect, element.get('above', ()), screen)):
            continue
        made = to_key(element)
        if made is None:
            continue
        seen.add(spot)
        left, top, right, bottom = max(0, rect[0]), max(0, rect[1]), min(width, rect[2]), min(height, rect[3])
        things.append({'id': f'g{len(things) + 1}', 'name': name, 'app': element['app'], 'kind': made[0],
                       'rect': {'x': left / width, 'y': top / height, 'w': (right - left) / width,
                                'h': (bottom - top) / height}, 'key': made[1], 'note': ''})
        if len(things) >= MAX_THINGS:
            break
    return things


def pick(elements, action):
    """The element the action means: by its id, then by name with the same control type, then by name; else None."""
    names = [action['name'], *action.get('names', [])]
    control, wanted = action.get('control', ''), action.get('automation_id', '')
    typed = [element for element in elements if not control or element['control'] == control]
    if wanted:
        by_id = [element for element in typed if element['automation_id'] == wanted]
        named = [element for element in by_id if element['name'] in names]
        if named or len(by_id) == 1:  # an id shared by several buttons says nothing without the name
            return (named or by_id)[0]
    return next((element for group in (typed, elements) for name in names
                 for element in group if element['name'] == name), None)


def program_title(process: str) -> str:
    name = ntpath.splitext(process)[0]
    return name[:1].upper() + name[1:]
