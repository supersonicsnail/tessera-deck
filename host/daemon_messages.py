"""What the host does with each JSON message the panel sends (docs/PROTOCOL.md, "Panel to host")."""
import time

T3_ACTIONS = ('open', 'close', 'answer', 'reply', 'stop', 'settle', 'snooze', 'settled', 'older', 'newer', 'restore')
KEYS_VIEW, MIXER_VIEW, DISCORD_VIEW = 0, 2, 5  # the numbers of a 'view' message
ID_LENGTH = 80  # an id from the panel is cut to this many characters


def _pick(message, *names):
    return {name: message[name] for name in names if name in message}


def _key_pressed(daemon, panel, message):
    if type(message.get('button')) is int:
        daemon.enqueue(('press', message['button'], message.get('label'), message.get('hold') is True, time.monotonic()))


def _quick(daemon, panel, message):
    action = message.get('do')
    if not daemon.device_info.get('quick'):
        return
    if action == 'reconnect':
        daemon.fail_link(panel)
    elif action in ('read', 'output', 'input'):
        daemon.enqueue(('quick', action))


def _brightness(daemon, panel, message):
    if type(message.get('level')) is int and 1 <= message['level'] <= 100:
        daemon.enqueue(('panel-brightness', message['level']))


def _screen(daemon, panel, message):
    if message.get('by') == 'touch':
        daemon.enqueue(('screen-deck',))


def _fader(daemon, panel, message):
    if isinstance(message.get('id'), str) and type(message.get('level')) is int:
        daemon.enqueue(('fader', message['id'][:ID_LENGTH], max(0, min(100, message['level']))))


def _mute(daemon, panel, message):
    if isinstance(message.get('id'), str):
        daemon.enqueue(('mute', message['id'][:ID_LENGTH]))


def _image(daemon, panel, message):
    if isinstance(message.get('id'), str) and message['id'].startswith('im:'):
        daemon.enqueue(('image-missing', message['id'][:ID_LENGTH]))


def _view(daemon, panel, message):
    view = message.get('v')
    daemon.panel_view = view if type(view) is int else None
    if view != KEYS_VIEW:  # a tap on Keys was never counted, so the clock still comes over the keys
        daemon.last_activity = time.monotonic()
    if view == MIXER_VIEW:
        daemon.mixer_at = 0.0  # read the sound devices now
    elif view == DISCORD_VIEW:
        daemon.discord_at = 0.0  # send the voice state now
    daemon.spotify.view(view)


def _rail(daemon, panel, message):
    if type(message.get('i')) is int:
        daemon.enqueue(('rail', message['i']))


def _nav(daemon, panel, message):
    step = message.get('step', 1)
    if message.get('do') in ('back', 'page', 'profile') and type(step) is int and step in (1, -1):
        daemon.enqueue(('nav', message['do'], step))


def _t3(daemon, panel, message):
    if message.get('do') in T3_ACTIONS and isinstance(message.get('id', ''), str):
        daemon.last_activity = time.monotonic()
        daemon.t3.act(_pick(message, 'do', 'id', 'a', 'r', 'w', 'for', 'k'))


def _discord(daemon, panel, message):
    daemon.last_activity = time.monotonic()
    daemon.discord.act(message)


def _spotify(daemon, panel, message):
    daemon.last_activity = time.monotonic()
    daemon.spotify.act(_pick(message, 'do', 'i', 'q', 'rev'))


def _info(daemon, panel, message):
    # Another bootId: it restarted on the same link. Connect again, which logs the restart and sets it up anew.
    # Not when the line is left over from the old link and compared with the new one.
    if message.get('bootId') != daemon.device_info.get('bootId'):
        daemon.fail_link(panel)


HANDLERS = {
    'deck_event': _key_pressed,
    'wake': lambda daemon, panel, message: daemon.enqueue(('panel-woke',)),
    'unlocked': lambda daemon, panel, message: daemon.enqueue(('panel-unlocked',)),
    'quick': _quick,
    'brightness': _brightness,
    'screen': _screen,
    'fader': _fader,
    'image': _image,
    'view': _view,
    'rail': _rail,
    'nav': _nav,
    'mute': _mute,
    't3': _t3,
    'discord': _discord,
    'spotify': _spotify,
    'todo': lambda daemon, panel, message: daemon.todo.act(message),
    'info': _info,
}


def handle(daemon, panel, message):
    """One message, on the reader thread: most only queue a job for the worker. Unknown and malformed ones are ignored."""
    kind = message.get('type')
    handler = HANDLERS.get(kind) if isinstance(kind, str) else None
    if handler:
        handler(daemon, panel, message)
