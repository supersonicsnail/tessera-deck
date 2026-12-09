"""Speed and resource bench on the virtual panel, with a history to compare against (the scoreboard).

    python tools/vp_bench.py [--ota] [--note "what changed"] [--history FILE]     (`.local/devenv/dev bench`)

Runs fixed scenarios on the real firmware (build/sim/virtual_panel) and prints each metric next to the previous run
and the best run in the history, flagging changes beyond --tolerance. Every run is appended to the history
(.local/scoreboard/history.jsonl by default) with the git commit, so an agent can see whether a change helped.

What the numbers mean, and do not mean:
- *_cpu_us are the firmware's own CPU time on this PC (LVGL drawing, parsing). The ESP32-P4 at 360 MHz is many times
  slower: `p4_est` multiplies by the factor in .local/scoreboard/calibration.json, which stays marked uncalibrated
  until the same scenario is measured on the board (docs/TESTING.md, "Calibrating"). Compare runs with each other.
- *_ms over the link include the 921600-baud UART, modelled byte for byte: those are close to the board's.
- Stack numbers are bytes used on this PC (64-bit, glibc), larger than on the P4; a sudden rise still means something.
"""
import argparse
import json
import os
from pathlib import Path
import statistics
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tests'))
sys.path.insert(0, str(ROOT / 'host'))
import virtual_panel as vp  # noqa: E402

SCOREBOARD = ROOT / '.local' / 'scoreboard'
# metric -> True when bigger is better
HIGHER_IS_BETTER = {'ota_kib_s': True}


class Link:
    def __init__(self, panel):
        self.ser = panel.serial(timeout=0.01)
        self.buffer = b''

    def send(self, line):
        self.ser.write(line.encode() + b'\n')

    def wait(self, test, seconds=5):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            self.buffer += self.ser.read(65536)
            while b'\n' in self.buffer:
                line, _, self.buffer = self.buffer.partition(b'\n')
                text = line.decode('utf-8', 'replace').strip()
                if test(text):
                    return text
        raise TimeoutError('no answer')


def pct(values, p):
    values = sorted(values)
    return values[min(len(values) - 1, int(round(p * (len(values) - 1))))] if values else None


def git_state():
    try:
        sha = subprocess.run(['git', 'rev-parse', '--short', 'HEAD'], cwd=ROOT, capture_output=True, text=True).stdout.strip()
        dirty = bool(subprocess.run(['git', 'status', '--porcelain', '--', 'esp', 'tests/sim'], cwd=ROOT,
                                    capture_output=True, text=True).stdout.strip())
        return sha, dirty
    except OSError:
        return '?', True


def calibration():
    path = SCOREBOARD / 'calibration.json'
    if path.exists():
        return json.loads(path.read_text())
    default = {'cpu_factor': 12.0, 'uncalibrated': True,
               'note': 'Guess: x86 core vs ESP32-P4 HP core at 360 MHz for LVGL software drawing. Replace with the '
                       'ratio of board/virtual-panel full_redraw_cpu_us once the board runs the same scenario.'}
    SCOREBOARD.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(default, indent=1))
    return default


