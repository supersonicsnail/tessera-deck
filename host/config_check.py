"""Validation of profiles.json: every malformed configuration surfaces as ValueError before the engine uses it."""
import json
import math
import os
import re

from platform_support import load

from ambient import check_ambient
import calendar_feed
from config_store import CONFIG_VERSION, version_of
import key_grid
from live_state import NAME as LIVE_NAME, check_counter, check_timer
import widgets
from program_name import SUFFIX
from pc_state import FLAG_SOURCES, check_audio, check_media
from plugins import PLUGIN_ID, check_plugin_config
from script_files import BATCH_SUFFIXES, SCRIPT_SUFFIXES, SCRIPT_VARIABLE, script_text
from substitution import check_web_url
from input_common import MOUSE_OPERATIONS, WINDOW_OPERATIONS, split_hotkey

ACTION_FIELDS = {'hotkey': 'keys', 'text': 'text', 'open': 'target', 'shell': 'command', 'script': 'path',
                 'http': 'url', 'delay': None, 'page': 'page', 'profile': 'profile',
                 'press': 'id', 'set': 'variable', 'audio': 'target', 'counter': 'name', 'timer': 'name', 'plugin': 'plugin', 'mouse': 'op', 'screen': 'show',
                 'folder': 'page', 'back': None, 'home': None, 'state': 'button', 'profile_lock': None,
                 'clipboard': 'text', 'window': 'op', 'toggle': 'variable', 'panel_lock': None,
                 'homeassistant': 'action', 'media': 'op', 'remote_media': 'op', 'button': 'name'}
# A Home Assistant step comes from a profile file saved by the Wi-Fi beta, whose panel sends it. This version keeps it
# in the file and skips it when the key runs. Like the beta, it allows one only in a key's own press, hold and double
# lists. The beta's limits for one page (24 steps, 4,096 bytes) are not checked here.
BETA_STEP = 'homeassistant'
KEY_LISTS = ('actions', 'hold_actions', 'double_actions')  # press, long press, double press
HTTP_METHODS = ('GET', 'POST', 'PUT', 'PATCH', 'DELETE')
VARIABLE_NAME = re.compile(r'[A-Za-z0-9_.-]{1,64}')
LUCIDE_ICON = re.compile(r'lc:[0-9a-f]{4}')
COLOR_PATTERN = re.compile(r'#[0-9a-fA-F]{6}')
TIME_PATTERN = re.compile(r'(?:[01]\d|2[0-3]):[0-5]\d')
WEEKDAYS = ('mon', 'tue', 'wed', 'thu', 'fri', 'sat', 'sun')  # Monday first, like date.weekday()
TRIGGER_KINDS = ('startup', 'interval', 'daily', 'file', 'variable')


def _whole(value, low, high):
    return type(value) is int and low <= value <= high


def _check_press(action, pages, profiles):
    # The key list that holds the action checks the number against its own grid (_check_targets).
    if not _whole(action['id'], 1, key_grid.MAX_KEYS):
        raise ValueError(f'press: id must be 1..{key_grid.MAX_KEYS}')


def _check_hotkey(action, pages, profiles):
    split_hotkey(action['keys'])


def _check_open(action, pages, profiles):
    if (type(action.get('reuse', False)) is not bool or not isinstance(action.get('process', ''), str)
            or len(action.get('process', '')) > 260):
        raise ValueError('Invalid program setting')


def _check_page(action, pages, profiles):
    if action['page'] not in pages:
        raise ValueError(f'Unknown page: {action["page"]}')


def _check_profile_action(action, pages, profiles):
    if action['profile'] not in profiles:
        raise ValueError(f'Unknown profile: {action["profile"]}')
    page = action.get('page')
    if 'page' in action and not (isinstance(page, str) and page in profiles[action['profile']]['pages']):
        raise ValueError(f'Profile {action["profile"]} has no page {page!r}')


