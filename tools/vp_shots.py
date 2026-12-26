"""Screenshots of every screen the firmware can show, taken from the virtual panel (the real firmware on this PC).

    python tools/vp_shots.py [out_dir]                 photos of each scene + index.html (default build/vp-shots)
    python tools/vp_shots.py out --golden DIR          also compares each scene with DIR/<scene>.png
    python tools/vp_shots.py out --save-golden DIR     makes the current pictures the new goldens

The pictures are what the 10.1" glass shows, pixel for pixel (RGB565, rotated back to landscape). A comparison lists
the share of pixels that changed and writes <scene>-diff.png with the changes in red, so a layout change can be
judged from a picture instead of on the board. Wired up as `.local/devenv/dev shots`.
"""
import argparse
import html
import json
from pathlib import Path
import shutil
import sys
import time

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tests'))
sys.path.insert(0, str(ROOT / 'host'))
import cockpit  # noqa: E402  the host's own payload builders, so the screens get what the host really sends
import t3_link  # noqa: E402
import virtual_panel as vp  # noqa: E402


def host_label(text):
    """What host/tesserad.py's panel_label does to a label: control characters to spaces, never empty, 24 bytes."""
    text = ''.join(c if ord(c) >= 32 else ' ' for c in text) or ' '
    return text.encode('utf-8')[:24].decode('utf-8', 'ignore')


CLOCK = '2026-12-10T10:08:00'  # what the panel's clock shows: the same in every run, or no two pictures would match
SETTLE_MS = 600  # of panel time before each picture: a fixed time, as a playing song never stops moving
LONG = 'Extraordinarily long label that will not fit'
WIDE_LAYOUT = {'grid': [7, 4], 'buttons': [
    {'id': i + 1, 'label': host_label(label), 'icon': icon, 'color': color}
    for i, (label, icon, color) in enumerate([
        ('Mute', 'lc:e038', '#35D07F'), (LONG, 'ok', '#FFA868'), ('Ünïcödé ✓', 'ok', '#5AA9FF'),
        ('', 'ok', '#35D07F'), ('Two\nlines', 'ok', '#FF6B6B'), ('99%', 'ok', '#B48CFF'), ('Mic', 'ok', '#35D07F'),
    ] + [(f'Key {n}', 'ok', '#35D07F') for n in range(8, 29)])]}


def send(link, line, wait=None, seconds=3):
    """Sends a line; with `wait`, returns the panel's answer line that starts with it ('' if none came)."""
    link.write(line.encode() + b'\n')
    if not wait:
        return ''
    deadline, buffer = time.time() + seconds, b''
    while time.time() < deadline:
        buffer += link.read(4096)
        for row in buffer.split(b'\n')[:-1]:
            if row.startswith(wait.encode()):
                return row.decode('utf-8', 'replace').strip()
    return ''


def layout(link, body, step=0):
    *lines, end = vp.layout_lines(body, step)
    for line in lines:
        send(link, line)
    return send(link, end, wait='AD_CFG_END')


def icon_page(label, offset=0):
    """A page of 28 keys with icons, as when a folder key opens one; the offset moves the icons and colors along."""
    icons = ['lc:e038', 'lc:e0e8', 'lc:e10b', 'lc:e1d2', 'lc:e22b', 'lc:e35f', 'lc:e4a8']
    return {'grid': [7, 4], 'buttons': [
        {'id': i, 'label': f'{label} {i}', 'icon': icons[(i + offset) % len(icons)],
         'color': '#35D07F' if (i + offset) % 2 else '#4DA3FF'} for i in range(1, 29)]}


def box_of(panel, text):
    """Where the clickable thing showing `text` is; the panel ends a title that is too long with "...". A scene whose
    button is gone is an error: skipped, it would be missing from the pictures without a word."""
    for _ in range(20):
        tree = panel.ui_tree()
        for item in tree:
            shown = item.get('text') or ''
            if shown == text or (len(shown) > 6 and shown.endswith('...') and text.startswith(shown[:-3].rstrip())):
                return panel.find(shown, tree)
        panel.sleep(100)
    raise RuntimeError(f'nothing on the panel shows {text!r}')


