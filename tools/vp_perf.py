"""Drawing cost of every screen, counted in instructions on the virtual panel, with a pixel check.

    DEV_PERF=1 .local/devenv/dev python tools/vp_perf.py [--note "what changed"] [--save-pixels] [--only NAME,...]

For each scene of tools/vp_shots.py (every screen the firmware shows) the screen is redrawn whole a few times and the
instructions all threads ran for one redraw are counted (perf events, see tests/sim/sim_runtime.cpp: SIM_PERF). Unlike
CPU time, the count barely moves between runs (well under 1%), so a change of a few percent is real. It is x86 work, not
the P4's: it ranks changes to the drawing code, it does not give the board's milliseconds.

Also counted: a page of 28 keys arriving from the host (`flip_*`: everything from the last line to the drawn page, the
host's page change), a key press (`press`, the frame that shows the finger on a key) and a swipe onto a page kept ahead
(`swipe_*`, `ahead_build`).

Every scene's picture is compared with the one saved by --save-pixels (.local/scoreboard/perf-pixels.json, a hash of
the raw frame buffer): a speed change must not change one pixel. t3-scrolled and t3-sent follow a flick, which can
still land a few pixels off now and then: if only those two differ, run once more. Runs are appended to .local/scoreboard/perf.jsonl.
"""
import argparse
import hashlib
import json
from pathlib import Path
import statistics
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tests'))
sys.path.insert(0, str(ROOT / 'host'))
sys.path.insert(0, str(ROOT / 'tools'))
import virtual_panel as vp  # noqa: E402
import vp_shots  # noqa: E402

SCOREBOARD = ROOT / '.local' / 'scoreboard'


class _FixedTime:
    """vp_shots stamps the panel's clock with the PC's time; a fixed one keeps the pictures the same from run to run."""
    def __getattr__(self, name):
        return getattr(time, name)

    @staticmethod
    def strftime(fmt, *_):
        return time.strftime(fmt, time.struct_time((2026, 12, 11, 21, 37, 0, 4, 345, -1)))


vp_shots.time = _FixedTime()


def _settled_advance(self, ms):
    """VirtualPanel.advance, then wait until the panel has done everything due by then (the "settle" command): what is
    drawn no longer depends on how fast this PC is, so a speed change cannot change a picture by timing alone."""
    self.ctl('clock', advance_ms=ms)
    self.ctl('settle')


vp.VirtualPanel.advance = _settled_advance