def _check_text(action, pages, profiles):
    if not _whole(action.get('delay_ms', 0), 0, 500):
        raise ValueError('text: delay_ms must be a whole number from 0 to 500')


def _check_mouse(action, pages, profiles):
    if action['op'] not in MOUSE_OPERATIONS:
        raise ValueError(f'mouse: op must be one of {", ".join(MOUSE_OPERATIONS)}')
    for key, low, high in (('x', -20000, 20000), ('y', -20000, 20000), ('amount', -50, 50)):
        if key in action and not _whole(action[key], low, high):
            raise ValueError(f'mouse: {key} must be a whole number from {low} to {high}')
    # A monitor left of or above the main one has negative positions, and send_mouse maps over the whole desktop.
    if action['op'] == 'moveto' and ('x' not in action or 'y' not in action):
        raise ValueError('mouse: moveto needs x and y screen positions')


def _check_plugin(action, pages, profiles):
    args = action.get('args', {})
    if (not PLUGIN_ID.fullmatch(action['plugin']) or not isinstance(action.get('command'), str)
            or not VARIABLE_NAME.fullmatch(action['command']) or not isinstance(args, dict)
            or len(json.dumps(args)) > 1024):
        raise ValueError('plugin: needs a plugin id, a command name and small arguments')


def _check_clipboard(action, pages, profiles):
    if type(action.get('paste', False)) is not bool:
        raise ValueError('clipboard: paste must be true or false')


def _check_grabbed_button(action, pages, profiles):
    process, names = action.get('process'), action.get('names', [])
    if not isinstance(process, str) or not process.strip() or len(process) > 260:
        raise ValueError('button: needs the program the button is in')
    texts = [action['name'], *(action.get(field, '') for field in ('control', 'automation_id', 'window'))]
    if not action['name'].strip() or any(not isinstance(text, str) or len(text) > 200 for text in texts):
        raise ValueError('button: name, control, automation_id and window must be text of at most 200 characters')
    if (not isinstance(names, list) or len(names) > 8
            or any(not isinstance(name, str) or not name or len(name) > 200 for name in names)):
        raise ValueError('button: names must be a list of at most 8 names')


def _check_window(action, pages, profiles):
    process = action.get('process', '')
    if action['op'] not in WINDOW_OPERATIONS:
        raise ValueError(f'window: op must be one of {", ".join(WINDOW_OPERATIONS)}')
    if not isinstance(process, str) or len(process) > 260:
        raise ValueError('window: process must be a program name like ' + load('labels').PROGRAM_EXAMPLE)
    if action['op'] == 'focus' and not process.strip():
        raise ValueError('window: focus needs a process name')


def _check_toggle(action, pages, profiles):
    # Flips a variable between two values; a toggle key's own states (states + 'state' actions) cover alternating lists.
    values = action.get('values', ['on', 'off'])
    if not VARIABLE_NAME.fullmatch(action['variable']):
        raise ValueError('toggle: variable must be 1-64 letters, digits, _ . or -')
    if (not isinstance(values, list) or len(values) != 2 or any(not isinstance(v, str) or len(v) > 64 for v in values)
            or values[0] == values[1]):
        raise ValueError('toggle: values must be two different texts')


def _check_set(action, pages, profiles):
    # $(var:NAME) and the control API only read names like this, so any other name could never be read back.
    value = action.get('value', '')
    if not VARIABLE_NAME.fullmatch(action['variable']):
        raise ValueError('set: variable must be 1-64 letters, digits, _ . or -')
    if not isinstance(value, (str, int, float)) or isinstance(value, bool) or len(str(value)) > 1000:
        raise ValueError('set: value must be text of at most 1000 characters')


SCREEN_CHOICES = ('clock', 'keys', 'toggle')


def _check_screen(action, pages, profiles):
    if action['show'] not in SCREEN_CHOICES:
        raise ValueError(f'screen: show must be one of {", ".join(SCREEN_CHOICES)}')


PANEL_LOCK_MODES = ('toggle', 'on', 'off')