def scenes(panel, link):
    """(name, what it shows): each step sets the screen up; the photo is taken after it settles."""
    yield 'deck', 'the default page with no PC connected'
    send(link, vp.HEARTBEAT)
    send(link, f'AD_TIME {CLOCK} 0')
    send(link, 'AD_CONTEXT ' + json.dumps({'profile': 'Work', 'page': 'Main', 'canBack': True}), wait='AD_CONTEXT')
    yield 'deck-linked', 'a PC connected: clock, profile and page names, back key'
    panel.touch(vp.center(box_of(panel, 'Build')))
    panel.sleep(60)
    yield 'key-held', 'a finger on Build (pressed state)'
    panel.touch()
    panel.sleep(100)
    yield 'key-pending', 'Build pressed, waiting for the PC to answer'
    send(link, 'AD_FEEDBACK ok 1')
    send(link, vp.HEARTBEAT, wait='{"type":"info"')  # the clock stands still until the answer is taken
    yield 'key-ok', 'the PC answered OK'
    answer = layout(link, WIDE_LAYOUT)
    send(link, vp.HEARTBEAT)
    yield 'labels-hard', '28 keys with long, empty, two-line and non-ASCII labels' + (
        '' if answer.startswith('AD_CFG_END OK') else f' — REFUSED: {answer or "no answer"}')
    send(link, 'AD_NOTIFY info 6 Build finished in 42 s', wait='AD_NOTIFY')
    yield 'notice-info', 'an info notice'
    send(link, 'AD_NOTIFY error 6 ' + 'Deploy failed: ' + 'x' * 120, wait='AD_NOTIFY')
    yield 'notice-error-long', 'an error notice with a very long text'
    panel.advance(7000)  # let the notice time out, or it covers the next scenes
    send(link, vp.HEARTBEAT)
    send(link, 'AD_PANEL_LOCK 1', wait='AD_PANEL_LOCK')
    yield 'locked', 'the panel locked'
    send(link, 'AD_PANEL_LOCK 0', wait='AD_PANEL_LOCK')
    yield from t3_scenes(panel, link)
    faders = [{'id': 'speaker', 'name': 'Speakers', 'level': 64, 'color': '#58E09B'},
              {'id': 'spotify', 'name': 'Spotify', 'level': 30, 'color': '#B388FF'},
              {'id': 'firefox', 'name': 'Firefox', 'level': 100, 'muted': True, 'color': '#F2B94B'},
              {'id': 'discord', 'name': 'Discord with a long name', 'level': 0, 'color': '#7C8CF8'},
              {'id': 'mic', 'name': 'Microphone', 'level': 80, 'mic': True, 'color': '#FF7070'}]
    send(link, 'AD_MIXER ' + cockpit.mixer_payload(faders), wait='AD_MIXER')
    panel.sleep(SETTLE_MS)  # drawn ahead first: see LeftOver in tests/test_virtual_panel.py
    send(link, 'AD_VIEW mixer', wait='AD_VIEW')
    yield 'mixer', 'the mixer with five faders, one muted'
    raw = {'cpu_load': 37, 'cpu_temp': 91, 'ram': 62, 'disk': 95, 'gpu_load': 12, 'gpu_temp': 55, 'vram': 20,
           'net_down': 3_400_000, 'net_up': 120_000, 'uptime': 90_000, 'cpu_clock': 4800, 'cpu_power': 88}
    shown = dict(cpu_load='37', cpu_temp='91', ram='62', disk='95', gpu_load='12', gpu_temp='55', vram='20',
                 net_down='3.4 MB', net_up='120 KB', uptime='1d 1h', cpu_clock='4800', cpu_power='88')
    send(link, 'AD_STATS ' + cockpit.stats_payload(shown, raw, limit=12))
    send(link, 'AD_VIEW status', wait='AD_VIEW')
    yield 'status', 'twelve PC readings, two over their warning level'
    discord_payload = json.dumps({
        'title': 'Squad Voice', 'ready': True, 'mute': False, 'deaf': False, 'selfSpeaking': True,
        'page': 1, 'pages': 2, 'channels': ['Lobby', 'Raid Team', 'AFK'],
        'users': [
            {'id': '101', 'name': 'Alex', 'level': 180, 'speaking': True},
            {'id': '102', 'name': 'BriannaWithALongName', 'level': 100, 'speaking': False},
            {'id': '103', 'name': 'Charlie', 'level': 65, 'speaking': True},
            {'id': '104', 'name': 'Dana', 'level': 130, 'speaking': False},
            {'id': '105', 'name': 'Evan', 'level': 40, 'speaking': False},
            {'id': '106', 'name': 'Frank', 'level': 200, 'speaking': False},
        ],
    }, separators=(',', ':'))
    send(link, 'AD_DISCORD ' + discord_payload, wait='AD_DISCORD')
    send(link, 'AD_VIEW discord', wait='AD_VIEW')
    yield 'discord', 'Discord voice with six participants, two speaking, paging and quick-join channels'
    yield from spotify_scenes(panel, link)
    tasks = [{'id': '0000000a', 't': 'Water the plants'}, {'id': '0000000b', 't': 'Pay the bill', 's': 1, 'd': 20261209},
             {'id': '0000000c', 't': 'Book the train to the coast and a room with a view for the long weekend', 'd': 20261210},
             {'id': '0000000d', 't': 'Send the photos', 'x': 1}]
    send(link, 'AD_TODO ' + json.dumps({'i': 0, 'n': 1, 'ack': 0, 'at': '10:05', 'items': tasks}, separators=(',', ':')), wait='AD_TODO')
    send(link, 'AD_VIEW todo', wait='AD_VIEW')
    yield 'todo', 'the to-do list: important, overdue, due today, one done'
    send(link, 'AD_VIEW keys', wait='AD_VIEW')
    send(link, vp.HEARTBEAT)
    panel.sleep(300)
    panel.swipe(650, 12, 650, 260)
    panel.sleep(300)
    send(link, 'AD_OUTPUT Headphones')
    send(link, 'AD_INPUT Desk microphone')
    panel.sleep(200)
    box_of(panel, 'Quick settings')
    yield 'quick-settings', 'the drawer pulled down: brightness, sound devices, past notices'
    panel.tap(*vp.center(box_of(panel, 'Close')))
    panel.sleep(300)
    send(link, 'AD_SCREEN ambient')
    yield 'ambient', 'the ambient clock'
    send(link, 'AD_SCREEN deck')
    send(link, 'AD_GRID 6x3', wait='AD_GRID')
    yield 'grid-6x3', 'the same keys on the 6 x 3 grid'
    send(link, 'AD_GRID 8x4', wait='AD_GRID')
    yield 'grid-8x4', 'the 8 x 4 grid'
    send(link, 'AD_GRID 7x4', wait='AD_GRID')
    panel.advance(5000)  # no heartbeat: the host is gone
    yield 'host-lost', 'the PC stopped answering'