def _steady_swipe(self, x1, y1, x2, y2, ms=180, steps=12, fingers=1, spacing=120):
    """VirtualPanel.swipe in steps of 10 ms of panel time, each one settled (see _settled_advance)."""
    for i in range(steps + 1):
        f = i / steps
        self.touch(*[(x1 + (x2 - x1) * f, y1 + (y2 - y1) * f + k * spacing) for k in range(fingers)])
        for _ in range(int(ms / steps // 10)):
            self.advance(10)
    self.touch()
    for _ in range(3):
        self.advance(10)


vp.VirtualPanel.swipe = _steady_swipe
RUNS = 3


def raw_hash(panel):
    with tempfile.TemporaryDirectory() as folder:
        path = Path(folder) / 'frame.raw'
        reply = panel.ctl('screenshot', path=str(path))
        if not reply.get('ok'):
            return None
        return hashlib.sha256(path.read_bytes()).hexdigest()[:16]


def redraw(panel, runs=RUNS):
    reply = panel.ctl('redraw_bench', count=runs)
    return reply['bench']['instr']['min'] if reply.get('bench') else None


def instr(panel):
    return panel.ctl('instr')['instr']


def page(label, offset):
    icons = ['lc:e038', 'lc:e0e8', 'lc:e10b', 'lc:e1d2', 'lc:e22b', 'lc:e35f', 'lc:e4a8']
    buttons = [{'id': i, 'label': f'{label} {i}', 'icon': icons[(i + offset) % len(icons)],
                'color': '#35D07F' if (i + offset) % 2 else '#4DA3FF'} for i in range(1, 29)]
    return json.dumps({'grid': [7, 4], 'buttons': buttons}, separators=(',', ':'))


def flips(panel, link, metrics):
    """A new page of 28 keys arrives: same shapes (labels, icons and colors change in place) and a page of other
    shapes (every key made again). Instructions from AD_CFG_END to the end of drawing, all threads."""
    other = json.loads(page('Wide', 3))
    for b in other['buttons'][::3]:
        b['hold'] = 'x'  # a hold mark: another shape, so these keys are made again
    other = json.dumps(other, separators=(',', ':'))
    for name, pages in (('flip_same', [page('Key', 0), page('Page', 1)]), ('flip_rebuild', [page('Key', 0), other])):
        counts = []
        for n in range(6):
            payload = pages[n % 2]
            vp_shots.send(link, 'AD_CFG_BEGIN')
            for i in range(0, len(payload), 380):
                vp_shots.send(link, 'AD_CFG_DATA ' + payload[i:i + 380])
            panel.wait_idle(quiet_ms=600)  # what follows the page before (its picture for a swipe) is done
            idle_start = instr(panel)
            panel.wait_idle(quiet_ms=200)  # the same waiting as below, nothing drawn: the idle cost to take off
            idle = instr(panel) - idle_start
            before = instr(panel)
            vp_shots.send(link, 'AD_CFG_END', wait='AD_CFG_END')
            panel.wait_idle(quiet_ms=200)
            if n >= 2:
                counts.append(instr(panel) - before - idle)
        metrics[name] = int(statistics.median(counts))


def send_layout(link, payload, step=0):
    vp_shots.send(link, f'AD_CFG_BEGIN {step:+d}' if step else 'AD_CFG_BEGIN')
    for i in range(0, len(payload), 380):
        vp_shots.send(link, 'AD_CFG_DATA ' + payload[i:i + 380])
    vp_shots.send(link, 'AD_CFG_END', wait='AD_CFG_END')


def named(payload, name):
    return json.dumps(dict(json.loads(payload), page=name), separators=(',', ':'))


def swipes(panel, link, metrics):
    """Pages kept ahead (28 keys each side): what building and drawing one ahead costs (`ahead_build`, off the glass,
    while nothing happens), and each frame of a swipe that slides the next page in (`swipe_frame_*`), against
    `flip_same` / `flip_rebuild`, the frame a page from the host costs."""
    send_layout(link, named(page('Key', 0), 'two'))
    vp_shots.send(link, 'AD_CONTEXT ' + json.dumps({'profile': 'main', 'page': 'two', 'canBack': False, 'pageNo': 2,
                                                    'pages': 3, 'profileNo': 1, 'profiles': 1}), wait='AD_CONTEXT')
    send_layout(link, named(page('Page', 1), 'one'), -1)
    counts = []
    for n in range(4):
        panel.wait_idle(quiet_ms=800)
        idle_start = instr(panel)
        panel.wait_idle(quiet_ms=800)
        idle = instr(panel) - idle_start
        before = instr(panel)
        send_layout(link, named(page('Next', n + 2), 'three'), 1)
        panel.wait_idle(quiet_ms=800)
        counts.append(instr(panel) - before - idle)
    metrics['ahead_build'] = int(statistics.median(counts[1:]))
    frames = []
    for step in (1, -1, 1, -1):
        vp_shots.send(link, '{"cmd":"get_info","heartbeat":true}')
        panel.wait_idle(quiet_ms=800)
        panel.stats(reset=True)
        if step > 0:
            panel.swipe(900, 400, 500, 400)
        else:
            panel.swipe(500, 400, 900, 400)
        panel.wait_idle(quiet_ms=200)
        stats = panel.stats()
        frames.append(stats['instr'])
    metrics['swipe_frame_p50'] = int(statistics.median(f['p50'] for f in frames))
    metrics['swipe_frame_max'] = int(statistics.median(f['max'] for f in frames))


def press(panel, link, metrics):
    box = panel.find('Key 5') or panel.find('Build')
    if not box:
        return
    x, y = (box[0] + box[2]) / 2, (box[1] + box[3]) / 2
    panel.wait_idle(quiet_ms=200)
    panel.stats(reset=True)
    for _ in range(4):
        panel.touch((x, y))
        panel.sleep(80)
        panel.touch()
        panel.sleep(200)
        vp_shots.send(link, 'AD_FEEDBACK ok 5')
        panel.wait_idle(quiet_ms=200)
    stats = panel.stats()
    metrics['press_frame_p50'] = stats['instr']['p50']
    metrics['press_frame_max'] = stats['instr']['max']


def run(only):
    metrics, pixels = {}, {}
    with vp.VirtualPanel(frozen=True) as panel:
        panel.wait_booted()
        if not instr(panel):
            raise SystemExit('no instruction counts: run with DEV_PERF=1 (perf events in the container)')
        link = panel.serial(timeout=0.05)
        for name, _what in vp_shots.scenes(panel, link):
            try:
                panel.wait_idle(quiet_ms=400, timeout=5)
            except TimeoutError:
                pass
            pixels[name] = raw_hash(panel)
            if only and name not in only:
                continue
            metrics[f'redraw_{name}'] = redraw(panel)
        vp_shots.send(link, 'AD_SCREEN deck')
        vp_shots.send(link, 'AD_VIEW keys', wait='AD_VIEW')
        if not only or 'flip' in only:
            flips(panel, link, metrics)
        if not only or 'press' in only:
            press(panel, link, metrics)
        if not only or 'swipe' in only:
            swipes(panel, link, metrics)
        link.close()
    return metrics, pixels


def git_state():
    import subprocess
    def git(*a):
        return subprocess.run(['git', *a], cwd=ROOT, capture_output=True, text=True).stdout.strip()
    return git('rev-parse', '--short', 'HEAD'), bool(git('status', '--porcelain', '--untracked-files=no'))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('--note', default='')
    parser.add_argument('--save-pixels', action='store_true', help='make these pictures the reference')
    parser.add_argument('--only', default='', help='comma-separated scene names (and flip, press)')
    parser.add_argument('--history', default=str(SCOREBOARD / 'perf.jsonl'))
    parser.add_argument('--no-record', action='store_true')
    parser.add_argument('--pixels', default=str(SCOREBOARD / 'perf-pixels.json'), help='the reference pictures (one file per rotation)')
    args = parser.parse_args(argv)
    only = set(filter(None, args.only.split(',')))
    metrics, pixels = run(only)
    redraws = [v for k, v in metrics.items() if k.startswith('redraw_') and v]
    if not only:
        metrics['redraw_total'] = sum(redraws)
    history_path = Path(args.history)
    history = [json.loads(line) for line in history_path.read_text().splitlines()] if history_path.exists() else []
    previous = next((h for h in reversed(history) if not h.get('only')), None) if history else None
    best = {}
    for h in history:
        for k, v in h['metrics'].items():
            if v and (k not in best or v < best[k]):
                best[k] = v
    print(f'{"metric":28} {"now":>14} {"previous":>14} {"change":>8} {"best":>14}')
    for k, v in metrics.items():
        before = previous['metrics'].get(k) if previous else None
        change = f'{(v - before) / before:+.1%}' if v and before else ''
        print(f'{k:28} {v or 0:>14,} {before or 0:>14,} {change:>8} {best.get(k, 0):>14,}')
    pixel_file = Path(args.pixels)
    bad = []
    if args.save_pixels:
        pixel_file.write_text(json.dumps(pixels, indent=1))
        print(f'pixels saved as the reference ({len(pixels)} scenes)')
    elif pixel_file.exists():
        reference = json.loads(pixel_file.read_text())
        bad = [n for n, h in pixels.items() if reference.get(n) and h != reference[n]]
        print('pixels: ' + ('IDENTICAL on all %d scenes' % len(pixels) if not bad else 'CHANGED: ' + ', '.join(bad)))
    commit, dirty = git_state()
    if not args.no_record:
        SCOREBOARD.mkdir(parents=True, exist_ok=True)
        with history_path.open('a') as f:
            f.write(json.dumps({'at': time.strftime('%Y-%m-%dT%H:%M:%S'), 'commit': commit, 'dirty': dirty,
                                'note': args.note, 'only': sorted(only), 'pixels_ok': not bad,
                                'metrics': metrics}) + '\n')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