def _check_panel_lock(action, pages, profiles):
    if action.get('mode', 'toggle') not in PANEL_LOCK_MODES:
        raise ValueError(f'panel_lock: mode must be one of {", ".join(PANEL_LOCK_MODES)}')


def _check_timer_action(action, pages, profiles):
    check_timer(action)
    _check_actions(action.get('actions', []), pages, profiles)


def _check_remote_media(action, pages, profiles):
    import remote_devices
    if action['op'] not in remote_devices.OPS:
        raise ValueError(f'remote_media: op must be one of {", ".join(remote_devices.OPS)}')
    remote_devices.check_device(action.get('device', 'first'))
    if not _whole(action.get('step', remote_devices.DEFAULT_STEP), 1, 50):
        raise ValueError('remote_media: step must be a whole number from 1 to 50')


def _check_delay(action, pages, profiles):
    if not _whole(action.get('ms', 100), 0, 60000):
        raise ValueError('delay must be 0..60000 ms')


def _check_timeout(action):
    timeout = action.get('timeout', 5)
    if type(timeout) not in (int, float) or not 0 < timeout <= 300:
        raise ValueError('timeout must be between 0 and 300 seconds')


def _check_script(action, pages, profiles):
    """The editor's rules (valueProblem in core.js). Nothing here reads this PC's variables: a %NAME% that is not
    set fails when the key runs, not the whole configuration when the host loads it."""
    _check_timeout(action)
    path = script_text(action['path'])
    if not path or len(action['path']) > 1024 or '\0' in path or not path.lower().endswith(SCRIPT_SUFFIXES):
        raise ValueError(f'script: path must be a file ending in {", ".join(SCRIPT_SUFFIXES)}')
    if not os.path.isabs(path) and not SCRIPT_VARIABLE.match(path):
        raise ValueError('script: use the full path of the script file')
    lead = SCRIPT_VARIABLE.match(path)  # a leading %NAME% is fine: it is replaced before cmd sees the path
    if path.lower().endswith(BATCH_SUFFIXES) and '%' in path[lead.end() if lead else 0:]:
        raise ValueError('script: the path of a .bat or .cmd file cannot contain a % sign')


def _check_http_action(action, pages, profiles):
    _check_timeout(action)
    _check_http(action)


def _check_state_action(action):
    if not _whole(action['button'], 1, key_grid.MAX_KEYS):
        raise ValueError(f'state: button must be 1..{key_grid.MAX_KEYS}')
    value = action.get('state', 'next')
    if value != 'next' and not _whole(value, 0, 7):
        raise ValueError("state: state must be 'next' or 0..7")


def _check_http(action):
    headers = action.get('headers', {})
    if (action.get('method', 'GET') not in HTTP_METHODS
            or not isinstance(headers, dict)
            or any(not isinstance(key, str) or not isinstance(value, str)
                   for key, value in headers.items())
            or not isinstance(action.get('body', ''), str)):
        raise ValueError('Invalid HTTP setup')
    url = action['url']
    if not url.startswith('$('):  # an address built from a variable is checked again when it runs
        check_web_url(url)


def _alone(check):
    """A check that needs only the action, not the pages and profiles around it."""
    return lambda action, pages, profiles: check(action)


ACTION_CHECKS = {'press': _check_press, 'state': _alone(_check_state_action), 'hotkey': _check_hotkey, 'open': _check_open,
                 'page': _check_page, 'folder': _check_page, 'profile': _check_profile_action, 'text': _check_text,
                 'mouse': _check_mouse, 'screen': _check_screen, 'plugin': _check_plugin, 'counter': _alone(check_counter),
                 'timer': _check_timer_action, 'audio': _alone(check_audio), 'media': _alone(check_media), 'remote_media': _check_remote_media,
                 'delay': _check_delay,
                 'shell': _alone(_check_timeout), 'script': _check_script, 'http': _check_http_action, 'clipboard': _check_clipboard,
                 'window': _check_window, 'toggle': _check_toggle, 'set': _check_set, 'panel_lock': _check_panel_lock,
                 'button': _check_grabbed_button}