def spotify_scenes(panel, link):
    """The Spotify screen: playlists, an opened one, the search with its letters, and signed out."""
    def show(name, body):
        send(link, vp.HEARTBEAT)
        answer = send(link, f'{name} ' + json.dumps(body, ensure_ascii=False, separators=(',', ':')), wait=name)
        if not answer.endswith(' OK'):
            raise RuntimeError(f'{name} refused: {answer!r}')
    lists = [('Late night coding', 'You', '214 songs'), ('Road trip 2026', 'You', '96 songs'), ('Discover Weekly', 'Spotify', '30 songs'),
             ('Songs to sing in the car with a name far too long for one row of the panel, really', 'A friend with a long name', '1204 songs'),
             ('Café del Mar', 'Ünal Özgür', '58 songs'), ('Gym', 'You', '41 songs')]
    now = {'t': 'Midnight City', 'a': 'M83', 'd': 'Laptop', 'on': 1, 'sh': 1, 'lk': 1, 'vol': 62, 'pos': 74, 'len': 244, 'ok': 1}
    show('AD_SPOTIFY_NOW', {'ok': 0, 'e': 'Sign in to Spotify in the Tessera app on the PC'})
    show('AD_SPOTIFY_LIST', {'tab': 0, 'rows': [], 'rev': 1})
    send(link, 'AD_VIEW spotify', wait='AD_VIEW')
    yield 'spotify-signed-out', 'Spotify before signing in'
    show('AD_SPOTIFY_NOW', now)
    show('AD_SPOTIFY_LIST', {'tab': 0, 'page': 1, 'pages': 9, 'rev': 2,
                             'rows': [{'t': t, 's': s, 'r': r, 'p': 1, **({'on': 1} if i == 0 else {})} for i, (t, s, r) in enumerate(lists)]})
    yield 'spotify-playlists', 'the playlists, the first one playing'
    songs = [('Midnight City', 'M83', '4:04'), ('Nightcall', 'Kavinsky', '4:18'), ('Resonance', 'HOME', '3:32'), ('Not available', '', '')]
    show('AD_SPOTIFY_LIST', {'tab': 0, 'head': 'Late night coding', 'open': 1, 'page': 36, 'pages': 36, 'rev': 3,
                             'rows': [{'t': t, 's': s, 'r': r, **({'on': 1} if i == 0 else {})} for i, (t, s, r) in enumerate(songs)]})
    yield 'spotify-opened', "a playlist's last page of songs"
    show('AD_SPOTIFY_LIST', {'tab': 4, 'q': 'daft punk', 'page': 1, 'pages': 4, 'rev': 4, 'rows': [
        {'t': 'One More Time', 's': 'Daft Punk', 'r': '5:20'}, {'t': 'Get Lucky (feat. Pharrell Williams and Nile Rodgers)', 's': 'Daft Punk, Pharrell Williams, Nile Rodgers', 'r': '6:09'},
        {'t': 'Around the World', 's': 'Daft Punk', 'r': '7:09'}, {'t': 'This Is Daft Punk', 's': 'Playlist · Spotify', 'r': '51 songs', 'p': 1},
        {'t': 'Discovery', 's': 'Album · Daft Punk', 'r': '2001', 'p': 1}, {'t': 'Digital Love', 's': 'Daft Punk', 'r': '4:58'}]})
    yield 'spotify-search', 'the search: letters on the left, the best of each on the right'
    show('AD_SPOTIFY_NOW', {**now, 'on': 0, 'vol': -1, 'lk': 0, 'e': 'Open Spotify on a device first'})
    show('AD_SPOTIFY_LIST', {'tab': 5, 'rows': [], 'note': 'No device is ready. Open Spotify on your PC or phone.', 'rev': 5})
    yield 'spotify-no-device', 'no device, and a message in the bar'


