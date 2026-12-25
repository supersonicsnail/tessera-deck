"""Dry run of a button: explain in plain words what pressing it would do, without doing any of it."""
from __future__ import annotations

import os
import re
import shutil

from action_runner import script_path
from desktop import locate, script_command
from input_common import split_hotkey
from substitution import ENV_REFERENCE, check_web_url, expand_environment, substitute


MAX_TEXT = 90
URI_SCHEME = re.compile(r'(?i)[a-z][a-z0-9+.-]+:')  # two or more letters, so a drive letter is not a scheme


def _clip(text: str) -> str:
    text = text.replace('\r', ' ').replace('\n', ' ')
    return text if len(text) <= MAX_TEXT else text[:MAX_TEXT - 1] + '…'


def toggled(action: dict, current) -> str:
    """The value a toggle action sets: the second value after the first, else the first (also when unset)."""
    first, second = action.get('values', ['on', 'off'])
    return second if current == first else first


WINDOW_WORDS = {'minimize': 'Minimize', 'maximize': 'Maximize', 'restore': 'Restore', 'close': 'Close',
                'topmost': 'Toggle always on top for', 'next_monitor': 'Move to the next monitor:', 'focus': 'Bring to the front'}
SCREEN_WORDS = {'clock': 'Show the clock screen on the panel', 'keys': 'Show the keys on the panel',
                'toggle': 'Switch the panel between the clock and the keys'}
PLAYER_WORDS = {'playpause': 'Play or pause', 'play': 'Play', 'pause': 'Pause', 'next': 'Skip to the next track',
                'previous': 'Go back to the previous track', 'stop': 'Stop'}


class _Refused(Exception):
    """Pressing the key would fail at this step; the message says why."""


def _hotkey(action, variables):
    try:
        split_hotkey(action['keys'])
    except (ValueError, KeyError) as exc:
        raise _Refused(f'Unknown key combination: {exc}') from exc
    return f'Press {action["keys"]}'


def _text(action, variables):
    slow = f' at {action["delay_ms"]} ms per character' if action.get('delay_ms') else ''
    return f'Type "{_clip(substitute(action["text"], variables))}"{slow}'


def _open(action, variables, locator):
    target = substitute(action['target'], variables)
    if URI_SCHEME.match(target):
        return f'Open {_clip(target)}'
    target = os.path.expandvars(target)
    # os.startfile also finds a bare name (notepad, mmsys.cpl, code) through PATH and App Paths (winword)
    found = target if os.path.exists(target) or shutil.which(target, mode=os.F_OK) else locator(target)
    if found is None and not os.path.splitext(target)[1]:
        found = locator(target + '.exe')
    if found is None:
        raise _Refused(f'Open {_clip(target)}: the program or file was not found on this PC')
    return f'Open {_clip(found)}' + ('' if found == target else ' (found in a different place)')


def _shell(action, variables):
    try:
        command = substitute(action['command'], variables, 'shell')
    except ValueError as exc:
        raise _Refused(str(exc)) from exc
    return f'Run the command: {_clip(command)} (timeout {action.get("timeout", 30)} s)'


def _script(action, variables):
    try:
        path = script_path(action['path'])
    except ValueError as exc:
        raise _Refused(f'Run the script {_clip(action["path"])}: {_clip(str(exc))}') from exc
    try:
        command = script_command(path)
    except ValueError as exc:
        raise _Refused(f'Run the script {_clip(path)}: {exc}') from exc
    program = 'cmd' if isinstance(command, str) else os.path.basename(command[0])
    return f'Run the script {_clip(path)} with {program} (timeout {action.get("timeout", 30)} s)'


def _http(action, variables, environment):
    url = substitute(action['url'], variables, 'url')
    names = sorted({name for part in (url, *action.get('headers', {}).values(), action.get('body', ''))
                    for name in ENV_REFERENCE.findall(part)})
    known = os.environ if environment is None else environment
    missing = [name for name in names if name not in known]
    text = f'Send {action.get("method", "GET")} {_clip(url)}'
    if missing:
        raise _Refused(f'{text}: the environment variable {", ".join(missing)} is not set')
    try:
        check_web_url(expand_environment(url, known))
    except ValueError as exc:
        raise _Refused(f'Request {_clip(url)}: {str(exc).lower()}') from exc
    return text + (f' using {", ".join(names)} from the environment' if names else '')


def _profile(action, variables):
    return f'Switch to profile "{action["profile"]}"' + (f', page "{action["page"]}"' if action.get('page') else '')


def _set(action, variables):
    return f'Set variable {action["variable"]} to "{_clip(substitute(str(action.get("value", "")), variables))}"'


def _button(action, variables):
    return f'Press "{_clip(action["name"])}" in {action["process"].removesuffix(".exe")}'


def _toggle(action, variables):
    name = action['variable']
    return f'Switch variable {name} to "{toggled(action, variables.get("var:" + name))}"'


def _audio(action, variables):
    op, target = action.get('op', 'toggle'), action['target']
    who = target.removeprefix('app:') + ' (its own sound)' if target.startswith('app:') else f'the {target}'
    if op == 'volume':
        return f'Set the volume of {who} to {action.get("value")}%'
    if op in ('up', 'down'):
        return f'Turn the volume of {who} {op} by {action.get("step", 5)}%'
    return f'{op.capitalize()} {who}'


def _remote_media(action, variables):
    op = action['op']
    who = 'the first paired device that is reachable' if action.get('device', 'first') == 'first' else 'a paired device'
    if op in ('volumeup', 'volumedown'):
        return f'Turn the volume of {who} {op[6:]} by {action.get("step", 5)}% (KDE Connect)'
    return f'{PLAYER_WORDS[op]} on {who} (KDE Connect)'