def _check_action(action, pages, profiles):
    if not isinstance(action, dict) or action.get('type') not in ACTION_FIELDS:
        raise ValueError('Unknown action')
    kind = action['type']
    field = ACTION_FIELDS[kind]
    if field and field not in action:
        raise ValueError(f'{kind} is missing {field}')
    if field and kind not in ('press', 'state') and not isinstance(action[field], str):
        raise ValueError(f'{kind}: {field} must be text')
    check = ACTION_CHECKS.get(kind)
    if check:
        check(action, pages, profiles)


def _check_actions(actions, pages, profiles, key_lists=False):
    """key_lists: a key's own press, hold or double list, the only place for a Home Assistant step."""
    if not isinstance(actions, list):
        raise ValueError('actions must be a list')
    for action in actions:
        _check_action(action, pages, profiles)
        if action['type'] == BETA_STEP and not key_lists:
            raise ValueError("Home Assistant steps can only be in a key's pressed, held or double-press actions")


def _check_color(value, message):
    if not isinstance(value, str) or not COLOR_PATTERN.fullmatch(value):
        raise ValueError(message)


def _check_colors(owner, what):
    for key in ('bg', 'text_color', 'border'):
        if key in owner:
            _check_color(owner[key], f'Invalid {what} {key.replace("_", " ")}')


def _check_status(status):
    if not isinstance(status, dict) or not isinstance(status.get('var'), str) or not VARIABLE_NAME.fullmatch(status['var']):
        raise ValueError('status needs a variable name')
    colors = status.get('colors', {})
    if not isinstance(colors, dict) or any(not isinstance(value, str) or not COLOR_PATTERN.fullmatch(value)
                                           for value in colors.values()):
        raise ValueError('status.colors must map values to #RRGGBB colors')


GAUGE_MIN_MAX = 1e-6
GAUGE_FORMATS = ('int', 'ghz', 'gb', 'rate', 'uptime', 'live', 'clock')


def _check_gauge(gauge):
    if not isinstance(gauge, dict) or not isinstance(gauge.get('key'), str) or not gauge['key']:
        raise ValueError('gauge needs a sensor key')
    for name in ('max', 'warn', 'critical'):
        value = gauge.get(name)
        # JSON allows NaN and Infinity, and a max near 0 divides by zero in the log scale: either one would make
        # every push of the page fail in gauge_state.
        if name in gauge and (type(value) not in (int, float) or not math.isfinite(value)
                              or (name == 'max' and value < GAUGE_MIN_MAX)):
            raise ValueError(f'gauge.{name} must be a number' + (f' of at least {GAUGE_MIN_MAX}' if name == 'max' else ''))
    if gauge.get('fmt', 'int') not in GAUGE_FORMATS or gauge.get('scale', 'linear') not in ('linear', 'log'):
        raise ValueError('Invalid gauge format or scale')
    if not isinstance(gauge.get('unit', ''), str) or len(gauge.get('unit', '')) > 3:
        raise ValueError('gauge.unit must be at most 3 characters')
    if 'percent_key' in gauge and not isinstance(gauge['percent_key'], str):
        raise ValueError('gauge.percent_key must be text')
    if 'badge' in gauge and not (isinstance(gauge['badge'], str) and LUCIDE_ICON.fullmatch(gauge['badge'])):
        raise ValueError('gauge.badge must be a Lucide icon like lc:e186')


LIVE_KINDS = re.compile(r'media|remote_media|timer:[A-Za-z0-9_.-]{1,64}|' + '|'.join([*widgets.WIDGETS, *widgets.OLD_WIDGETS]))