T3_PROJECTS = {'p1': 'tessera-deck', 'p2': 'website', 'p3': 'zima-bridge'}
T3_THREADS = [
    {'threadId': 'thread-wait', 'title': 'Pick the scroll approach for the T3 screen', 'projectId': 'p1', '_state': 'waiting',
     'updatedAt': '2026-12-10T11:05:00Z'},
    {'threadId': 'thread-run1', 'title': 'Port the touch driver to the GT9271', 'projectId': 'p1', '_state': 'working',
     'updatedAt': '2026-12-10T11:02:00Z'},
    {'threadId': 'thread-run2', 'title': 'Rewrite the landing page hero with the new photos and a much longer title',
     'projectId': 'p2', '_state': 'working', 'updatedAt': '2026-12-10T10:58:00Z'},
    {'threadId': 'thread-done', 'title': 'Bridge: reconnect after T3 restarts', 'projectId': 'p3', '_state': 'done',
     'updatedAt': '2026-12-10T09:40:00Z'},
    {'threadId': 'thread-fail', 'title': 'Nightly firmware build', 'projectId': 'p1', '_state': 'failed',
     'updatedAt': '2026-12-10T08:15:00Z'},
]
T3_ACTIVITY = {'thread-run1': 'Running tests/test_touch.py (12 of 40 passed)',
               'thread-run2': 'Editing src/pages/index.astro', 'thread-done': 'Merged into main',
               'thread-fail': 'idf.py build: region dram0_0_seg overflowed by 312 bytes'}
