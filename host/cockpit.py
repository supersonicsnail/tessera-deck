"""The panel's cockpit screens (protocol 4): what the host sends for the rail, the mixer and the PC's readings.

Each screen is one JSON line (AD_RAIL, AD_MIXER, AD_STATS) that the panel redraws from. The T3 screen has its own
lines and its own thread (t3_link.py, t3_service.py). The panel keeps a line in
a 1100-byte buffer, so every payload here is built to stay well below that.
"""
from __future__ import annotations

import json

PROTOCOL = 4
# The payload after the command word. Twelve of the 20 readings, all full and over their limits, come to 1004.
MAX_LINE = 1050
MAX_ID = 39  # DECK_ID_MAX in esp/main/deck_model.h: the panel refuses a longer id
APP_COLORS = ('#B388FF', '#F2B94B', '#7C8CF8', '#FF8A80', '#4DB6AC')
MAX_APPS = 5  # the 10.1" mixer has seven faders: the speaker, five programs and the microphone
GREEN, BLUE, PURPLE, GREY, AMBER, RED = '#58E09B', '#64B5F6', '#B388FF', '#A3B2BC', '#FFB74D', '#FF7070'
# (label, sensor key, unit, value that fills the bar, warn from, colour)
STATS = (('CPU load', 'cpu_load', '%', 100, 95, GREEN), ('CPU temp', 'cpu_temp', 'C', 100, 85, GREEN),
         ('RAM', 'ram', '%', 100, 90, BLUE), ('Disk', 'disk', '%', 100, 90, BLUE),
         ('GPU load', 'gpu_load', '%', 100, None, PURPLE), ('GPU temp', 'gpu_temp', 'C', 100, 85, PURPLE),
         ('VRAM', 'vram', '%', 100, 90, PURPLE), ('Download', 'net_down', '/s', 10 * 1024 * 1024, None, GREY),
         ('Upload', 'net_up', '/s', 10 * 1024 * 1024, None, GREY), ('Uptime', 'uptime', '', 7 * 86400, None, GREY),
         ('CPU clock', 'cpu_clock', 'MHz', 6000, None, GREEN), ('CPU power', 'cpu_power', 'W', 250, None, GREEN),
         ('GPU power', 'gpu_power', 'W', 450, None, PURPLE), ('GPU clock', 'gpu_clock', 'MHz', 3000, None, PURPLE),
         ('GPU fan', 'gpu_fan', 'RPM', 3000, None, PURPLE), ('FPS', 'fps', '', 144, None, BLUE),
         ('Busiest core', 'cpu_core_max', '%', 100, None, GREEN), ('CPU voltage', 'cpu_volt', 'mV', 1500, None, GREEN),
         ('GPU voltage', 'gpu_volt', 'mV', 1200, None, PURPLE), ('GPU hot spot', 'gpu_hotspot', 'C', 110, 100, PURPLE))
STAT_IDS = tuple(key for _, key, *_ in STATS)
MAX_STATS = 12  # DECK_STATS_MAX in esp/main/deck_model.h
OLD_PANEL_STATS = 8  # firmware that does not send statsMax shows eight


def stats_limit(info: dict) -> int:
    """How many readings the panel's status screen shows (statsMax in its get_info answer)."""
    value = info.get('statsMax')
    return min(value, MAX_STATS) if type(value) is int and value > 0 else OLD_PANEL_STATS


# Every 1.x editor wrote its default eight into panel.stats when any other panel setting changed, so that list in that
# order is no choice: it leaves the readings to follow the panel. host/editor/dialogs.js has the same rule, and saves a
# pick of exactly those eight in reverse order.
LEGACY_DEFAULT_STATS = STAT_IDS[:OLD_PANEL_STATS]


def saved_stats(choice: dict) -> list | None:
    """The readings the user picked for the status screen, or None for the panel's default."""
    stats = choice.get('stats')
    return list(stats) if stats and tuple(stats) != LEGACY_DEFAULT_STATS else None


def _line(payload: dict) -> str:
    return json.dumps(payload, ensure_ascii=True, separators=(',', ':'))


SCREENS = ('keys', 't3', 'mixer', 'status', 'todo', 'discord', 'spotify')  # todo: the to-do list (todo_service.py), on firmware with todoMax
# A rail nobody chose: the to-do list joins when it is set up (the editor adds it on signing in), so three shortcuts
# still fit beside the four screens.
DEFAULT_SCREENS = SCREENS[:4]
OLD_SCREENS = {'agents': 't3'}  # the agents screen became the T3 screen (2026-12): a saved choice keeps its place
MAX_SHORTCUTS = 3
MAX_RAIL = 7