def _check_wide(button):
    """`span` makes a key 2-3 slots wide; `live` fills it with the music that plays or a timer's countdown."""
    span = button.get('span', 1)
    if not _whole(span, 1, 3):
        raise ValueError('span must be 1, 2 or 3')
    live = button.get('live')
    if live is not None and (not isinstance(live, str) or not LIVE_KINDS.fullmatch(live) or span < 2):
        raise ValueError('live must be media, remote_media, timer:NAME or a widget (' + ', '.join(widgets.WIDGETS) + '), on a key that is at least 2 slots wide')


def _check_button(button, pages, profiles):
    # A key with hidden text is icon only and may go without a name.
    icon_only = isinstance(button.get('title'), dict) and button['title'].get('position') == 'hidden'
    if not isinstance(button.get('label'), str) or not (button['label'].strip() or icon_only):
        raise ValueError('The button needs a name')
    if not isinstance(button.get('icon', 'ok'), str) or len(button.get('icon', 'ok')) > 100:
        raise ValueError('Invalid button icon')
    _check_color(button.get('color', '#35D07F'), 'Invalid button color')
    _check_colors(button, 'button')
    if 'gauge' in button:
        _check_gauge(button['gauge'])
    _check_wide(button)
    if 'status' in button:
        _check_status(button['status'])
    for key in KEY_LISTS:
        _check_actions(button.get(key, []), pages, profiles, key_lists=True)
    if type(button.get('confirm', False)) is not bool:
        raise ValueError('confirm must be true or false')
    if button.get('confirm') and (button.get('hold_actions') or button.get('double_actions')):
        raise ValueError('A key that needs a hold to confirm cannot also have a long-press or double-press action')
    states = button.get('states', [])
    if not isinstance(states, list) or len(states) > 8 or (states and len(states) < 2):
        raise ValueError('A toggle button needs 2-8 states')
    for state in states:
        if not isinstance(state, dict):
            raise ValueError('Invalid button state')
        if not isinstance(state.get('label', ''), str) or not isinstance(state.get('icon', 'ok'), str):
            raise ValueError('Invalid state label or icon')
        _check_actions(state.get('actions', []), pages, profiles)
        _check_color(state.get('color', '#35D07F'), 'Invalid state color')
        _check_colors(state, 'state')
    bind = button.get('bind')
    timer_bind = isinstance(bind, str) and bind.startswith('timer-running:') and LIVE_NAME.fullmatch(bind[14:])
    if 'bind' in button and ((bind not in FLAG_SOURCES and not timer_bind) or len(states) < 2):
        raise ValueError(f'bind must be one of {", ".join(FLAG_SOURCES)} or timer-running:NAME, and needs two states')
    title = button.get('title', {})
    if (not isinstance(title, dict) or title.get('size', 16) not in (16, 20, 24, 28)
            or title.get('position', 'bottom') not in ('top', 'middle', 'bottom', 'hidden')):
        raise ValueError('Invalid text setting')


def _check_button_list(name, buttons, pages, profiles, grid=key_grid.DEFAULT):
    """The keys of one page or of the pinned list; their ids are slots of `grid`, the grid the list was made on."""
    if not isinstance(buttons, list) or not 0 <= len(buttons) <= grid.keys:
        raise ValueError(f'{name}: use 0..{grid.keys} buttons')
    ids = set()
    for button in buttons:
        if not isinstance(button, dict):
            raise ValueError('Each button must be an object')
        bid = button.get('id')
        if not _whole(bid, 1, grid.keys) or bid in ids:
            raise ValueError(f'{name}: invalid or duplicate id')
        ids.add(bid)
        try:
            _check_button(button, pages, profiles)
            _check_targets(button, grid)
        except ValueError as exc:
            raise ValueError(f'{name}, key {bid}: {exc}') from exc
    _check_spans(name, buttons, grid)


def _check_targets(button, grid):
    """A press or state step names a key by its slot in the grid of the list that holds this key (docs/GRID.md)."""
    lists = [button.get(key, []) for key in KEY_LISTS]
    lists += [state.get('actions', []) for state in button.get('states', [])]
    for action in (action for actions in lists for action in actions):
        number = action.get('id') if action.get('type') == 'press' else action.get('button') if action.get('type') == 'state' else None
        if number is not None and number > grid.keys:
            raise ValueError(f'{action["type"]}: key {number} is outside this page\'s {grid} grid')


