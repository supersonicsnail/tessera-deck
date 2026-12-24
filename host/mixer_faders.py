"""The mixer's faders from what platform_linux/audio.py and platform_windows/audio.py read: which programs, in which order."""
from __future__ import annotations

from cockpit import APP_COLORS, GREEN, MAX_APPS

MIC_COLOR = '#4DD0E1'


def build(speaker: dict, apps: dict[str, dict], pinned: list[str] | None, mic: dict | None) -> list[dict]:
    """`speaker` and `mic` are {'level', 'muted'}; `apps` maps a comparable name to {'id', 'name', 'active', 'level', 'muted'}.

    `pinned` holds such names of the programs to show; without it the ones that play right now come first. Those shown
    keep alphabetical order, so they do not jump."""
    if pinned:
        chosen = [apps[name] for name in pinned[:MAX_APPS] if name in apps]
    else:
        busiest = sorted(apps.values(), key=lambda app: (not app['active'], app['name'].lower()))[:MAX_APPS]
        chosen = sorted(busiest, key=lambda app: app['name'].lower())
    faders = [{'id': 'speaker', 'name': 'Master', **speaker, 'color': GREEN}]
    faders += [{**{key: app[key] for key in ('id', 'name', 'level', 'muted')}, 'color': APP_COLORS[index]}
               for index, app in enumerate(chosen)]
    if mic:  # no microphone: the mixer shows the speaker and the programs only
        faders.append({'id': 'mic', 'name': 'Mic', **mic, 'mic': True, 'color': MIC_COLOR})
    return faders
