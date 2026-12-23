"""Time six long T3 rows on the virtual panel.

    .local/devenv/dev /opt/hostvenv/bin/python tools/vp_t3_redraw.py

Drawing is PC wall time and CPU work across all threads. The full frame includes
the simulated display transfer and scan wait. Neither measures ESP32-P4 speed.
"""
import argparse
import json

from vp_shots import send, six_long_rows, vp
from vp_perf import raw_hash


def measure(count, shot=None):
    with vp.VirtualPanel() as panel:
        panel.wait_booted()
        with panel.serial(timeout=0.05) as link:
            send(link, '{"cmd":"get_info","heartbeat":true}')
            send(link, 'AD_TIME 2026-12-11T21:37:00 0')
            six_long_rows(link)
            send(link, 'AD_VIEW t3', wait='AD_VIEW')
            panel.wait_idle(quiet_ms=600)
            if any(panel.find(f'11:0{i}') is None for i in range(6)):
                raise RuntimeError(f'expected six visible T3 rows, got {panel.texts()}')
            panel.ctl('redraw_bench', count=3)  # warm up
            bench = panel.ctl('redraw_bench', count=count)['bench']
            if bench['total_px'] != count * 1280 * 800:
                raise RuntimeError(f'incomplete redraw: {bench}')
            reply = send(link, f'FQ_REDRAW {count}', wait='FQ_REDRAW ', seconds=15)
            frame = json.loads(reply.removeprefix('FQ_REDRAW '))
            if 'ms' not in frame:
                raise RuntimeError(f'full frame measurement failed: {frame}')
            panel.wait_idle()
            digest = raw_hash(panel)
            if not digest:
                raise RuntimeError('could not read the displayed frame')
            if shot:
                panel.screenshot(shot)
            return dict(frames=count, draw=bench, frame=frame, frame_hash=digest)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--shot', help='save the displayed six-row frame as a PNG')
    print(json.dumps(measure(31, parser.parse_args().shot)))