def _mouse(action, variables):
    amount = action.get('amount', 0)
    return {'left': 'Click the left mouse button', 'right': 'Click the right mouse button',
            'middle': 'Click the middle mouse button', 'double': 'Double-click the left mouse button',
            'scroll': f'Scroll {abs(amount)} notch(es) {"up" if amount >= 0 else "down"}',
            'move': f'Move the pointer by {action.get("x", 0)}, {action.get("y", 0)} pixels',
            'moveto': f'Move the pointer to {action.get("x")}, {action.get("y")} on the screen'}[action['op']]


def _counter(action, variables):
    step, value = action.get('step', 1), action.get('value', 0)
    detail = {'inc': f'add {step} to', 'dec': f'subtract {step} from', 'set': f'set to {value}:',
              'reset': f'reset to {value}:'}[action.get('op', 'inc')]
    return f'Counter: {detail} {action["name"]}'


def _timer(action, variables):
    seconds = f' for {action["seconds"]} s' if action.get('seconds') else ''
    notify = f', notify "{_clip(action["notify"])}"' if action.get('notify') else ''
    return f'Timer {action["name"]}: {action.get("op", "toggle")}{seconds}{notify}'


def _clipboard(action, variables):
    paste = ' and paste it' if action.get('paste') else ''
    return f'Copy "{_clip(substitute(action["text"], variables))}" to the clipboard{paste}'


def _window(action, variables):
    process = action.get('process', '')
    who = f'the window of {process}' if process else 'the window in front'
    return f'{WINDOW_WORDS[action["op"]]} {who}'


# The words for each step type; Daemon.act_<type> in tesserad.py runs it. 'open' and 'http' also need what _step has.
WORDS = {
    'hotkey': _hotkey, 'text': _text, 'shell': _shell, 'script': _script, 'profile': _profile, 'set': _set,
    'toggle': _toggle, 'button': _button, 'audio': _audio, 'remote_media': _remote_media, 'mouse': _mouse, 'counter': _counter,
    'timer': _timer, 'clipboard': _clipboard, 'window': _window,
    'delay': lambda action, _: f'Wait {action.get("ms", 100) / 1000:g} s',
    'page': lambda action, _: f'Go to page "{action["page"]}"',
    'folder': lambda action, _: f'Open folder "{action["page"]}"',
    'back': lambda action, _: 'Go back one level',
    'home': lambda action, _: 'Go to the first page of the default profile',
    'press': lambda action, _: f'Press key {action["id"]}',
    'state': lambda action, _: f'Set the state of key {action["button"]} to {action.get("state", "next")}',
    'screen': lambda action, _: SCREEN_WORDS[action['show']],
    'media': lambda action, _: ('Toggle shuffle in the media player' if action['op'] == 'shuffle'
                                else 'Cycle repeat in the media player'),
    'profile_lock': lambda action, _: 'Lock or unlock automatic profile switching',
    'panel_lock': lambda action, _: {'on': 'Lock the panel', 'off': 'Unlock the panel'}.get(
        action.get('mode'), 'Lock or unlock the panel'),
    'plugin': lambda action, _: f'Send the command {action["command"]} to the plugin {action["plugin"]}',
    # kept from the Wi-Fi beta, whose panel runs it; this version skips it
    'homeassistant': lambda action, _: _clip(f'Skip Home Assistant {action.get("action", "")}: '
                                             'it runs only on the beta firmware with Wi-Fi'),
}


def _step(action: dict, variables: dict[str, str], environment, locator) -> tuple[bool, str]:
    kind = action.get('type')
    try:
        if kind == 'open':
            return True, _open(action, variables, locator)
        if kind == 'http':
            return True, _http(action, variables, environment)
        if kind in WORDS:
            return True, WORDS[kind](action, variables)
    except _Refused as refused:
        return False, str(refused)
    return False, f'Unknown action type {kind!r}'


def _plugin_problem(plugin_id, plugins) -> str:
    """Why a step for this plugin would fail, in the words the press itself uses; '' when it can run."""
    known = next((item for item in plugins if isinstance(item, dict) and item.get('id') == plugin_id), None)
    if known is None:
        return f'The plugin {plugin_id} is not installed: put its folder in the plugins folder'
    name = known.get('name') or plugin_id
    if not known.get('enabled'):
        return f'{name} is off: turn it on in More → Plugins'
    # advice first: the panel banner takes 100 characters and a plugin name up to 60, so a long name is what it cuts
    if known.get('state') == 'failed':
        return f'Plugin stopped: turn it off and on in More → Plugins ({name})'
    if known.get('state') == 'waiting':
        return f'Unlock the keyring or type the secret again in the editor ({name})'
    return f'{name} has stopped' if known.get('state') == 'crashed' else ''


def preview(actions: list[dict], variables: dict[str, str], environment=None, locator=locate, plugins=None) -> dict:
    """What `actions` would do, step by step, using the panel's current variable values. `plugins` is the host's
    list of plugins and their states; None when the host is not running and nothing is known."""
    steps, waited = [], 0.0
    for index, action in enumerate(actions, 1):
        try:
            ok, text = _step(action, variables, environment, locator)
            if ok and plugins is not None and action.get('type') == 'plugin':
                problem = _plugin_problem(action.get('plugin'), plugins)
                ok, text = (False, problem) if problem else (ok, text)
        except (ValueError, KeyError, TypeError, AttributeError) as exc:
            ok, text = False, f'Cannot run this step: {exc}'
        if ok and action.get('type') == 'delay':
            waited += action.get('ms', 100) / 1000
        steps.append({'index': index, 'type': action.get('type') if isinstance(action, dict) else None,
                      'ok': ok, 'text': text})
    return {'ok': all(step['ok'] for step in steps), 'steps': steps, 'wait_seconds': round(waited, 3),
            'executed': False}
