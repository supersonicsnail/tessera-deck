"""The README's panel pictures, drawn by the real firmware in the virtual panel.

    python tools/readme_shots.py OUT_DIR            (wired up as `.local/devenv/dev python tools/readme_shots.py ...`)

Writes panel-*.png into OUT_DIR, which must be a folder of its own (it is created; nothing is ever deleted). Copy the
pictures into docs/images by hand after looking at them. The data is made up but shaped like what the host sends:
the layout, the rail, the to-do list, a T3 thread, the mixer and the PC's readings go through the host's own payload
builders where there is one.
"""
import json
from pathlib import Path
import sys
import time

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
sys.path.insert(0, str(ROOT / 'tests'))
sys.path.insert(0, str(ROOT / 'host'))
import cockpit  # noqa: E402
import t3_link  # noqa: E402
import virtual_panel as vp  # noqa: E402
from vp_shots import T3_MESSAGE, T3_PROJECTS, T3_QUESTION, T3_THREADS, T3_ACTIVITY, layout, send  # noqa: E402

CODEPOINTS = json.loads((ROOT / 'vendor' / 'lucide' / 'codepoints.json').read_text('utf-8'))


def lc(name):
    return f'lc:{CODEPOINTS[name]:04x}'


GREEN, BLUE, VIOLET, AMBER, RED, CYAN, GREY = '#35D07F', '#5AA9FF', '#B48CFF', '#F2B94B', '#FF6B6B', '#4FD1E0', '#9AA7B4'