def run(args):
    m = {}
    t0 = time.monotonic()
    panel = vp.VirtualPanel()
    panel.start()
    try:
        panel.wait_booted()
        m['boot_to_ready_wall_ms'] = round((time.monotonic() - t0) * 1000)
        trace = panel.trace(boot=-1)
        lit = [e['t'] for e in trace if e['ev'] == 'i2c_write' and e['addr'] == 0x45 and e['reg'] == 0x96 and e['value'] > 0]
        console = [e['t'] for e in trace if e['ev'] == 'task_create' and e['name'] == 'ad_usb_console']
        m['boot_to_backlight_ms'] = round(lit[-1] / 1000) if lit else None
        m['boot_to_console_ms'] = round(console[0] / 1000) if console else None
        link = Link(panel)
        heartbeat = '{"cmd":"get_info","heartbeat":true}'

        # get_info round trip over the paced UART
        rtts = []
        for _ in range(30):
            start = time.monotonic()
            link.send(heartbeat)
            info = json.loads(link.wait(lambda t: t.startswith('{"type":"info"')))
            rtts.append((time.monotonic() - start) * 1000)
        m['get_info_rtt_ms_p50'] = round(statistics.median(rtts), 2)
        m['psram_free'] = info.get('psramFree')

        # full-screen redraws: switching screens repaints everything
        panel.wait_idle()
        panel.stats(reset=True)
        for _ in range(6):
            for screen in ('ambient', 'deck'):
                link.send(f'AD_SCREEN {screen}')
                panel.sleep(250)
        frames = panel.stats()
        m['full_redraw_cpu_us_p50'] = frames['cpu_us']['p50']
        m['full_redraw_cpu_us_p95'] = frames['cpu_us']['p95']
        if 'work_us' in frames:  # all threads: LVGL's draw units draw in threads of their own
            m['full_redraw_all_cpu_us_p50'] = frames['work_us']['p50']
            m['full_redraw_all_cpu_us_p95'] = frames['work_us']['p95']
            m['full_redraw_wall_us_p50'] = frames['wall_us']['p50']
        m['redraw_px_max'] = frames['pixels']['max']


        # a key press: finger down -> pressed frame, finger up -> deck_event on the link
        box = panel.find('Build')
        x, y = (box[0] + box[2]) / 2, (box[1] + box[3]) / 2
        panel.wait_idle()
        panel.stats(reset=True)
        to_event = []
        for _ in range(20):
            link.send(heartbeat)
            panel.touch((x, y))
            panel.sleep(60)
            start = time.monotonic()
            panel.touch()
            link.wait(lambda t: '"deck_event"' in t)
            to_event.append((time.monotonic() - start) * 1000)
            link.send('AD_FEEDBACK ok 1')
            panel.sleep(250)
        frames = panel.stats()
        m['touch_to_frame_ms_p50'] = round(frames['touch_to_frame_us']['p50'] / 1000, 2)
        m['touch_to_frame_ms_p95'] = round(frames['touch_to_frame_us']['p95'] / 1000, 2)
        m['release_to_event_ms_p50'] = round(statistics.median(to_event), 2)
        m['press_frame_cpu_us_p95'] = frames['cpu_us']['p95']

        # a full 28-key layout
        buttons = [{'id': i, 'label': f'Key {i}', 'icon': 'ok', 'color': '#35D07F'} for i in range(1, 29)]
        payload = json.dumps({'grid': [7, 4], 'buttons': buttons}, separators=(',', ':'))
        times = []
        for _ in range(5):
            start = time.monotonic()
            link.send('AD_CFG_BEGIN')
            for i in range(0, len(payload), 380):
                link.send('AD_CFG_DATA ' + payload[i:i + 380])
            link.send('AD_CFG_END')
            link.wait(lambda t: t.startswith('AD_CFG_END'))
            times.append((time.monotonic() - start) * 1000)
        m['layout28_push_ms_p50'] = round(statistics.median(times), 1)
        m['layout28_bytes'] = len(payload)

        # page flips: a new page of 28 keys with icons arrives, as when a folder key opens one
        icons = ['lc:e038', 'lc:e0e8', 'lc:e10b', 'lc:e1d2', 'lc:e22b', 'lc:e35f', 'lc:e4a8']
        pages = []
        for page in range(2):
            buttons = [{'id': i, 'label': f'{"Page" if page else "Key"} {i}', 'icon': icons[(i + page) % len(icons)],
                        'color': '#35D07F' if (i + page) % 2 else '#4DA3FF'} for i in range(1, 29)]
            pages.append(json.dumps({'grid': [7, 4], 'buttons': buttons}, separators=(',', ':')))
        panel.wait_idle()
        panel.stats(reset=True)
        flip_ms = []
        for n in range(8):
            payload = pages[n % 2]
            link.send('AD_CFG_BEGIN')
            for i in range(0, len(payload), 380):
                link.send('AD_CFG_DATA ' + payload[i:i + 380])
            before = panel.stats()['frames_total']
            start = time.monotonic()
            link.send('AD_CFG_END')
            link.wait(lambda t: t.startswith('AD_CFG_END'))
            while panel.stats()['frames_total'] == before and time.monotonic() - start < 2:
                time.sleep(0.002)
            flip_ms.append((time.monotonic() - start) * 1000)  # the last line sent -> the new page drawn
            panel.wait_idle()
        frames = panel.stats()
        m['page_flip_all_cpu_us_p50'] = frames.get('work_us', frames['cpu_us'])['p50']
        m['page_flip_wall_us_p50'] = frames.get('wall_us', {}).get('p50')
        m['page_flip_end_to_frame_ms_p50'] = round(statistics.median(flip_ms), 1)

        # idle: nothing should redraw on a still deck
        panel.wait_idle()
        panel.stats(reset=True)
        panel.sleep(2000)
        m['idle_frames_per_2s'] = panel.stats()['frames']

        if args.ota:
            import panel_serial
            image = (ROOT / 'esp' / 'build' / 'idf6' / 'tessera.bin').read_bytes()
            link.ser.close()
            port = panel_serial.PanelSerial(panel.port, log=lambda *a: None, baud=921600)
            start = time.monotonic()
            port.ota_upload(image)
            m['ota_kib_s'] = round(len(image) / 1024 / (time.monotonic() - start), 1)
            port.close()

        state = panel.state()
        for task in state['tasks']:
            m[f'stack_used_{task["name"]}'] = task['used']
        for name, value in state['counters'].items():
            if name in ('nvs_writes', 'store_bytes_written', 'uart_rx_dropped'):
                m[f'count_{name}'] = value
    finally:
        panel.cleanup()
    factor = calibration()['cpu_factor']
    for key in [k for k in m if '_cpu_us_' in k and m[k] is not None]:
        m[key.replace('_cpu_us_', '_p4_est_ms_')] = round(m[key] * factor / 1000, 2)
    return m