T3_QUESTION = {'requestId': 'request-1', 'questions': [{'header': 'Scrolling', 'question': 'How should long agent messages scroll on the panel?',
                              'options': [{'label': 'Snapshot image (Recommended)'}, {'label': 'Plain label, redrawn'},
                                          {'label': 'Pages with arrows'}, {'label': 'Leave it for later'}]}]}
T3_MESSAGE = """## Two ways to scroll long messages

I looked at how the panel could scroll a long reply from an agent without dropping below **60 fps**.

1. **Snapshot image.** Lay the text out once, draw it into a picture in PSRAM, and move the picture. Each frame copies pixels; no glyph is drawn while the finger moves.
2. **Plain label.** LVGL redraws the visible lines on every frame. Simple, but each frame lays out and blends about 25 lines of text.

On the PC copy of the panel the label costs about four times as much per frame as the image. The image needs `LV_USE_SNAPSHOT` and about 4 MB of PSRAM for the longest message the host sends (6000 characters).

```
draw once  ->  RGB565 picture  ->  scroll = copy
```

Things to check on the board:
- the DMA2D copy from PSRAM at 60 Hz
- how the finger feels with LVGL's momentum
- memory after opening and closing a thread fifty times

Which way should I build it?""" + ''.join(f"\n\nNote {n}: more detail so the message is longer than the card, to show the scroll bar and the cut at the bottom." for n in range(1, 9))


def six_long_rows(link):
    """Same six titles, activity lines and states as the board's t3_rows.py redraw test."""
    rows = [{'id': f'{i+1:08d}', 'n': f'Thread number {i+1} with a fairly long title here',
             'p': 'tessera-deck', 's': state, 'x': 'Running the host tests on Windows', 'at': f'11:0{i}'}
            for i, state in enumerate('wrrdfd')]
    answer = send(link, 'AD_T3 ' + json.dumps({'t3': rows}, separators=(',', ':')), wait='AD_T3')
    if answer != 'AD_T3 OK':
        raise RuntimeError(f'six T3 rows refused: {answer!r}')