def _check_spans(name, buttons, grid=key_grid.DEFAULT):
    ids = {button['id'] for button in buttons}
    for button in buttons:
        span, bid = button.get('span', 1), button['id']
        if span > 1 and (not key_grid.span_fits(bid, span, grid) or any(bid + extra in ids for extra in range(1, span))):
            raise ValueError(f'{name}: a key {span} slots wide at slot {bid} needs free slots to its right on the same row')


def _check_grids(profile, pages):
    """The grid stamps of a profile: "grids" names a grid per page, "pinned_grid" the pinned keys' grid."""
    grids = profile.get('grids', {})
    if not isinstance(grids, dict) or any(page not in pages for page in grids):
        raise ValueError('grids must name a grid for pages of this profile')
    for page, value in list(grids.items()) + ([('Pinned buttons', profile['pinned_grid'])] if 'pinned_grid' in profile else []):
        try:
            key_grid.parse_grid(value)
        except ValueError as exc:
            raise ValueError(f'{page}: {exc}') from exc


def _check_profile(name, profile, profiles):
    pages = profile.get('pages') if isinstance(profile, dict) else None
    if not isinstance(pages, dict) or not pages:
        raise ValueError(f'{name} has no pages')
    patterns = profile.get('match', [])
    if not isinstance(patterns, list) or any(not isinstance(p, str) or not p.strip() for p in patterns):
        raise ValueError('match must be a list of program names')
    if any(not isinstance(page, str) or not page.strip() or len(page) > 100 for page in pages):
        raise ValueError('Page names must be 1-100 characters')
    _check_grids(profile, pages)
    pinned, pinned_grid = profile.get('pinned', []), key_grid.grid_of_pinned(profile)
    for page_name, buttons in pages.items():
        _check_button_list(page_name, buttons, pages, profiles, key_grid.grid_of_page(profile, page_name))
    _check_button_list('Pinned buttons', pinned, pages, profiles, pinned_grid)
    for page_name, buttons in pages.items() if pinned else ():  # the panel shows both lists together, pinned keys win
        grid = key_grid.grid_of_page(profile, page_name)
        if grid != pinned_grid:
            continue  # made on different grids: the panel places them by the rules of docs/GRID.md, which never overlap
        merged = {button['id']: button for button in buttons} | {button['id']: button for button in pinned}
        _check_spans(f'{page_name} with the pinned buttons', list(merged.values()), grid)


def _check_trigger(trigger, pages, profiles):
    spec = trigger.get('when', {}) if isinstance(trigger, dict) else None
    if not isinstance(spec, dict):
        raise ValueError('Invalid trigger')
    kind = spec.get('type')
    if kind not in TRIGGER_KINDS:
        raise ValueError('Unknown trigger')
    if kind == 'interval' and (type(spec.get('seconds')) is not int or spec['seconds'] < 1):
        raise ValueError('interval needs seconds > 0')
    at = spec.get('at', '')
    if kind == 'daily' and not (isinstance(at, str) and TIME_PATTERN.fullmatch(at)):
        raise ValueError('daily needs at as HH:MM')
    if 'days' in spec:
        days = spec['days']
        if (kind != 'daily' or not isinstance(days, list) or not days or len(set(map(str, days))) != len(days)
                or any(day not in WEEKDAYS for day in days)):
            raise ValueError('days must list each weekday once (mon, tue, wed, thu, fri, sat, sun) and only on a daily trigger')
    target = spec.get('path' if kind == 'file' else 'name')
    if kind in ('file', 'variable') and (not isinstance(target, str) or not target.strip() or chr(0) in target):
        raise ValueError('Trigger is missing a path or variable name')
    if kind == 'variable' and 'value' in spec and (not isinstance(spec['value'], str) or chr(0) in spec['value']):
        raise ValueError('A variable trigger value must be text')
    _check_actions(trigger.get('actions', []), pages, profiles)