def compare(metrics, history, tolerance):
    previous = history[-1]['metrics'] if history else {}
    print(f'{"metric":34} {"now":>12} {"previous":>12} {"best":>12}')
    regressions = []
    for key, value in metrics.items():
        if not isinstance(value, (int, float)):
            continue
        past = [h['metrics'][key] for h in history if isinstance(h['metrics'].get(key), (int, float))]
        higher = HIGHER_IS_BETTER.get(key, key in ('heap_free', 'psram_free'))
        best = (max if higher else min)(past) if past else None
        before = previous.get(key)
        flag = ''
        if isinstance(before, (int, float)) and before:
            change = (value - before) / abs(before)
            worse = change < -tolerance if higher else change > tolerance
            better = change > tolerance if higher else change < -tolerance
            flag = f'  {"WORSE" if worse else "better" if better else ""} {change:+.0%}' if (worse or better) else ''
            if worse:
                regressions.append(key)
        fmt = lambda v: '-' if v is None else f'{v:,.2f}' if isinstance(v, float) else f'{v:,}'  # noqa: E731
        print(f'{key:34} {fmt(value):>12} {fmt(before):>12} {fmt(best):>12}{flag}')
    return regressions


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('--ota', action='store_true', help='also time a full firmware upload (about 30 s)')
    parser.add_argument('--note', default='', help='what changed, kept with the run')
    parser.add_argument('--history', default=str(SCOREBOARD / 'history.jsonl'))
    parser.add_argument('--tolerance', type=float, default=0.15, help='change that counts as better or worse')
    parser.add_argument('--no-save', action='store_true')
    args = parser.parse_args(argv)
    history_path = Path(args.history)
    history = [json.loads(line) for line in history_path.read_text().splitlines()] if history_path.exists() else []
    metrics = run(args)
    sha, dirty = git_state()
    regressions = compare(metrics, history, args.tolerance)
    cal = calibration()
    print(f'\np4_est uses cpu_factor {cal["cpu_factor"]}' + (' (UNCALIBRATED: a guess until the board is measured)'
                                                           if cal.get('uncalibrated') else ''))
    if not args.no_save:
        history_path.parent.mkdir(parents=True, exist_ok=True)
        with history_path.open('a') as out:
            out.write(json.dumps({'at': time.strftime('%Y-%m-%dT%H:%M:%S'), 'commit': sha, 'dirty': dirty,
                                  'note': args.note, 'host': os.uname().nodename, 'metrics': metrics}) + '\n')
        print(f'saved to {history_path} (run {len(history) + 1})')
    if regressions:
        print('worse than the previous run:', ', '.join(regressions))
    return 0


if __name__ == '__main__':
    sys.exit(main())