# A full 7 x 4 page: three wide widgets on top, then apps, media and dev keys. A span-2 key takes the next slot too.
SHOWCASE = [
    {'label': '14:32', 'sub': 'Sunday 13 Dec', 'icon': lc('clock'), 'color': CYAN, 'span': 2, 'progress': 60},
    {'label': 'CPU 37%', 'sub': '61 °C · 4.8 GHz', 'icon': lc('cpu'), 'color': GREEN, 'span': 2, 'progress': 37},
    {'label': 'T3 Code', 'sub': 'One needs you · 2 working', 'icon': lc('bot'), 'color': AMBER, 'span': 3, 'progress': 40},
    {'label': 'Terminal', 'icon': lc('terminal'), 'color': GREEN},
    {'label': 'VS Code', 'icon': lc('code'), 'color': BLUE},
    {'label': 'Browser', 'icon': lc('globe'), 'color': CYAN},
    {'label': 'Files', 'icon': lc('folder'), 'color': AMBER},
    {'label': 'Mail', 'icon': lc('mail'), 'color': BLUE},
    {'label': 'Calendar', 'icon': lc('calendar'), 'color': VIOLET},
    {'label': 'Screenshot', 'icon': lc('camera'), 'color': GREEN},
    {'label': 'Previous', 'icon': lc('skip-back'), 'color': VIOLET},
    {'label': 'Play', 'icon': lc('play'), 'color': VIOLET},
    {'label': 'Next', 'icon': lc('skip-forward'), 'color': VIOLET},
    {'label': 'Volume', 'sub': '64%', 'icon': lc('volume-2'), 'color': VIOLET, 'progress': 64},
    {'label': 'Mic off', 'icon': lc('mic-off'), 'color': RED},
    {'label': 'Camera', 'icon': lc('video'), 'color': GREY},
    {'label': 'Lights', 'icon': lc('lightbulb'), 'color': AMBER},
    {'label': 'Build', 'icon': lc('hammer'), 'color': GREEN},
    {'label': 'Run', 'icon': lc('rocket'), 'color': GREEN},
    {'label': 'Git push', 'icon': lc('git-branch'), 'color': CYAN},
    {'label': 'Debug', 'icon': lc('bug'), 'color': RED},
    {'label': 'Focus', 'icon': lc('moon'), 'color': BLUE},
    {'label': 'Lock PC', 'icon': lc('lock'), 'color': GREY},
    {'label': 'Coffee', 'sub': '25 min', 'icon': lc('timer'), 'color': AMBER, 'progress': 30},
]
TODO = {'i': 0, 'n': 1, 'ack': 0, 'at': '14:30', 'items': [
    {'id': '0000000a', 't': 'Flash the new firmware and check 60 fps on swipes', 's': 1, 'd': 20261213},
    {'id': '0000000b', 't': 'Order a right-angle USB-C cable', 'd': 20261215},
    {'id': '0000000c', 't': 'Print the stand for the 10.1" panel'},
    {'id': '0000000d', 't': 'Answer the T3 thread about scrolling', 's': 1},
    {'id': '0000000e', 't': 'Back up the profiles'},
    {'id': '0000000f', 't': 'Pair the panel with the home Wi-Fi', 'x': 1},
    {'id': '00000010', 't': 'Water the plants', 'x': 1}]}


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    if len(argv) != 1 or not argv[0].strip():
        raise SystemExit('usage: readme_shots.py OUT_DIR  (a folder of its own)')
    out = Path(argv[0]).resolve()
    if out == ROOT or out in ROOT.parents or out == Path.home():
        raise SystemExit(f'refusing to write into {out}')
    out.mkdir(parents=True, exist_ok=True)
    heartbeat = '{"cmd":"get_info","heartbeat":true}'
    buttons, slot = [], 1  # a key's id is its first slot; a wide key covers the slots after it
    for b in SHOWCASE:
        buttons.append(dict(b, id=slot))
        slot += b.get('span', 1)
    with vp.VirtualPanel(frozen=True) as panel:
        panel.wait_booted()
        link = panel.serial(timeout=0.05)

        def shot(name):
            try:
                panel.wait_idle(quiet_ms=400, timeout=5)
            except TimeoutError:
                pass
            panel.screenshot(out / f'panel-{name}.png')
            print('panel-' + name)

        send(link, heartbeat)
        send(link, 'AD_TIME 2026-12-13T14:32:00 0')
        rail = cockpit.rail_items({'screens': ['keys', 't3', 'todo', 'mixer', 'status']}, {})
        print('rail', send(link, 'AD_RAIL ' + cockpit.rail_payload(rail), wait='AD_RAIL'))
        print('layout', layout(link, {'grid': [7, 4], 'buttons': buttons}))
        send(link, 'AD_CONTEXT ' + json.dumps({'profile': 'Work', 'page': 'Main'}), wait='AD_CONTEXT')
        send(link, 'AD_T3 ' + t3_link.lanes_payload(T3_THREADS, T3_PROJECTS, T3_ACTIVITY), wait='AD_T3')
        print('todo', send(link, 'AD_TODO ' + json.dumps(TODO, separators=(',', ':')), wait='AD_TODO'))
        send(link, heartbeat)
        shot('main')

        send(link, 'AD_VIEW t3', wait='AD_VIEW')
        send(link, heartbeat)
        shot('t3-list')
        panel.tap(450, 128)  # open the waiting thread, as a finger would
        panel.sleep(60)
        send(link, 'AD_T3_DETAIL ' + t3_link.detail_payload(T3_THREADS[0], T3_PROJECTS, T3_QUESTION), wait='AD_T3_DETAIL')
        for line in t3_link.text_payloads(T3_THREADS[0]['threadId'], T3_MESSAGE):
            send(link, 'AD_T3_TEXT ' + line, wait='AD_T3_TEXT')
        panel.sleep(100)
        send(link, heartbeat)
        shot('t3')

        send(link, 'AD_VIEW todo', wait='AD_VIEW')
        send(link, heartbeat)
        shot('todo')

        faders = [{'id': 'speaker', 'name': 'Speakers', 'level': 64, 'color': '#58E09B'},
                  {'id': 'spotify', 'name': 'Spotify', 'level': 42, 'color': '#B388FF'},
                  {'id': 'firefox', 'name': 'Firefox', 'level': 80, 'muted': True, 'color': '#F2B94B'},
                  {'id': 'discord', 'name': 'Discord', 'level': 55, 'color': '#7C8CF8'},
                  {'id': 'mic', 'name': 'Microphone', 'level': 70, 'mic': True, 'color': '#FF7070'}]
        send(link, 'AD_MIXER ' + cockpit.mixer_payload(faders))
        send(link, 'AD_VIEW mixer', wait='AD_VIEW')
        send(link, heartbeat)
        shot('mixer')

        raw = {'cpu_load': 37, 'cpu_temp': 61, 'ram': 58, 'disk': 71, 'gpu_load': 24, 'gpu_temp': 52, 'vram': 31,
               'net_down': 3_400_000, 'net_up': 120_000, 'uptime': 90_000, 'cpu_clock': 4800, 'cpu_power': 88}
        shown = dict(cpu_load='37', cpu_temp='61', ram='58', disk='71', gpu_load='24', gpu_temp='52', vram='31',
                     net_down='3.4 MB', net_up='120 KB', uptime='1d 1h', cpu_clock='4800', cpu_power='88')
        send(link, 'AD_STATS ' + cockpit.stats_payload(shown, raw, limit=12))
        send(link, 'AD_VIEW status', wait='AD_VIEW')
        send(link, heartbeat)
        shot('status')

        send(link, 'AD_VIEW keys', wait='AD_VIEW')
        send(link, 'AD_SCREEN ambient')
        time.sleep(0.2)
        shot('ambient')
        link.close()
    return 0


if __name__ == '__main__':
    sys.exit(main())