def t3_scenes(panel, link):
    """The T3 Code screen: the list of threads, an opened question, scrolling, a sent answer and T3's suggestion."""
    def lanes(threads, **extra):
        line = t3_link.lanes_payload(threads, T3_PROJECTS, T3_ACTIVITY)
        if extra:
            line = json.dumps(dict(json.loads(line), **extra), separators=(',', ':'))
        return send(link, 'AD_T3 ' + line, wait='AD_T3')

    def opened(thread, request, text, suggestion=''):
        send(link, 'AD_T3_DETAIL ' + t3_link.detail_payload(thread, T3_PROJECTS, request, suggestion), wait='AD_T3_DETAIL')
        for line in t3_link.text_payloads(thread['threadId'], text):
            send(link, 'AD_T3_TEXT ' + line, wait='AD_T3_TEXT')
        panel.sleep(60)

    send(link, vp.HEARTBEAT)
    lanes([])
    send(link, 'AD_VIEW t3', wait='AD_VIEW')
    yield 't3-empty', 'the T3 screen with no active threads'
    lanes([], e='HTTP 401 from T3 Code', auth=1)
    yield 't3-sign-in', 'T3 Code refused the token: sign in again'
    six_long_rows(link)
    yield 't3-six-long', 'six long thread titles and activity lines, including Settle and Snooze'
    lanes(T3_THREADS)
    yield 't3-lanes', 'five threads: waiting first, two working, one done, one failed'
    send(link, 'AD_VIEW keys', wait='AD_VIEW')
    yield 't3-rail-dot', 'the keys, with the dot on the T3 rail button: a thread waits'
    send(link, 'AD_VIEW t3', wait='AD_VIEW')
    send(link, vp.HEARTBEAT)
    panel.sleep(100)  # the clock is frozen: let the UI take the view request
    panel.tap(*vp.center(box_of(panel, T3_THREADS[0]['title'])))
    panel.sleep(60)
    yield 't3-loading', 'the waiting thread just opened, before the host answered'
    opened(T3_THREADS[0], T3_QUESTION, T3_MESSAGE)
    yield 't3-question', 'its question with four options beside the latest message'
    panel.sleep(SETTLE_MS)
    for y in range(650, 200, -50):  # a slow drag that stops before it lets go: a flick rolls on by how the finger was timed
        panel.touch((420, y))
        panel.sleep(100)
    panel.sleep(300)
    panel.touch()
    yield 't3-scrolled', 'the message scrolled up by a finger (an image moves, no text is drawn)'
    send(link, vp.HEARTBEAT)
    panel.tap(*vp.center(box_of(panel, 'Snapshot image (Recommended)')))
    panel.sleep(60)
    yield 't3-sent', 'the option tapped: the column says what was sent'
    panel.tap(*_back_button(panel))
    panel.sleep(SETTLE_MS)
    send(link, vp.HEARTBEAT)
    panel.tap(*vp.center(box_of(panel, T3_THREADS[1]['title'])))
    panel.sleep(60)
    opened(T3_THREADS[1], None, 'Running the touch tests now. 12 of 40 pass; the rest wait for the GT9271 '
           'register map, which I am reading from the Goodix datasheet.')
    yield 't3-working', 'a working thread: nothing offered on the right, only Stop'
    panel.tap(*_back_button(panel))
    panel.sleep(SETTLE_MS)
    done = next(t for t in T3_THREADS if t['_state'] == 'done')
    send(link, vp.HEARTBEAT)
    panel.tap(*vp.center(box_of(panel, done['title'])))
    panel.sleep(60)
    opened(done, None, 'Merged the nightly build fix. CI is green on Windows and Linux.',
           suggestion='Now tag a release candidate and run the release dry run')
    yield 't3-suggested', "a finished thread: T3's suggested next message and Send"
    panel.tap(*_back_button(panel))
    panel.sleep(SETTLE_MS)


def _back_button(panel):
    """Where the opened thread's Back button is: the first clickable box right of the rail, in the header."""
    for item in panel.ui_tree():
        x1, _, x2, y2 = item['box']
        if item.get('clickable') and 104 < x1 < 200 and y2 < 80 and x2 - x1 < 120:
            return vp.center(item['box'])
    return 160, 46


