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
import virtual_panel as vp  # noqa: E402

def host_label(text):
    """What host/tesserad.py's panel_label does to a label: control characters to spaces, never empty, 24 bytes."""
    text = ''.join(c if ord(c) >= 32 else ' ' for c in text) or ' '
    return text.encode('utf-8')[:24].decode('utf-8', 'ignore')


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


def layout(link, body):
    payload = json.dumps(body, separators=(',', ':'))
    send(link, 'AD_CFG_BEGIN')
    for i in range(0, len(payload), 380):
        send(link, 'AD_CFG_DATA ' + payload[i:i + 380])
    return send(link, 'AD_CFG_END', wait='AD_CFG_END')


def scenes(panel, link):
    """(name, what it shows): each step sets the screen up; the photo is taken after it settles."""
    heartbeat = '{"cmd":"get_info","heartbeat":true}'
    yield 'deck', 'the default page with no PC connected'
    send(link, heartbeat)
    send(link, f'AD_TIME {time.strftime("%Y-%m-%dT%H:%M:%S")} 0')
    send(link, 'AD_CONTEXT ' + json.dumps({'profile': 'Work', 'page': 'Main', 'canBack': True}), wait='AD_CONTEXT')
    yield 'deck-linked', 'a PC connected: clock, profile and page names, back key'
    box = panel.find('Build')
    if box:
        panel.touch(((box[0] + box[2]) / 2, (box[1] + box[3]) / 2))
        panel.sleep(60)
        yield 'key-held', 'a finger on Build (pressed state)'
        panel.touch()
        panel.sleep(100)
        yield 'key-pending', 'Build pressed, waiting for the PC to answer'
        send(link, 'AD_FEEDBACK ok 1')
        panel.sleep(150)
        yield 'key-ok', 'the PC answered OK'
    answer = layout(link, WIDE_LAYOUT)
    send(link, heartbeat)
    yield 'labels-hard', '28 keys with long, empty, two-line and non-ASCII labels' + (
        '' if answer.startswith('AD_CFG_END OK') else f' — REFUSED: {answer or "no answer"}')
    send(link, 'AD_NOTIFY info 6 Build finished in 42 s', wait='AD_NOTIFY')
    yield 'notice-info', 'an info notice'
    send(link, 'AD_NOTIFY error 6 ' + 'Deploy failed: ' + 'x' * 120, wait='AD_NOTIFY')
    yield 'notice-error-long', 'an error notice with a very long text'
    panel.advance(7000)  # let the notice time out, or it covers the next scenes
    send(link, heartbeat)
    send(link, 'AD_PANEL_LOCK 1', wait='AD_PANEL_LOCK')
    yield 'locked', 'the panel locked'
    send(link, 'AD_PANEL_LOCK 0', wait='AD_PANEL_LOCK')
    variables = {'claude': 'working', 'claude.tool': 'Bash', 'claude.project': 'tessera-deck',
                 'codex': 'waiting', 'codex.message': 'Review the diff?', 'codex.project': 'website'}
    send(link, 'AD_AGENTS ' + cockpit.agents_payload(variables, {'claude': True, 'codex': True}, since={
        'claude': '10:42', 'codex': '11:05'}))
    # A person opens the agents screen from the rail (its second button); the host's AD_VIEW agents is only for a
    # permission question, and the panel goes back to the previous screen when no question waits (ui.cpp update()).
    panel.tap(52, 214)
    yield 'agents', 'the agents view opened from the rail: one working, one waiting'
    panel.tap(52, 140)  # back to the keys
    asking = {'agent': 'claude', 'text': 'Run `rm -rf build/` in tessera-deck?'}
    send(link, 'AD_AGENTS ' + cockpit.agents_payload(variables, {'claude': True, 'codex': True}, asking))
    send(link, 'AD_VIEW agents', wait='AD_VIEW')
    yield 'agents-question', 'a permission question with Allow and Deny (the host switches to it)'
    faders = [{'id': 'speaker', 'name': 'Speakers', 'level': 64, 'color': '#58E09B'},
              {'id': 'spotify', 'name': 'Spotify', 'level': 30, 'color': '#B388FF'},
              {'id': 'firefox', 'name': 'Firefox', 'level': 100, 'muted': True, 'color': '#F2B94B'},
              {'id': 'discord', 'name': 'Discord with a long name', 'level': 0, 'color': '#7C8CF8'},
              {'id': 'mic', 'name': 'Microphone', 'level': 80, 'mic': True, 'color': '#FF7070'}]
    send(link, 'AD_MIXER ' + cockpit.mixer_payload(faders))
    send(link, 'AD_VIEW mixer', wait='AD_VIEW')
    yield 'mixer', 'the mixer with five faders, one muted'
    raw = {'cpu_load': 37, 'cpu_temp': 91, 'ram': 62, 'disk': 95, 'gpu_load': 12, 'gpu_temp': 55, 'vram': 20,
           'net_down': 3_400_000, 'net_up': 120_000, 'uptime': 90_000, 'cpu_clock': 4800, 'cpu_power': 88}
    shown = dict(cpu_load='37', cpu_temp='91', ram='62', disk='95', gpu_load='12', gpu_temp='55', vram='20',
                 net_down='3.4 MB', net_up='120 KB', uptime='1d 1h', cpu_clock='4800', cpu_power='88')
    send(link, 'AD_STATS ' + cockpit.stats_payload(shown, raw, limit=12))
    send(link, 'AD_VIEW status', wait='AD_VIEW')
    yield 'status', 'twelve PC readings, two over their warning level'
    send(link, 'AD_VIEW keys')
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


def diff(current, golden_path, out_path):
    from PIL import Image, ImageChops
    golden = Image.open(golden_path).convert('RGB')
    if golden.size != current.size:
        return 1.0
    delta = ImageChops.difference(current, golden).convert('L').point(lambda v: 255 if v > 8 else 0)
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
    out = prepare_output(Path(args.out or ROOT / 'build' / 'vp-shots'))
    rows, failed = [], []
    with vp.VirtualPanel(frozen=True) as panel:  # a frozen clock: the same pictures every run
        panel.wait_booted()
        link = panel.serial(timeout=0.05)
        for name, what in scenes(panel, link):
            try:
                panel.wait_idle(quiet_ms=400, timeout=5)
            except TimeoutError:
                what += ' (still animating)'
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
            rows.append(row)
            print(f'{name:18} {what}' + (f'  [{row["changed"]:.2%} changed]' if row.get('changed') is not None else ''))
        link.close()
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
        print('changed beyond the threshold:', ', '.join(failed))
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