def _check_night(night):
    if (not isinstance(night, dict) or set(night) != {'from', 'to', 'brightness'}
            or not all(isinstance(night[key], str) and TIME_PATTERN.fullmatch(night[key]) for key in ('from', 'to'))
            or not _whole(night['brightness'], 1, 100)):
        raise ValueError('display.night needs from and to as HH:MM and a brightness from 1 to 100')


def in_quiet_hours(night, minute_of_day):
    """Whether the minute (0-1439) falls inside the night window, which may run past midnight."""
    if not night:
        return False
    start, end = (int(night[key][:2]) * 60 + int(night[key][3:]) for key in ('from', 'to'))
    if start == end:
        return False
    return start <= minute_of_day < end if start < end else minute_of_day >= start or minute_of_day < end


CLOCK_FORMATS = ('auto', '12h', '24h')  # auto: the time format Windows uses
ROTATION_CHOICES = (90, 270)


def _check_display(display):
    if not isinstance(display, dict):
        raise ValueError('display must be an object')
    limits = {'brightness': (1, 100), 'dim_after': (0, 86400), 'dim_level': (0, 100)}
    for key, value in display.items():
        if key == 'night':
            _check_night(value)
            continue
        if key == 'clock':
            if value not in CLOCK_FORMATS:
                raise ValueError('display.clock must be auto, 12h or 24h')
            continue
        if key == 'rotation':
            if type(value) is not int or value not in ROTATION_CHOICES:
                raise ValueError('display.rotation must be 90 or 270')
            continue
        if key not in limits:
            raise ValueError(f'Unknown display setting: {key}')
        low, high = limits[key]
        if not _whole(value, low, high):
            raise ValueError(f'display.{key} must be a whole number from {low} to {high}')


def _check_panel(panel, pages=(), profiles=None):
    """The `panel` block: which screens, programs and readings the cockpit screens show."""
    import cockpit
    # wifi and homeassistant are the Wi-Fi beta's panel settings, and agents the old agents screen's lanes: kept in the
    # file, not used by this version
    if not isinstance(panel, dict) or set(panel) - {'agents', 'apps', 'mic', 'remote', 'stats', 'screens', 'shortcuts', 'wifi', 'homeassistant'}:
        raise ValueError('panel may only set agents, apps, mic, remote, stats, screens and shortcuts')
    if any(not isinstance(panel.get(key, {}), dict) for key in ('wifi', 'homeassistant')):
        raise ValueError('panel.wifi and panel.homeassistant must be objects')
    screens = panel.get('screens', list(cockpit.DEFAULT_SCREENS))
    known = (*cockpit.SCREENS, *cockpit.OLD_SCREENS)  # an older file still says agents for the T3 screen
    if not isinstance(screens, list) or len(set(screens)) != len(screens) or any(item not in known for item in screens):
        raise ValueError('panel.screens must list keys, t3, mixer, status, todo, discord or spotify once each')
    shortcuts = panel.get('shortcuts', [])
    if not isinstance(shortcuts, list) or len(shortcuts) > cockpit.MAX_SHORTCUTS:
        raise ValueError(f'panel.shortcuts holds at most {cockpit.MAX_SHORTCUTS} shortcuts')
    for shortcut in shortcuts:
        if isinstance(shortcut, dict) and shortcut.get('type') == 'actions':
            # a shortcut that runs steps, like a key, instead of opening a page
            if (set(shortcut) - {'type', 'actions', 'label', 'icon'} or not isinstance(shortcut.get('label', ''), str)
                    or len(shortcut.get('label', '')) > 40 or not LUCIDE_ICON.fullmatch(shortcut.get('icon', 'lc:e0ff'))
                    or not isinstance(shortcut.get('actions'), list) or not shortcut['actions']):
                raise ValueError('an action shortcut needs its steps, an icon like lc:e0ff and a name of at most 40 characters')
            _check_actions(shortcut['actions'], pages, profiles or {})
        elif (not isinstance(shortcut, dict) or set(shortcut) - {'profile', 'page', 'icon', 'type'} or shortcut.get('type', 'page') != 'page'
                or any(not isinstance(shortcut.get(key), str) or not 0 < len(shortcut[key]) <= 100 for key in ('profile', 'page'))
                or not LUCIDE_ICON.fullmatch(shortcut.get('icon', 'lc:e0ff'))):
            raise ValueError('a shortcut needs a profile, a page and an icon like lc:e0ff')
    if not isinstance(panel.get('agents', []), list):
        raise ValueError('panel.agents must be a list')
    apps = panel.get('apps', [])
    if (not isinstance(apps, list) or len(apps) > cockpit.MAX_APPS
            or any(not isinstance(item, str) or not re.fullmatch(rf'[A-Za-z0-9_.-]{{1,35}}{SUFFIX}', item) for item in apps)):
        raise ValueError(f'panel.apps must list at most {cockpit.MAX_APPS} program names' + load('labels').PROGRAM_LIST_NOTE)
    if type(panel.get('mic', True)) is not bool:
        raise ValueError('panel.mic must be true or false')
    if 'remote' in panel:
        import remote_devices
        remote_devices.check_setting(panel['remote'])
    stats = panel.get('stats', [])
    if not isinstance(stats, list) or any(item not in cockpit.STAT_IDS for item in stats):
        raise ValueError('panel.stats must list readings the panel knows')
    if len(set(stats)) > cockpit.MAX_STATS:
        raise ValueError(f'panel.stats holds at most {cockpit.MAX_STATS} readings: the panel shows no more than that')


