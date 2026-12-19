"""Full six-row T3 redraw, drawing only, on the virtual panel.

    .local/devenv/dev /opt/hostvenv/bin/python tools/vp_t3_redraw.py

Times are PC microseconds. work_us counts all threads, wall_us includes scheduling.
Compare the same simulator builds and keep the display hash and pixel count equal.
"""
import json

from vp_shots import send, six_long_rows, vp
from vp_perf import raw_hash


def main():
    with vp.VirtualPanel(frozen=True) as panel:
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
            count = 31
            bench = panel.ctl('redraw_bench', count=count)['bench']
            if bench['total_px'] != count * 1280 * 800:
                raise RuntimeError(f'incomplete redraw: {bench}')
            print(json.dumps(dict(bench, frames=count, frame_hash=raw_hash(panel))))


if __name__ == '__main__':
    main()