def rail_items(choice: dict, profiles: dict, actions: bool = True, todo: bool = True, discord: bool = True,
               spotify: bool = True) -> list[dict]:
    """The rail's buttons: the chosen screens (Keys is always there) and shortcuts to pages that still exist.
    todo=False for a panel without the to-do screen: its firmware refuses a rail that names one."""
    screens = [OLD_SCREENS.get(name, name) for name in choice.get('screens', DEFAULT_SCREENS)]
    screens = [name for index, name in enumerate(screens) if name in SCREENS and name not in screens[:index]
               and (todo or name != 'todo') and (discord or name != 'discord') and (spotify or name != 'spotify')]
    if 'keys' not in screens:
        screens.insert(0, 'keys')
    items = [{'k': name} for name in screens]
    for shortcut in choice.get('shortcuts', [])[:MAX_SHORTCUTS]:
        if shortcut.get('type') == 'actions':  # 'a' stays on the host; panel firmware before 0.6.3 refuses 'act'
            if actions:
                items.append({'k': 'act', 'i': shortcut.get('icon') or 'lc:e0ff', 'a': shortcut['actions']})
            continue
        profile = profiles.get(shortcut.get('profile'))
        if profile and shortcut.get('page') in profile.get('pages', {}):
            items.append({'k': 'page', 'i': shortcut.get('icon') or 'lc:e0ff', 'p': shortcut['profile'], 'g': shortcut['page']})
    return items[:MAX_RAIL]


def rail_payload(items: list[dict]) -> str:
    return _line({'rail': [{key: (value[:31] if key in ('p', 'g') else value) for key, value in item.items() if key != 'a'}
                           for item in items]})


def stats_payload(display: dict, raw: dict, shown: list | None = None, limit: int = OLD_PANEL_STATS) -> str:
    """The readings for the status screen: the first `limit` unless `shown` picks, never more than `limit`.

    A missing sensor shows as --. 'warn' is only sent when true, since the panel reads a missing one as false. That
    keeps twelve readings on one line; a line that is still too long loses readings from the end."""
    stats = []
    for label, key, unit, full, warn_from, color in STATS:
        if key not in (shown or STAT_IDS[:limit]) or len(stats) == limit:
            continue
        value = raw.get(key)
        known = isinstance(value, (int, float))
        warn = known and warn_from is not None and value >= warn_from
        stats.append({'name': label, 'value': str(display.get(key, '--'))[:7], 'unit': unit,
                      'p': max(0, min(100, round(value / full * 100))) if known else 0,
                      'color': AMBER if warn else color, **({'warn': True} if warn else {})})
    line = _line({'stats': stats})
    while len(line) > MAX_LINE:  # only reachable with non-ASCII values
        stats.pop()
        line = _line({'stats': stats})
    return line


def app_title(process_name: str) -> str:
    """spotify.exe -> Spotify"""
    stem = process_name[:-4] if process_name.lower().endswith('.exe') else process_name
    return (stem[:1].upper() + stem[1:])[:15]


def read_mixer(pinned: list | None = None, mic: bool = True, remote: dict | None = None) -> list[dict]:
    """The default speaker, up to five programs and the microphone. Raises OSError without audio.

    `pinned` names the programs to show (those that have a sound session right now); without it the programs that
    play sound are chosen. The sound server of the system answers (platform_windows/audio.py, platform_linux/audio.py)."""
    import system_audio
    faders = system_audio.read_mixer(pinned, mic)
    import remote_devices
    extra = remote_devices.faders(remote)
    return fit_faders(faders, extra) if extra else faders


MAX_FADERS = 7  # DECK_FADERS_MAX in the firmware


def fit_faders(local: list[dict], remote: list[dict]) -> list[dict]:
    """The speaker, the remote devices, the programs and the microphone, in that order, in the seven places the panel has. When
    they do not all fit, programs go first, then the devices that come last: the speaker and the microphone always stay."""
    speaker = [item for item in local if item['id'] == 'speaker']
    mic = [item for item in local if item.get('mic')]
    apps = [item for item in local if item not in speaker and item not in mic]
    remote = remote[:max(0, MAX_FADERS - len(speaker) - len(mic))]  # more devices than places: the microphone still stays
    room = MAX_FADERS - len(speaker) - len(mic) - len(remote)
    return speaker + remote + apps[:room] + mic


def mixer_payload(faders: list[dict]) -> str:
    return _line({'faders': faders})