def diff(current, golden_path, out_path):
    from PIL import Image, ImageChops
    golden = Image.open(golden_path).convert('RGB')
    if golden.size != current.size:
        return 1.0
    red, green, blue = ImageChops.difference(current, golden).split()  # each color by itself: as a gray, blue hardly counts
    delta = ImageChops.lighter(ImageChops.lighter(red, green), blue).point(lambda v: 255 if v else 0)
    changed = sum(delta.histogram()[255:]) / (current.width * current.height)
    if changed:
        red = Image.new('RGB', current.size, (255, 0, 0))
        Image.composite(red, current.point(lambda v: v // 3), delta).save(out_path)
    return changed


MARKER = '.vp-shots'  # in every folder this script writes; only such a folder is ever cleared


def prepare_output(out):
    """An empty output folder. Only a folder this script made (it has MARKER) is cleared, and then only of the
    pictures and the page it writes: an empty or mistyped argument must never wipe the checkout."""
    out = out.resolve()
    if out == ROOT or out in ROOT.parents or out == Path.home():
        raise SystemExit(f'refusing to write screenshots into {out}: give a folder of their own, e.g. build/vp-shots')
    if out.exists():
        if not (out / MARKER).exists() and any(out.iterdir()):
            raise SystemExit(f'{out} is not empty and was not made by vp_shots.py; give another folder')
        for f in out.iterdir():
            if f.is_file() and f.suffix in ('.png', '.html'):
                f.unlink()
    out.mkdir(parents=True, exist_ok=True)
    (out / MARKER).touch()
    return out


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('out', nargs='?', default=str(ROOT / 'build' / 'vp-shots'))
    parser.add_argument('--golden', help='compare with the PNGs in this folder')
    parser.add_argument('--save-golden', help='copy the pictures to this folder as the new goldens')
    parser.add_argument('--threshold', type=float, default=0.002, help='share of changed pixels that fails a scene')
    args = parser.parse_args(argv)
    output = Path(args.out or ROOT / 'build' / 'vp-shots').resolve()
    if args.golden is not None:
        if not args.golden or not Path(args.golden).is_dir():
            parser.error('--golden requires an existing baseline directory')
        if Path(args.golden).resolve() == output:
            parser.error('use separate output and baseline directories')
        if args.save_golden is not None:
            parser.error('compare and save baselines in separate runs')
    out = prepare_output(output)
    rows, failed = [], []
    with vp.VirtualPanel(frozen=True) as panel:
        panel.wait_booted()
        # The frozen clock moves on only when the frame before is drawn: the same pictures every run, on a slow PC too.
        with panel.frame_steps(), panel.serial(timeout=0.05) as link:
            for name, what in scenes(panel, link):
                panel.sleep(SETTLE_MS)
                image = panel.screenshot(out / f'{name}.png')
                row = {'name': name, 'what': what}
                if args.golden:
                    golden = Path(args.golden) / f'{name}.png'
                    if golden.exists():
                        row['changed'] = diff(image, golden, out / f'{name}-diff.png')
                        if row['changed'] > args.threshold:
                            failed.append(name)
                    else:
                        row['changed'] = None
                        failed.append(name)
                        print(f'Missing baseline: {golden}')
                rows.append(row)
                print(f'{name:18} {what}' + (f'  [{row["changed"]:.2%} changed]' if row.get('changed') is not None else ''))
    if args.golden:
        stale = {p.stem for p in Path(args.golden).glob('*.png')} - {row['name'] for row in rows}
        if stale:
            print('Baselines without a scene:', ', '.join(sorted(stale)))
            failed.extend(sorted(stale))
    cards = '\n'.join(
        f'<figure><img src="{r["name"]}.png" alt=""><figcaption><b>{r["name"]}</b> {html.escape(r["what"])}'
        + (f' <span class=bad>{r["changed"]:.2%} changed — <a href="{r["name"]}-diff.png">diff</a></span>'
           if r.get('changed') else '') + '</figcaption></figure>' for r in rows)
    (out / 'index.html').write_text(
        '<!doctype html><meta charset=utf-8><title>Virtual panel screens</title><style>'
        'body{background:#111;color:#ddd;font:14px system-ui;margin:16px}figure{display:inline-block;margin:8px;'
        'width:min(640px,100%)}img{width:100%;border:1px solid #333}.bad{color:#f66}</style>'
        f'<h1>Virtual panel screens</h1>{cards}')
    if args.save_golden:
        target = Path(args.save_golden)
        target.mkdir(parents=True, exist_ok=True)
        for r in rows:
            shutil.copy(out / f'{r["name"]}.png', target / f'{r["name"]}.png')
        print(f'goldens saved to {target}')
    print(f'\n{len(rows)} scenes in {out / "index.html"}')
    if failed:
        print('baseline comparison failed:', ', '.join(failed))
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
