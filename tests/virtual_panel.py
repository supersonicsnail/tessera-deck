"""The virtual panel: the firmware (esp/main + esp/components/tessera_ws10) running on this PC, driven like the board.

tests/sim builds `build/sim/virtual_panel` from the firmware's own sources. This module supervises it the way the
board's hardware would:

- It owns a pseudo-terminal that plays the board's USB serial port (the CH343). The host opens `panel.port` exactly
  like a COM port. Bytes are paced at the UART's 921600 baud, and an optional latency can be added.
- When the firmware restarts (esp_restart, the task watchdog, a crash, a power cut) the process exits and this module
  starts it again with the matching reset reason, keeping its flash (SIM_DIR). The port stays open across it, as the
  CH343 does, and the ROM's 115200-baud boot chatter arrives as garbage at 921600 first, as on the board.
- The control channel gives a test what a person at the desk has: touch (raw GT9271 points or landscape taps and
  swipes), a screenshot of what the glass shows, the backlight and panel power, the clock, faults, and counters.

Usage in a test:

    with VirtualPanel() as panel:
        link = panel.serial()                       # or the host's PanelSerial(panel.port, ...)
        link.write(b'{"cmd":"get_info"}\\n')
        panel.tap(100, 120)                         # landscape pixels, as the UI lays them out
        panel.screenshot('build/shot.png')

From a shell (`.local/devenv/dev sim ...` wraps these):

    python tests/virtual_panel.py run --dir build/vp     # runs until Ctrl+C; prints the port
    python tests/virtual_panel.py ctl --dir build/vp state
    python tests/virtual_panel.py shot --dir build/vp out.png
    python tests/virtual_panel.py tap --dir build/vp 640 400
"""
import argparse
from contextlib import contextmanager
import json
import os
from pathlib import Path
import pty
import random
import select
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import termios
import threading
import time
import tty

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_EXE = ROOT / 'build' / 'sim' / 'virtual_panel'
W, H = 1280, 800            # the UI's landscape screen
PANEL_W, PANEL_H = 800, 1280  # the panel's own portrait frame buffer
# RGB565 to 8 bits a channel, from the value Pillow gives
WIDEN_5 = [((v * 31 + 254) // 255 * 527 + 23) >> 6 for v in range(256)]
WIDEN_6 = [((v * 63 + 254) // 255 * 259 + 33) >> 6 for v in range(256)]

# esp_reset_reason_t values (tests/sim/include/esp_system.h)
RESET_POWERON, RESET_SW, RESET_PANIC, RESET_TASK_WDT = 1, 3, 4, 6
EXIT_REASONS = {42: RESET_SW, 43: RESET_TASK_WDT, 44: RESET_POWERON}
REASON_NAMES = {RESET_POWERON: 'poweron', RESET_SW: 'sw', RESET_PANIC: 'panic', RESET_TASK_WDT: 'task_wdt'}


def find_exe():
    exe = Path(os.environ.get('TESSERA_SIM_EXE', DEFAULT_EXE)).resolve()  # the panel runs in its own directory
    return exe if exe.exists() else None


class PanelDied(RuntimeError):
    pass


class VirtualPanel:
    """One virtual panel. Keyword arguments map to the SIM_* settings in tests/sim/sim_main.cpp."""

    def __init__(self, exe=None, workdir=None, *, baud=921600, latency_ms=0.0, rom_noise=True, speed=None,
                 frozen=False, seed=1, faults=(), touch_addr=None, stack_factor=None, wdt_scale=None,
                 format_ms=0, chip_rev=None, rotation=None, env=None, max_restarts=8):
        self.exe = Path(exe).resolve() if exe else find_exe()
        if not self.exe or not Path(self.exe).exists():
            raise FileNotFoundError('build/sim/virtual_panel is missing: run `.local/devenv/dev sim-build`')
        self._own_dir = workdir is None
        self.dir = (Path(workdir) if workdir else Path(tempfile.mkdtemp(prefix='vpanel-'))).resolve()
        self.dir.mkdir(parents=True, exist_ok=True)
        self.baud, self.latency = baud, latency_ms / 1000.0
        self.rom_noise = rom_noise
        self._rotation = rotation  # None: asked from the panel (a build with -DSIM_ROTATION may differ from sdkconfig)
        self.control_name = f'tessera-sim-{os.getpid()}-{random.randrange(1 << 30)}'
        self.max_restarts = max_restarts
        self.boots = []          # one dict per start: reset reason, exit code, time
        self.failed = None       # set when it crash-loops or will not start
        self.link_log = open(self.dir / 'link.log', 'ab', buffering=0)
        self.dropped_to_panel = 0  # bytes the host sent while the panel was restarting
        env_vars = {
            'SIM_DIR': str(self.dir), 'SIM_CONTROL': self.control_name, 'SIM_SEED': str(seed),
            'SIM_FORMAT_MS': str(format_ms), 'SIM_PARTITIONS': str(ROOT / 'esp' / 'partitions.csv'),
        }
        if speed:
            env_vars['SIM_SPEED'] = str(speed)
        if frozen:
            env_vars['SIM_FROZEN'] = '1'
        if faults:
            env_vars['SIM_FAULTS'] = ','.join(faults)
        if touch_addr is not None:
            env_vars['SIM_TOUCH_ADDR'] = touch_addr if isinstance(touch_addr, str) else hex(touch_addr)
        if stack_factor:
            env_vars['SIM_STACK_FACTOR'] = str(stack_factor)
        if wdt_scale:
            env_vars['SIM_WDT_SCALE'] = str(wdt_scale)
        if chip_rev:
            env_vars['SIM_CHIP_REV'] = str(chip_rev)
        env_vars.update(env or {})
        self._env = env_vars
        self.frozen = frozen
        self._proc = None
        self._sim_sock = None
        self._lock = threading.RLock()
        self._stopping = False
        self._watcher = None
        self._ctl = None
        self._ctl_lock = threading.Lock()
        self._master = self._slave = None
        self.port = None

    @property
    def rotation(self):
        if self._rotation:
            return self._rotation
        try:
            rot = self.state()['display']['rotation']
            if rot in (90, 270):
                return rot
        except (KeyError, OSError, PanelDied):
            pass
        return self._built_rotation()

    def _built_rotation(self):
        header = ROOT / 'esp' / 'build' / 'idf6' / 'config' / 'sdkconfig.h'
        try:
            for line in header.read_text().splitlines():
                if line.startswith('#define CONFIG_TESSERA_DISPLAY_ROTATION '):
                    return int(line.split()[-1])
        except OSError:
            pass
        return 90

    # ------------------------------------------------------------------------------------------------ lifecycle
    def start(self, timeout=20):
        self._master, self._slave = pty.openpty()
        tty.setraw(self._slave)
        attrs = termios.tcgetattr(self._slave)
        attrs[3] &= ~termios.ECHO
        termios.tcsetattr(self._slave, termios.TCSANOW, attrs)
        self.port = os.ttyname(self._slave)
        link = self.dir / 'tty'
        try:
            link.unlink()
        except FileNotFoundError:
            pass
        link.symlink_to(self.port)
        (self.dir / 'control.name').write_text(self.control_name)
        self._launch(RESET_POWERON)
        threading.Thread(target=self._pump_to_panel, daemon=True).start()
        self._watcher = threading.Thread(target=self._watch, daemon=True)
        self._watcher.start()
        self.wait_ready(timeout)
        return self

    def _launch(self, reason):
        parent, child = socket.socketpair()
        env = dict(os.environ, **self._env, SIM_RESET_REASON=str(reason), SIM_LINK_FD=str(child.fileno()),
                   SIM_BOOT=str(len(self.boots) + 1))
        stderr = open(self.dir / 'stderr.log', 'ab')
        stderr.write(f'--- boot {len(self.boots) + 1}, reset reason {REASON_NAMES.get(reason, reason)} ---\n'.encode())
        stderr.flush()
        if self.rom_noise and self.boots:
            self._noise()
        proc = subprocess.Popen([str(self.exe)], env=env, pass_fds=(child.fileno(),), stdin=subprocess.DEVNULL,
                                stdout=subprocess.DEVNULL, stderr=stderr, cwd=self.dir)
        child.close()
        stderr.close()
        with self._lock:
            self._proc, self._sim_sock = proc, parent
        with self._ctl_lock:
            self._close_control()
        self.boots.append({'reason': REASON_NAMES.get(reason, reason), 'started': time.time(), 'exit': None})
        threading.Thread(target=self._pump_to_host, args=(parent,), daemon=True).start()

    def _noise(self):
        """The ESP32-P4 ROM prints its boot banner at 115200 baud; at 921600 the host reads it as junk bytes."""
        junk = bytes(random.choice((0x00, 0x80, 0xF8, 0xFE, 0xE0, 0x1C, 0x86)) for _ in range(120))
        try:
            os.write(self._master, junk)
        except OSError:
            pass
        self._log(b'<', junk)

    def _watch(self):
        while not self._stopping:
            with self._lock:
                proc = self._proc
            code = proc.wait()
            if self._stopping:
                return
            self.boots[-1]['exit'] = code
            reason = EXIT_REASONS.get(code, RESET_PANIC)
            if reason == RESET_PANIC:
                self.boots[-1]['crash'] = True
            recent = [b for b in self.boots if time.time() - b['started'] < 20]
            if len(recent) > self.max_restarts:
                said = (self.dir / 'stderr.log').read_text(errors='replace').strip().splitlines()[-1:]
                self.failed = f'restarted {len(recent)} times in 20 s (last exit {code}): {"".join(said)}'
                return
            time.sleep(0.05)  # the chip's reset and boot, roughly
            with self._lock:  # stop must see the replacement process if a restart has begun
                if not self._stopping:
                    self._launch(reason)

    def stop(self):
        self._stopping = True
        with self._lock:
            proc, sock = self._proc, self._sim_sock
        if proc and proc.poll() is None:
            proc.send_signal(signal.SIGTERM)
            try:
                proc.wait(3)
            except subprocess.TimeoutExpired:
                proc.kill()
        if self._watcher:
            self._watcher.join()
        with self._ctl_lock:
            self._close_control()
        if sock:
            try:
                sock.close()
            except OSError:
                pass
        for fd in (self._master, self._slave):
            try:
                fd is not None and os.close(fd)
            except OSError:
                pass
        with self._lock:
            self.link_log.close()

    def cleanup(self):
        self.stop()
        if self._own_dir:
            shutil.rmtree(self.dir, ignore_errors=True)

    def __enter__(self):
        return self.start()

    def __exit__(self, *exc):
        if exc[0] is None:
            self.cleanup()
        else:
            self.stop()  # keep the directory: its logs explain the failure
            sys.stderr.write(f'virtual panel files kept in {self.dir}\n')

    # ------------------------------------------------------------------------------------------------ the link
    def _log(self, direction, data):
        with self._lock:
            if not self._stopping:
                self.link_log.write(b'%.6f %s %s\n' % (time.time(), direction, data))

    def _pace(self, n):
        baud = self.baud  # an upload may switch off pacing on another thread
        if baud:
            time.sleep(n * 10 / baud)

    def _pump_to_host(self, sock):
        with sock:
            self._read_from_panel(sock)

    def _read_from_panel(self, sock):
        while True:
            try:
                data = sock.recv(4096)
            except OSError:
                return
            if not data:
                return
            if self.latency:
                time.sleep(self.latency)
            for i in range(0, len(data), 256):
                chunk = data[i:i + 256]
                self._pace(len(chunk))
                if self._stopping:
                    return
                try:
                    os.write(self._master, chunk)
                except OSError:
                    return
            self._log(b'<', data)

    def _pump_to_panel(self):
        while not self._stopping:
            try:
                ready, _, _ = select.select([self._master], [], [], 0.2)
                if self._stopping:
                    return
                if not ready:
                    continue
                data = os.read(self._master, 4096)
            except OSError:
                return
            self._log(b'>', data)
            if self.latency:
                time.sleep(self.latency)
            self._pace(len(data))
            with self._lock:
                sock, proc = self._sim_sock, self._proc
            if proc is None or proc.poll() is not None:
                self.dropped_to_panel += len(data)  # the panel is rebooting: nothing listens on its UART
                continue
            try:
                sock.sendall(data)
            except OSError:
                self.dropped_to_panel += len(data)

    def serial(self, timeout=2):
        """A pyserial port on the panel, as a host opens it."""
        import serial
        return serial.Serial(self.port, self.baud or 921600, timeout=timeout)

    # ------------------------------------------------------------------------------------------------ control
    def ctl(self, cmd, **fields):
        with self._ctl_lock:
            for attempt in range(2):
                try:
                    if self._ctl is None:
                        self._ctl = self._connect()
                    self._ctl.sendall((json.dumps(dict(cmd=cmd, **fields)) + '\n').encode())
                    line = b''
                    while not line.endswith(b'\n'):
                        part = self._ctl.recv(65536)
                        if not part:
                            raise ConnectionError('closed')
                        line += part
                    return json.loads(line)
                except (OSError, ConnectionError) as exc:
                    self._close_control()
                    if cmd in ('restart', 'panic', 'power_cut'):
                        return {'ok': True}
                    if attempt:
                        raise PanelDied(f'the virtual panel is not answering ({self.failed or "restarting"})') from exc
                    self.wait_ready(10)

    def _close_control(self):
        if self._ctl is not None:
            self._ctl.close()
            self._ctl = None

    def _connect(self):
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            sock.connect('\0' + self.control_name)
            sock.settimeout(15)
            return sock
        except OSError:
            sock.close()
            raise

    def wait_ready(self, timeout=20):
        """Until the control channel answers (the process is up; the firmware may still be booting)."""
        deadline = time.time() + timeout
        while time.time() < deadline:
            if self.failed:
                raise PanelDied(self.failed)
            try:
                sock = self._connect()
                sock.close()
                return
            except OSError:
                time.sleep(0.05)
        raise PanelDied(f'no control channel after {timeout} s; see {self.dir / "stderr.log"}')

    def wait_booted(self, timeout=20):
        """Until the panel is lit, its console listens and the boot screen has given way to the deck."""
        def ready(state):
            return state['backlight'] > 0 and state['panel_on'] and any(
                t['name'] == 'ad_usb_console' and t['running'] for t in state.get('tasks', []))
        state = self.wait_for(ready, timeout, 'the panel to light up and its console to start')
        deadline = time.time() + timeout
        while time.time() < deadline:
            if json.loads(self.ui_text().get('text') or '{}').get('screen') not in (None, 'boot'):
                if any(i.get('clickable') and i['depth'] for i in self.ui_tree()):
                    return state
            self.sleep(50)
        raise TimeoutError(f'the boot screen stayed up for {timeout} s; visible text: {self.texts()}')

    def wait_for(self, predicate, timeout=10, what='a condition'):
        deadline = time.time() + timeout
        state = None
        while time.time() < deadline:
            state = self.state()
            if predicate(state):
                return state
            if self.frozen:
                self.advance(20)
            else:
                time.sleep(0.02)
        raise TimeoutError(f'waited {timeout} s for {what}; last state: {json.dumps(state)[:600]}')

    def state(self):
        return self.ctl('state')['state']

    def stats(self, reset=False):
        return self.ctl('stats', reset=reset)['stats']

    def reset_counters(self):
        self.ctl('reset_counters')

    def ui_text(self):
        return self.ctl('ui_text')['ui']

    def ui_tree(self, all=False):
        """Every LVGL object on screen: type, parent index, box [x1, y1, x2, y2] in landscape pixels, text, flags."""
        return self.ctl('ui_tree', all=all)['tree']

    def find(self, text, tree=None):
        """The box of the clickable thing showing `text` (a label in it, exact match), or None."""
        tree = tree or self.ui_tree()
        for item in tree:
            if item.get('text') != text:
                continue
            index = tree.index(item)
            while index >= 0 and not tree[index].get('clickable'):
                index = tree[index]['parent']
            return (tree[index] if index >= 0 else item)['box']
        return None

    def tap_text(self, text, **kw):
        box = self.find(text)
        if box is None:
            raise LookupError(f'nothing on screen says {text!r}; visible text: {self.texts()}')
        self.tap(*center(box), **kw)

    def texts(self):
        return [item['text'] for item in self.ui_tree() if item.get('text')]

    def fault(self, name, count=1):
        self.ctl('fault', name=name, count=count)

    def restart(self):
        n = len(self.boots)
        self.ctl('restart')
        self._wait_boot_count(n + 1)

    def panic(self):
        n = len(self.boots)
        self.ctl('panic')
        self._wait_boot_count(n + 1)

    def power_cut(self):
        n = len(self.boots)
        self.ctl('power_cut')
        self._wait_boot_count(n + 1)

    def _wait_boot_count(self, count, timeout=10):
        deadline = time.time() + timeout
        while len(self.boots) < count and time.time() < deadline:
            time.sleep(0.02)
        self.wait_ready(timeout)

    def trace(self, event=None, boot=None):
        """trace.jsonl as dicts; `boot` = 1-based boot number, -1 for the current one."""
        boots, current = [], []
        for line in (self.dir / 'trace.jsonl').read_text().splitlines():
            item = json.loads(line)
            if item['ev'] == 'boot' and current:
                boots.append(current)
                current = []
            current.append(item)
        boots.append(current)
        items = boots[boot - 1 if boot and boot > 0 else -1] if boot else [i for b in boots for i in b]
        return [i for i in items if event is None or i['ev'] == event]

    # ------------------------------------------------------------------------------------------------ time
    def advance(self, ms):
        """Moves the panel's clock (in frozen mode the only way it moves; otherwise a jump)."""
        self.ctl('clock', advance_ms=ms)

    _settle_frames = False

    @contextmanager
    def frame_steps(self):
        """Step the panel clock while drawing a gesture. Resume real time before serial requests."""
        previous = self._settle_frames
        self.ctl('clock', freeze=True)
        self._settle_frames = True
        try:
            yield
        finally:
            self._settle_frames = previous
            self.ctl('clock', freeze=self.frozen or previous)

    def sleep(self, ms):
        """Lets `ms` of panel time pass, in either clock mode."""
        if self._settle_frames:
            while ms > 0:
                step = min(10, ms)
                self.advance(step)
                if not self.ctl('settle')['ok']:
                    raise TimeoutError('LVGL did not finish the frame')
                ms -= step
        elif self.frozen:
            step = 10
            for _ in range(int(ms // step)):
                self.advance(step)
                time.sleep(0.001)
        else:
            time.sleep(ms / 1000.0 / float(self._env.get('SIM_SPEED', 1)))

    def wait_idle(self, quiet_ms=250, timeout=10):
        """Until nothing has been drawn for `quiet_ms` of panel time (animations finished)."""
        deadline = time.time() + timeout
        last = self.stats()['frames_total']
        quiet = 0
        while time.time() < deadline:
            self.sleep(50)
            now = self.stats()['frames_total']
            quiet = quiet + 50 if now == last else 0
            last = now
            if quiet >= quiet_ms:
                return
        raise TimeoutError(f'the screen kept redrawing for {timeout} s')

    def settled(self, quiet_ms=400, timeout=5):
        """wait_idle for a picture: False when the screen is still moving, which some screens always are."""
        try:
            self.wait_idle(quiet_ms, timeout)
            return True
        except TimeoutError:
            return False

    # ------------------------------------------------------------------------------------------------ touch
    def to_raw(self, x, y):
        """A landscape UI point to the raw GT9271 point on the portrait panel (tests/native/test_ui.cpp's math)."""
        if self.rotation == 90:
            return [int(y), int(W - 1 - x)]
        if self.rotation == 270:
            return [int(H - 1 - y), int(x)]
        return [int(x), int(y)]

    def touch(self, *points, raw=False):
        """Fingers down at these points (landscape unless raw); touch() lifts every finger."""
        self.ctl('touch', points=[list(p) if raw else self.to_raw(*p) for p in points])

    def tap(self, x, y, hold_ms=80):
        self.touch((x, y))
        self.sleep(hold_ms)
        self.touch()
        self.sleep(30)

    def swipe(self, x1, y1, x2, y2, ms=180, steps=12, fingers=1, spacing=120):
        """A finger (or `fingers` side by side, `spacing` px apart) moving from (x1, y1) to (x2, y2)."""
        for i in range(steps + 1):
            f = i / steps
            x, y = x1 + (x2 - x1) * f, y1 + (y2 - y1) * f
            self.touch(*[(x, y + k * spacing) for k in range(fingers)])
            self.sleep(ms / steps)
        self.touch()
        self.sleep(30)

    # ------------------------------------------------------------------------------------------------ pixels
    def screenshot(self, path=None, raw=False):
        """What the glass shows, as a PIL image: landscape 1280 x 800, or the portrait frame buffer with raw=True."""
        from PIL import Image
        dump = self.dir / 'fb.rgb565'
        reply = self.ctl('screenshot', path=str(dump))
        if not reply.get('ok'):
            raise RuntimeError(reply)
        data = dump.read_bytes()
        # Pillow truncates when it widens 5 and 6 bits to 8; the tables round instead.
        image = Image.frombytes('RGB', (PANEL_W, PANEL_H), data, 'raw', 'BGR;16').point(WIDEN_5 + WIDEN_6 + WIDEN_5)
        if not raw:
            image = image.transpose(Image.Transpose.ROTATE_270 if self.rotation == 90 else Image.Transpose.ROTATE_90)
        if path:
            Path(path).parent.mkdir(parents=True, exist_ok=True)
            image.save(path)
        return image


# ------------------------------------------------------------------------------------------- what a host sends
HEARTBEAT = '{"cmd":"get_info","heartbeat":true}'  # every second; without it the panel refuses key presses


def layout_lines(body, step=0):
    """The lines that send a page of keys, or with step -1 or +1 the page kept ahead on that side."""
    payload = json.dumps(body, separators=(',', ':'))
    return [f'AD_CFG_BEGIN {step:+d}' if step else 'AD_CFG_BEGIN',
            *('AD_CFG_DATA ' + payload[i:i + 380] for i in range(0, len(payload), 380)), 'AD_CFG_END']


def center(box):
    return (box[0] + box[2]) / 2, (box[1] + box[3]) / 2


# ---------------------------------------------------------------------------------------------------- command line
def _attach(directory):
    """A VirtualPanel-like handle on a panel another process runs (`run`): control only."""
    panel = VirtualPanel.__new__(VirtualPanel)
    panel.dir = Path(directory).resolve()
    panel.control_name = (panel.dir / 'control.name').read_text().strip()
    panel._ctl, panel._ctl_lock, panel.failed, panel.frozen = None, threading.Lock(), None, False
    panel._env = {}
    panel.boots = []
    panel._rotation = None
    return panel


def patch_serial_for_pty():
    """pyserial raises on DTR/RTS changes on a pseudo-terminal, which has no modem lines; the CH343 has them, and the
    host lowers both on purpose. Make those calls no-ops so host scripts written for the board run unchanged."""
    import serial.serialposix as posix
    for name in ('_update_dtr_state', '_update_rts_state'):
        original = getattr(posix.Serial, name)

        def safe(self, _original=original):
            try:
                _original(self)
            except OSError:
                pass
        setattr(posix.Serial, name, safe)


def run_host_script(script, *args):
    """Runs a host-side script (e.g. tests/hardware_smoke.py) in this process with pty-safe pyserial."""
    import runpy
    patch_serial_for_pty()
    sys.argv = [str(script), *args]
    runpy.run_path(str(script), run_name='__main__')


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    sub = parser.add_subparsers(dest='command', required=True)
    run = sub.add_parser('run', help='run a virtual panel until Ctrl+C')
    run.add_argument('--dir', default=str(ROOT / 'build' / 'vp'))
    run.add_argument('--frozen', action='store_true', help='the clock moves only with `ctl clock advance_ms=...`')
    run.add_argument('--speed', type=float)
    run.add_argument('--fault', action='append', default=[])
    run.add_argument('--latency-ms', type=float, default=0)
    run.add_argument('--fresh', action='store_true', help='erase its flash first')
    host = sub.add_parser('host-script', help='run a board script (hardware_smoke.py ...) against a virtual port')
    host.add_argument('script')
    host.add_argument('args', nargs=argparse.REMAINDER)
    for name in ('ctl', 'shot', 'tap', 'swipe'):
        p = sub.add_parser(name)
        p.add_argument('--dir', default=str(ROOT / 'build' / 'vp'))
        p.add_argument('args', nargs='*')
    args = parser.parse_args(argv)
    if args.command == 'run':
        if args.fresh:
            shutil.rmtree(args.dir, ignore_errors=True)
        panel = VirtualPanel(workdir=args.dir, frozen=args.frozen, speed=args.speed, faults=args.fault,
                             latency_ms=args.latency_ms)
        panel.start()
        print(json.dumps({'port': panel.port, 'dir': str(panel.dir), 'control': panel.control_name}), flush=True)
        try:
            while not panel.failed:
                time.sleep(0.5)
            print(json.dumps({'failed': panel.failed}), flush=True)
        except KeyboardInterrupt:
            pass
        finally:
            panel.stop()
        return 0
    if args.command == 'host-script':
        run_host_script(args.script, *args.args)
        return 0
    panel = _attach(args.dir)
    if args.command == 'ctl':
        cmd, *pairs = args.args or ['state']
        fields = {}
        for pair in pairs:
            key, _, value = pair.partition('=')
            try:
                fields[key] = json.loads(value)
            except ValueError:
                fields[key] = value
        print(json.dumps(panel.ctl(cmd, **fields), indent=1))
    elif args.command == 'shot':
        out = args.args[0] if args.args else 'build/vp-shot.png'
        panel.screenshot(out)
        print(out)
    elif args.command == 'tap':
        panel.tap(float(args.args[0]), float(args.args[1]))
    elif args.command == 'swipe':
        x1, y1, x2, y2 = map(float, args.args[:4])
        fingers = int(args.args[4]) if len(args.args) > 4 else 1
        panel.swipe(x1, y1, x2, y2, fingers=fingers)
    return 0


if __name__ == '__main__':
    sys.exit(main())