def _validate_config(config):
    profiles = config.get('profiles') if isinstance(config, dict) else None
    if isinstance(config, dict) and version_of(config) > CONFIG_VERSION:
        raise ValueError('This configuration was saved by a newer Tessera; update Tessera to use it')
    if not isinstance(profiles, dict) or not profiles:
        raise ValueError('The configuration needs at least one profile')
    if config.get('default_profile', next(iter(profiles))) not in profiles:
        raise ValueError('Unknown default profile')
    if any(not isinstance(name, str) or not name.strip() or len(name) > 100 for name in profiles):
        raise ValueError('Profile names must be 1-100 characters')
    for name, profile in profiles.items():
        _check_profile(name, profile, profiles)
    if type(config.get('auto_profiles', True)) is not bool:
        raise ValueError('auto_profiles must be on or off')
    if type(config.get('notifications', True)) is not bool:
        raise ValueError('notifications must be on or off')
    _check_display(config.get('display', {}))
    if 'ambient' in config:
        check_ambient(config['ambient'])
    if 'calendar' in config:
        calendar_feed.check_settings(config['calendar'])
    theme = config.get('theme', {})
    if not isinstance(theme, dict) or set(theme) - {'bg', 'text_color', 'border'}:
        raise ValueError('theme may only set bg, text_color and border')
    _check_colors(theme, 'theme')
    # Rail steps and triggers run in the active profile, so any profile's page is a valid target.
    all_pages = {page for profile in profiles.values() for page in profile['pages']}
    if 'panel' in config:
        _check_panel(config['panel'], all_pages, profiles)
    if 'plugins' in config:
        check_plugin_config(config['plugins'])
    triggers = config.get('triggers', [])
    if not isinstance(triggers, list):
        raise ValueError('triggers must be a list')
    for trigger in triggers:
        _check_trigger(trigger, all_pages, profiles)
    return config


def validate_config(config):
    """Validate a config; every malformed input surfaces as ValueError."""
    try:
        return _validate_config(config)
    except (TypeError, AttributeError, KeyError, RecursionError) as exc:
        raise ValueError(f'Invalid configuration: {exc}') from exc
