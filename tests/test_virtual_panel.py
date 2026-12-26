"""End-to-end tests on the virtual panel: the real firmware (esp/main) on this PC, behind a pseudo-terminal.

Build it first with `.local/devenv/dev sim-build`; without build/sim/virtual_panel these tests are skipped. Each test
starts its own panel with fresh flash, so they do not depend on each other. See docs/TESTING.md.
"""
import json
import os
import random
import subprocess
import sys
import time
import unittest

from repo import ROOT

if sys.platform == 'linux':
    import virtual_panel as vp
    EXE = vp.find_exe()
else:  # ptys and abstract sockets: the virtual panel is Linux only
    vp = EXE = None

needs_panel = unittest.skipUnless(EXE, 'build/sim/virtual_panel is missing (run `.local/devenv/dev sim-build`)')


class Link:
    """The host's side of the USB serial line, read line by line (a minimal PanelSerial)."""

    def __init__(self, panel):
        import serial
        self.ser = serial.Serial(panel.port, 921600, timeout=0.05)
        self.buffer = b''
        self.lines = []

    def close(self):
        self.ser.close()

    def send(self, line):
        self.ser.write(line.encode() + b'\n')

    def _pump(self):
        self.buffer += self.ser.read(65536)
        while b'\n' in self.buffer:
            line, _, self.buffer = self.buffer.partition(b'\n')
            self.lines.append(line.decode('utf-8', 'replace').strip())

    def wait(self, predicate, seconds=5, what='a line'):
        """The first unread line that matches (str prefix or callable); earlier lines are consumed."""
        test = predicate if callable(predicate) else (lambda text: text.startswith(predicate))
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            self._pump()
            while self.lines:
                line = self.lines.pop(0)
                if test(line):
                    return line
            time.sleep(0.01)
        raise TimeoutError(f'no {what} within {seconds} s')

    def json(self, kind, seconds=5):
        def match(text):
            try:
                return json.loads(text).get('type') == kind
            except (ValueError, AttributeError):
                return False
        return json.loads(self.wait(match, seconds, f'{kind!r} message'))

    def request(self, line, prefix, seconds=5):
        self.send(line)
        return self.wait(prefix, seconds, f'answer to {line[:40]!r}')

    def info(self):
        self.send('{"cmd":"get_info"}')
        return self.json('info')

    def heartbeat(self):
        """What the host sends every second: without it the panel refuses key presses (red flash, nothing sent)."""
        self.send(vp.HEARTBEAT)
        self.json('info')

    def layout(self, buttons, grid=(7, 4), page=None, step=0, of=None):
        """A page of keys, or with step -1 or +1 the page kept ahead that way (buttons None: there is none) beside `of`."""
        body = {'none': True} if buttons is None else dict({'grid': list(grid), 'buttons': buttons}, **({'page': page} if page else {}))
        if of:
            body['of'] = of
        for line in vp.layout_lines(body, step):
            self.send(line)
        return self.wait('AD_CFG_END', 5, 'layout answer')


# The keys only: the rail's scaled icons can differ by one colour step between a partial and a whole redraw, with or
# without pages ahead.
KEYS_AREA = (132, 76, 1252, 782)


class PanelCase(unittest.TestCase):
    panel_options = {}

    def setUp(self):
        self.panel = vp.VirtualPanel(**self.panel_options)
        self.panel.start()
        self.panel.wait_booted(20)
        self.link = Link(self.panel)
        self.addCleanup(self._finish)

    def _finish(self):
        self.link.close()
        result = getattr(self, '_result', None)
        failed = result is None or len(result.failures) + len(result.errors) > self._failures_before
        if failed:
            self.panel.stop()
            print(f'\nvirtual panel logs kept in {self.panel.dir}', file=sys.stderr)
        else:
            self.panel.cleanup()

    def run(self, result=None):
        self._result = result
        if result is not None:
            self._failures_before = len(result.failures) + len(result.errors)
        return super().run(result)

    def reboot(self):
        self.panel.restart()
        self.panel.wait_booted()

    def shown(self):
        """What the panel says it shows: its screen, view and texts."""
        return json.loads(self.panel.ui_text()['text'])

    def wait_view(self, name):
        self.panel.wait_for(lambda _: self.shown()['view'] == name, 3, f'{name} view')

    def pixels(self, area):
        return self.panel.screenshot().crop(area).tobytes()

    def picture_copies(self):
        """How often a screen was shown from its ready picture instead of drawn."""
        return self.panel.state()['counters'].get('dma2d_picture_copies', 0)

    def assertAnswer(self, line, answer):
        """The panel answers a line with the line's own command and `answer`."""
        command = line.split(' ')[0]
        self.assertEqual(self.link.request(line, command + ' '), f'{command} {answer}')

    def assertNothing(self, kind, seconds):
        """No message of this kind comes for that long."""
        with self.assertRaises(TimeoutError):
            self.link.json(kind, seconds=seconds)

    def assertAlive(self, boots=1):
        """The panel answers and has not restarted: one boot, and no crash in stderr."""
        self.assertEqual(len(self.panel.boots), boots, f'restarts: {self.panel.boots}')
        self.assertEqual(self.link.info()['boardId'], 'tessera-p4-ws10')
        self.assertNotIn('PANIC', (self.panel.dir / 'stderr.log').read_text())


@needs_panel
class BringUp(PanelCase):
    def test_power_on_order_matches_the_board(self):
        events = [item['ev'] for item in self.panel.trace(boot=-1)]
        order = ['i2c_bus', 'ldo', 'dsi_bus', 'dbi_io', 'jd9365', 'panel_reset', 'panel_init', 'panel_on',
                 'ppa_client', 'dpi_callbacks', 'gt911_probe', 'lvgl_touch']
        positions = [events.index(name) for name in order]
        self.assertEqual(positions, sorted(positions), f'bring-up order: {events}')
        self.assertNotIn('jd9365_error', events)
        ldo = self.panel.trace('ldo', boot=-1)[0]
        self.assertEqual((ldo['channel'], ldo['mv']), (3, 2500))  # the DSI PHY's supply (docs/WS10.md)

    def test_screen_mcu_power_and_backlight_registers(self):
        writes = [(w['reg'], w['value']) for w in self.panel.trace('i2c_write', boot=-1) if w['addr'] == 0x45]
        self.assertEqual(writes[:4], [(0x95, 0x11), (0x95, 0x17), (0x96, 0x00), (0x96, 0xFF)])
        # Dark until the first frame is drawn, then lit: no flash of garbage on the glass.
        self.assertEqual(writes[4], (0x96, 0))
        self.assertGreater(writes[-1][1], 0)

    def test_display_timing_and_link_budget(self):
        dsi = self.panel.state()['dsi']
        self.assertEqual((dsi['lanes'], dsi['lane_mbps']), (2, 1500))
        # Waveshare's "60 Hz" timing really scans at 68.66 Hz; Tessera stretches the vertical blanking to 60.0 Hz.
        self.assertAlmostEqual(dsi['refresh_hz'], 60.0, delta=0.1)
        self.assertLess(dsi['load'], 0.8, 'DSI lanes near saturation')

    def test_the_console_outranks_drawing(self):
        """The console task sends key presses to the PC. On the board it shares core 0 with LVGL's task and drawing
        threads; below them, a press waited for the whole frame that draws the pressed key."""
        tasks = {t['name']: t for t in self.panel.state()['tasks']}
        lvgl = self.panel.trace('lvgl_port', boot=-1)[0]['prio']
        self.assertGreater(tasks['ad_usb_console']['prio'], lvgl)
        self.assertGreater(lvgl, 3, 'LVGL drawing threads run at CONFIG_LV_DRAW_THREAD_PRIO 3')

    def test_draw_buffers_are_64_line_stripes(self):
        """Two 64-line stripes (fewer passes over the widgets, 128-byte rows in the frame buffer). The virtual panel
        does not model internal RAM, so the 48 and 32-line fallbacks only run on a board that is short of it."""
        display = self.panel.state()['display']
        self.assertTrue(display['double_buffer'])
        self.assertEqual(display['draw_buffer_px'], 1280 * 64)

    def test_get_info(self):
        info = self.link.info()
        self.assertEqual(info['boardId'], 'tessera-p4-ws10')
        self.assertEqual(info['protocol'], 6)
        self.assertEqual((info['wifi']['state'], info['link'], info['devices'], info['linkPort']), ('off', 'usb', 0, 5747))
        self.assertEqual((info['cols'], info['rows'], info['w'], info['h']), (7, 4, 1280, 800))
        self.assertEqual(info['reset'], 'poweron')

    def test_host_handshake_with_the_real_panel_serial(self):
        import panel_serial
        self.link.close()
        port = panel_serial.PanelSerial(self.panel.port, log=lambda *a: None, baud=921600)
        try:
            self.assertEqual(port.info['boardId'], 'tessera-p4-ws10')
            self.assertEqual((port.grid.cols, port.grid.rows), (7, 4))
        finally:
            port.close()
        self.link = Link(self.panel)

    def test_hardware_smoke_script_passes(self):
        """tests/hardware_smoke.py, written for the board, unchanged."""
        self.link.close()
        run = subprocess.run([sys.executable, str(ROOT / 'tests/virtual_panel.py'), 'host-script', str(ROOT / 'tests/hardware_smoke.py'),
                              '--port', self.panel.port, '--soak-seconds', '2'],
                             cwd=ROOT, capture_output=True, text=True, timeout=120)
        self.link = Link(self.panel)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertIn('Hardware passed', run.stdout)


@needs_panel
class Touch(PanelCase):
    def setUp(self):
        super().setUp()
        self.link.heartbeat()

    def test_without_a_host_a_tap_sends_nothing(self):
        self.panel.advance(4000)  # longer than the panel waits for a heartbeat (HostTimeoutMs)
        self.panel.tap_text('Build')
        self.assertNothing('deck_event', seconds=0.5)

    def test_tap_sends_a_deck_event(self):
        self.panel.stats(reset=True)
        self.panel.tap_text('Build')
        event = self.link.json('deck_event')
        self.assertEqual(event['label'], 'Build')
        latency = self.panel.stats()['touch_to_frame_us']
        self.assertGreater(latency['n'], 0, 'the press was never drawn')

    def test_frames_are_paced_by_the_panel(self):
        """Frames start right after an end of scan, at most one a scan (frame_pipe.c, pacing), instead of on LVGL's
        15 ms timer, which drifts against the scan and makes motion uneven. The key's green "done" fade (200 ms) is the
        motion measured."""
        self.panel.tap_text('Build')
        event = self.link.json('deck_event')
        self.panel.stats(reset=True)
        self.link.send(f'AD_FEEDBACK ok {event["button"]}')
        self.panel.sleep(300)
        stats = self.panel.stats()
        self.assertGreater(stats['frames'], 8, stats)
        self.assertLessEqual(stats['frames'], stats['scans'] + 1, stats)
        # A free-running timer would start frames anywhere in the scan (median about half a scan, ~7 ms).
        self.assertLess(stats['start_after_scan_us']['p50'], 3000, stats)

    def test_a_tap_after_a_new_screen_does_not_wait_for_a_copy(self):
        """A new screen leaves the back frame buffer owing most of the 2 MB. frame_pipe.c copies it while the deck is
        idle, so the next small change (a tap) only copies around its own key (on the board the whole copy costs the
        PPA tens of milliseconds, which the first tap after a page change used to wait for)."""
        self.link.send('AD_VIEW mixer')
        self.panel.sleep(400)
        self.link.send('AD_VIEW keys')
        self.panel.sleep(600)
        self.panel.reset_counters()
        self.panel.tap_text('Build')
        self.link.json('deck_event')
        self.panel.sleep(100)
        counters = self.panel.state()['counters']
        self.assertGreater(counters.get('flush_pixels', 0), 0, counters)
        key_px = (1280 // 7) * (800 // 4)
        self.assertLess(counters.get('fb_sync_pixels_in_frame', 0), 4 * key_px, counters)

    def test_every_key_on_the_page_reports_its_own_label(self):
        tree = self.panel.ui_tree()
        labels = ['Build', 'Run', 'Test', 'Deploy', 'Git', 'Sync', 'Pause', 'Stop', 'Log', 'Alert', 'Clean', 'Home']
        for label in labels:
            self.link.heartbeat()
            box = self.panel.find(label, tree)
            self.panel.tap((box[0] + box[2]) / 2, (box[1] + box[3]) / 2)
            self.assertEqual(self.link.json('deck_event')['label'], label)

    def test_a_touch_on_the_dimmed_panel_wakes_it_without_a_press(self):
        self.assertAnswer('AD_DISPLAY_DIM 5', 'OK 5')
        dimmed = self.panel.state()['backlight']
        self.panel.tap_text('Build')
        self.link.json('wake')
        lit = self.panel.wait_for(lambda s: s['backlight'] > dimmed, 3, 'the backlight to come back')
        self.assertGreater(lit['backlight'], dimmed)
        self.assertNothing('deck_event', seconds=0.5)  # the waking touch is not a key press

    def test_touches_outside_the_glass_are_ignored(self):
        self.panel.touch((-50, -50), raw=True)
        self.panel.touch()
        self.panel.touch((5000, 5000), raw=True)
        self.panel.touch()
        self.assertAlive()


@needs_panel
class Swipes(PanelCase):
    """Sideways swipes on the keys: one finger asks for the next or previous page, two fingers for the next or previous
    profile, a swipe right in a folder is Back. The host moves; the panel only asks, and never at the ends."""

    def setUp(self):
        super().setUp()
        self.link.heartbeat()

    def context(self, **place):
        body = dict({'profile': 'main', 'page': 'two', 'canBack': False}, **place)
        self.assertAnswer('AD_CONTEXT ' + json.dumps(body), 'OK')
        self.panel.sleep(100)

    def nav(self, seconds=2):
        return self.link.json('nav', seconds=seconds)

    def no_nav(self):
        self.assertNothing('nav', seconds=0.5)

    def test_one_finger_moves_along_the_pages_and_presses_nothing(self):
        self.context(pageNo=2, pages=3, profileNo=1, profiles=2)
        self.panel.swipe(900, 400, 500, 400)
        self.assertEqual(self.nav(), {'type': 'nav', 'do': 'page', 'step': 1})
        self.link.heartbeat()
        self.panel.swipe(500, 400, 900, 400)
        self.assertEqual(self.nav(), {'type': 'nav', 'do': 'page', 'step': -1})
        self.assertNothing('deck_event', seconds=0.3)

    def test_the_last_page_asks_for_nothing_further(self):
        self.context(pageNo=3, pages=3)
        self.panel.swipe(900, 400, 500, 400)
        self.no_nav()
        self.assertAlive()

    def test_two_fingers_move_along_the_profiles(self):
        self.context(pageNo=1, pages=1, profileNo=1, profiles=3)
        self.panel.swipe(900, 300, 500, 300, fingers=2)
        self.assertEqual(self.nav(), {'type': 'nav', 'do': 'profile', 'step': 1})
        self.link.heartbeat()
        self.panel.swipe(500, 300, 900, 300, fingers=2)  # the first profile: nothing before it
        self.no_nav()

    def test_lifting_one_of_two_resting_fingers_is_not_a_swipe(self):
        """The GT9271 lists only the fingers that are down, so when the first comes up LVGL's point jumps to the other."""
        self.context(pageNo=1, pages=3, profileNo=1, profiles=3)
        self.panel.touch((500, 300), (900, 300))
        self.panel.sleep(150)
        self.panel.touch((900, 300))
        self.panel.sleep(150)
        self.panel.touch()
        self.no_nav()
        self.assertNothing('deck_event', seconds=0.3)

    def test_the_new_profile_shows_its_name_for_a_second(self):
        self.context(pageNo=1, pages=1, profileNo=1, profiles=2)
        self.panel.swipe(900, 300, 500, 300, fingers=2)
        self.nav()
        self.context(profile='coding', page='main', pageNo=1, pages=1, profileNo=2, profiles=2)
        tree = self.panel.ui_tree()
        self.assertEqual(sum(1 for item in tree if item.get('text') == 'Coding'), 2, 'the chip and the toast')
        self.panel.advance(1200)
        self.panel.sleep(100)
        self.assertEqual(sum(1 for item in self.panel.ui_tree() if item.get('text') == 'Coding'), 1, 'the toast stayed')

    def test_in_a_folder_a_swipe_right_is_back_and_left_does_nothing(self):
        self.context(canBack=True, profileNo=1, profiles=2)
        self.panel.swipe(900, 400, 500, 400)
        self.no_nav()
        self.panel.swipe(500, 400, 900, 400)
        self.assertEqual(self.nav()['do'], 'back')

    def test_a_locked_panel_asks_for_nothing(self):
        self.context(pageNo=1, pages=3)
        self.assertAnswer('AD_PANEL_LOCK 1', 'OK 1')
        self.panel.swipe(900, 400, 500, 400)
        self.no_nav()


def keys(*labels):
    return [{'id': n + 1, 'label': label, 'icon': 'ok', 'color': '#35D07F'} for n, label in enumerate(labels)]


@needs_panel
class PagesAhead(PanelCase):
    """The host sends the pages either side ahead; a swipe then slides the next page in under the finger and shows it
    without waiting for the host, which hears of it afterwards. What lands must be exactly what a full redraw shows."""

    def setUp(self):
        super().setUp()
        self.link.heartbeat()
        self.assertEqual(self.link.info().get('ahead'), 1)
        self.show('two', keys('Build', 'Run', 'Test'), page_no=2)
        self.assertEqual(self.link.layout(keys('Alpha', 'Beta'), page='one', step=-1, of='two'), 'AD_CFG_END OK 2')
        self.assertEqual(self.link.layout(keys('Gamma', 'Delta', 'Omega'), page='three', step=1, of='two'), 'AD_CFG_END OK 3')
        self.panel.sleep(800)  # built and drawn ahead while nothing happens

    def show(self, page, buttons, page_no):
        self.assertTrue(self.link.layout(buttons, page=page).startswith('AD_CFG_END OK'))
        body = {'profile': 'main', 'page': page, 'canBack': False, 'pageNo': page_no, 'pages': 3, 'profileNo': 1, 'profiles': 1}
        self.assertAnswer('AD_CONTEXT ' + json.dumps(body), 'OK')

    def labels(self):
        return {item.get('text') for item in self.panel.ui_tree()}

    def test_a_swipe_shows_the_next_page_before_the_host_answers(self):
        self.panel.swipe(900, 400, 500, 400)
        self.assertEqual(self.link.json('nav'), {'type': 'nav', 'do': 'page', 'step': 1})
        self.panel.sleep(500)
        shown = self.labels()
        self.assertTrue({'Gamma', 'Delta', 'Omega', 'Three'} <= shown, shown)
        self.assertFalse({'Build', 'Run'} & shown, shown)
        # The page left, sent before the host heard of the swipe, does not take the panel back.
        self.show('two', keys('Build', 'Run', 'Test'), page_no=2)
        self.panel.sleep(200)  # within the 2 s a late push of the page left is dropped
        self.assertIn('Gamma', self.labels())
        landed = self.pixels(KEYS_AREA)
        self.panel.ctl('draw_path', turned=True)  # the whole screen drawn again
        self.panel.sleep(300)
        self.assertEqual(landed, self.pixels(KEYS_AREA), 'the page that slid in differs from the page drawn whole')
        self.assertNothing('deck_event', seconds=0.3)
        # Pages ahead sent for the page left, crossing the swipe on the link, are dropped: back still goes to 'two'.
        self.assertEqual(self.link.layout(keys('Wrong'), page='one', step=-1, of='two'), 'AD_CFG_END OK 0')
        # The host's own push of the new page changes nothing; a key on it reports its own label.
        self.show('three', keys('Gamma', 'Delta', 'Omega'), page_no=3)
        self.link.heartbeat()
        self.panel.tap_text('Delta')
        self.assertEqual(self.link.json('deck_event')['label'], 'Delta')
        # Back the other way: the page left was kept, no host needed.
        self.link.heartbeat()
        self.panel.swipe(500, 400, 900, 400)
        self.assertEqual(self.link.json('nav'), {'type': 'nav', 'do': 'page', 'step': -1})
        self.panel.sleep(500)
        self.assertTrue({'Build', 'Run', 'Two'} <= self.labels())
        self.assertAlive()

    def test_last_row_stays_still_and_cannot_turn_the_page(self):
        bottom = (132, 616, 1252, 780)
        self.show('two', keys(*[f'Key {n}' for n in range(28)]), page_no=2)
        self.link.layout(keys('Gamma'), page='three', step=1, of='two')
        self.panel.sleep(900)
        self.link.heartbeat()
        with self.panel.frame_steps():
            self.panel.swipe(980, 690, 350, 690)
            self.panel.sleep(400)
            self.assertIn('Key 0', self.labels())
            before = self.pixels(bottom)
            self.panel.touch((910, 400))
            self.panel.sleep(50)  # sample the initial press before measuring the drag distance
            for x in range(890, 599, -20):
                self.panel.sleep(16)
                self.panel.touch((x, 400))
            self.panel.sleep(180)
            self.assertEqual(before, self.pixels(bottom))
            self.panel.touch()
            self.panel.sleep(500)
        self.assertIn('Gamma', self.labels())

    def test_a_swipe_frame_put_together_from_the_pictures_is_the_one_lvgl_draws(self):
        copies = self.picture_copies()
        with self.panel.frame_steps():
            self.panel.touch((900, 400))
            self.panel.sleep(50)  # sample the initial press before measuring the drag distance
            for x in range(880, 599, -20):  # held a third of the way: both pages and the gap between them show
                self.panel.sleep(16)
                self.panel.touch((x, 400))
            self.panel.sleep(300)
            glided = self.pixels(KEYS_AREA)
            self.assertGreater(self.picture_copies(), copies, 'the swipe was not put together from the pictures')
            self.panel.ctl('glide', on=False)
            self.panel.touch((620, 400))  # moved: drawn again, by LVGL this time
            self.panel.sleep(100)
            self.panel.touch((600, 400))
            self.panel.sleep(300)
            drawn = self.pixels(KEYS_AREA)
            self.panel.ctl('glide', on=True)
            self.panel.touch()
            self.panel.sleep(500)
        self.assertEqual(glided, drawn, 'the frame put together from the pictures differs from the one LVGL draws')
        self.assertAlive()

    def test_the_keys_coming_back_from_a_picture_are_the_ones_lvgl_draws(self):
        self.panel.sleep(400)  # the shown page's picture is taken once it has been quiet for a moment
        copies = self.picture_copies()
        self.link.send('AD_VIEW mixer')
        self.panel.sleep(300)
        self.link.send('AD_VIEW keys')
        self.panel.sleep(300)
        shown = self.pixels(KEYS_AREA)
        self.assertGreater(self.picture_copies(), copies, 'the keys were not shown from their picture')
        self.panel.ctl('glide', on=False)
        self.link.send('AD_VIEW mixer')
        self.panel.sleep(300)
        self.link.send('AD_VIEW keys')
        self.panel.sleep(300)
        drawn = self.pixels(KEYS_AREA)
        self.panel.ctl('glide', on=True)
        self.assertEqual(shown, drawn, 'the keys shown from their picture differ from the ones LVGL draws')
        self.assertAlive()

    def test_a_short_drag_comes_back(self):
        self.panel.touch((900, 400))
        for x in range(880, 760, -20):
            self.panel.sleep(16)
            self.panel.touch((x, 400))
        self.panel.sleep(400)  # a pause: no flick
        self.panel.touch()
        self.panel.sleep(500)
        self.assertNothing('nav', seconds=0.3)
        self.assertTrue({'Build', 'Run', 'Two'} <= self.labels())
        self.assertNothing('deck_event', seconds=0.3)
        self.assertAlive()

    def test_with_nothing_ahead_the_swipe_waits_for_the_host_as_before(self):
        self.assertEqual(self.link.layout(None, step=1), 'AD_CFG_END OK 0')
        self.panel.sleep(200)
        self.panel.swipe(900, 400, 500, 400)
        self.assertEqual(self.link.json('nav'), {'type': 'nav', 'do': 'page', 'step': 1})
        self.panel.sleep(300)
        self.assertIn('Build', self.labels())

    def test_another_page_from_the_host_drops_the_pages_ahead(self):
        self.show('settings', keys('Wifi'), page_no=3)
        self.panel.sleep(300)
        self.panel.swipe(500, 400, 900, 400)
        self.assertEqual(self.link.json('nav')['step'], -1)
        self.panel.sleep(300)
        self.assertIn('Wifi', self.labels())  # not the page kept ahead of 'two'


@needs_panel
class TouchAt0x14(PanelCase):
    panel_options = {'touch_addr': 0x14}

    def test_the_other_gt9271_address_works(self):
        self.assertEqual(self.panel.state()['touch_address'], 0x14)
        self.link.heartbeat()
        self.panel.tap_text('Run')
        self.assertEqual(self.link.json('deck_event')['label'], 'Run')


@needs_panel
class NoTouchController(PanelCase):
    panel_options = {'touch_addr': 'none'}

    def test_the_panel_still_boots_and_answers(self):
        self.assertAlive()


@needs_panel
class Display(PanelCase):
    def test_brightness_and_dim_commands(self):
        for line, answer in [('AD_BRIGHTNESS 50', 'AD_BRIGHTNESS OK 50'), ('AD_BRIGHTNESS 0', 'AD_BRIGHTNESS INVALID'),
                             ('AD_BRIGHTNESS abc', 'AD_BRIGHTNESS INVALID'), ('AD_DISPLAY_DIM 101', 'AD_DISPLAY_DIM INVALID')]:
            self.assertEqual(self.link.request(line, line.split()[0] + ' '), answer)
        # Wait for the ~300 ms smooth fade to finish at gamma 2.2(50%) == 55.
        half = self.panel.wait_for(lambda s: s['backlight'] == 55, 3, '50% gamma fade')['backlight']
        self.link.request('AD_BRIGHTNESS 100', 'AD_BRIGHTNESS ')
        full = self.panel.wait_for(lambda s: s['backlight'] == 255, 3, '100% gamma fade')['backlight']
        self.assertGreater(full, half)
        # AD_DISPLAY_DIM 0 is immediate (safe for panel-test instant dark).
        self.assertAnswer('AD_DISPLAY_DIM 0', 'OK 0')
        self.assertEqual(self.panel.state()['backlight'], 0)

    def test_brightness_survives_a_restart(self):
        self.link.request('AD_BRIGHTNESS 40', 'AD_BRIGHTNESS ')
        # Gamma 2.2(40%) == 34.
        level = self.panel.wait_for(lambda s: s['backlight'] == 34, 3, '40% gamma fade')['backlight']
        self.panel.sleep(3000)  # the firmware saves it a moment later, not on every step
        self.reboot()
        self.assertEqual(self.panel.state()['backlight'], level)

    def test_runtime_rotation_and_persistence(self):
        info = self.link.info()
        self.assertIn(info.get('rotation'), (90, 270))
        target = 270 if info['rotation'] == 90 else 90
        self.assertAnswer('AD_ROTATION 180', 'INVALID')
        self.assertAnswer(f'AD_ROTATION {target}', f'OK {target}')
        self.assertEqual(self.link.info()['rotation'], target)
        self.assertEqual(self.panel.state()['display']['rotation'], target)
        self.panel.sleep(200)
        self.assertEqual(self.panel.state()['counters'].get('tear_writes', 0), 0)
        # Touch coordinates transform cleanly after live rotation: tap key 1.
        self.link.heartbeat()
        self.assertEqual(self.link.layout([{'id': 1, 'label': 'RotKey', 'icon': 'ok'}]), 'AD_CFG_END OK 1')
        self.panel.wait_for(lambda _: 'RotKey' in self.panel.texts(), 3, 'RotKey shown')
        self.panel.tap(200, 160)
        event = self.link.json('deck_event')
        self.assertEqual(event['id'], 1)
        # Persists across restart.
        self.reboot()
        self.assertEqual(self.link.info()['rotation'], target)
        # Restore original rotation.
        orig = 90 if target == 270 else 270
        self.assertAnswer(f'AD_ROTATION {orig}', f'OK {orig}')

    def test_subscreen_back_swipe_and_mixer_fader_safety(self):
        self.link.heartbeat()
        # Status -> swipe right -> Keys.
        self.link.request('AD_VIEW status', 'AD_VIEW ')
        self.wait_view('status')
        self.panel.swipe(300, 400, 750, 400)
        self.wait_view('keys')
        # T3 list -> swipe right -> Keys.
        self.link.request('AD_VIEW t3', 'AD_VIEW ')
        self.wait_view('t3')
        self.panel.swipe(300, 400, 750, 400)
        self.wait_view('keys')
        # Mixer: dragging across a fader column MUST NOT trigger back-swipe; swiping in margin DOES.
        self.link.request('AD_MIXER {"faders":[{"id":"speaker","name":"Speaker","level":50,"color":"#58E09B"},'
                          '{"id":"discord","name":"Discord with a long name","level":40,"color":"#7C8CF8"}]}', 'AD_MIXER ')
        self.link.request('AD_VIEW mixer', 'AD_VIEW ')
        self.wait_view('mixer')
        # Two faders sit centered around x=692 (each 200px wide, gap 16px: ~484..684 and 700..900). Drag across left fader:
        self.panel.swipe(580, 350, 820, 350)
        self.panel.sleep(300)
        self.assertEqual(self.shown()['view'], 'mixer')
        # Swipe right starting in the left margin (x=150 -> x=420) returns to Keys:
        self.panel.swipe(150, 400, 420, 400)
        self.wait_view('keys')

    def test_dragging_brightness_does_not_wear_out_flash(self):
        for level in range(5, 101, 5):
            self.link.request(f'AD_BRIGHTNESS {level}', 'AD_BRIGHTNESS ')
        self.panel.sleep(3000)
        writes = len(self.panel.trace('nvs_set'))
        self.assertLessEqual(writes, 3, f'{writes} NVS writes for one drag')

    def test_screens_switch_and_the_panel_survives(self):
        self.link.send('AD_SCREEN ambient')
        self.panel.sleep(400)
        self.assertEqual(self.shown()['screen'], 'ambient')
        self.link.send('AD_SCREEN deck')
        self.panel.sleep(400)
        self.assertEqual(self.shown()['screen'], 'deck')
        for command in ['AD_VIEW t3', 'AD_VIEW agents', 'AD_VIEW keys', f'AD_TIME {time.strftime("%Y-%m-%dT%H:%M:%S")} 0']:
            self.link.send(command)
            self.panel.sleep(300)
        self.assertAnswer('AD_NOTIFY info 3 Build finished', 'OK')
        self.link.request('AD_NOTIFY alert 3 ' + 'x' * 300, 'AD_NOTIFY ')  # too long: OK (cut) or INVALID, never a crash
        self.assertAlive()


@needs_panel
class Persistence(PanelCase):
    BUTTONS = [{'id': 1, 'label': 'Alpha', 'icon': 'ok', 'color': '#35D07F'},
               {'id': 2, 'label': 'Beta é', 'icon': 'ok', 'color': '#FFA868'}]

    def push_and_wait_saved(self, buttons):
        self.assertTrue(self.link.layout(buttons).startswith('AD_CFG_END OK'))
        layout = self.panel.dir / 'store' / 'layout.json'
        deadline = time.time() + 10
        while time.time() < deadline and not (layout.exists() and b'Alpha' in layout.read_bytes()):
            self.panel.sleep(100)
        self.assertTrue(layout.exists(), 'the layout was never written to flash')

    def test_native_images_survive_restart(self):
        import struct
        import zlib
        for grid, size in [('6x3', 160), ('8x4', 104), ('7x4', 112)]:
            self.assertAnswer('AD_GRID ' + grid, 'OK ' + grid)
            info = self.link.info()
            self.assertEqual((info['imgSize'], info['imgBpp'], info['imgCache']), (size, 3, 16 << 20))
        name = 'im:0123456789ab'
        lookup = 'AD_IMG_HAS ' + name
        self.assertAnswer(lookup, 'MISS')
        runs = b''.join(bytes((min(255, 112*112-i), 0, 0, 255, 128)) for i in range(0, 112*112, 255))
        blob = b'ADI1' + bytes((112, 112, 1)) + struct.pack('<HI', 100, len(runs)) + runs
        self.link.send(f'AD_IMG_BEGIN {name} {len(blob)} {zlib.crc32(blob)}')
        self.link.send('AD_IMG_DATA 0 ' + blob.hex())
        self.assertAnswer('AD_IMG_END', 'OK ' + name)
        self.push_and_wait_saved([dict(self.BUTTONS[0], icon=name)])
        self.reboot()
        (self.panel.dir / 'images' / name).unlink()
        self.assertAnswer(lookup, 'OK')

    def test_a_layout_survives_a_restart(self):
        self.push_and_wait_saved(self.BUTTONS)
        self.reboot()
        self.panel.wait_for(lambda s: True, 1)
        self.assertIsNotNone(self.panel.find('Alpha'), self.panel.texts())

    def test_a_layout_survives_a_power_cut(self):
        self.push_and_wait_saved(self.BUTTONS)
        self.panel.power_cut()
        self.panel.wait_booted()
        self.assertIsNotNone(self.panel.find('Alpha'), self.panel.texts())

    def test_power_lost_while_saving_keeps_a_whole_layout(self):
        """Half a layout.json reaches flash: the next boot shows the previous layout or the new one, never garbage."""
        self.push_and_wait_saved(self.BUTTONS)
        self.panel.fault('power_cut_in_write')
        self.link.layout([{'id': 1, 'label': 'Gamma', 'icon': 'ok', 'color': '#35D07F'}])
        self.panel.advance(10 * 60 * 1000 + 1000)  # it saves a changed layout at most every 10 minutes
        deadline = time.time() + 10
        while len(self.panel.boots) < 2 and time.time() < deadline:
            self.panel.sleep(100)
        self.assertEqual(len(self.panel.boots), 2, 'the power cut never happened')
        self.panel.wait_booted()
        texts = self.panel.texts()
        self.assertTrue('Alpha' in texts or 'Gamma' in texts, texts)

    def test_full_flash_is_reported_not_fatal(self):
        self.panel.fault('store_full', 50)
        self.link.layout(self.BUTTONS)
        self.panel.sleep(3000)
        self.assertAlive()


@needs_panel
class Restarts(PanelCase):
    def test_a_hung_console_triggers_the_watchdog_and_recovers(self):
        import panel_serial
        before = self.link.info()
        self.panel.fault('hang:ad_usb_console')
        deadline = time.monotonic() + 15
        while len(self.panel.boots) == 1 and time.monotonic() < deadline:
            time.sleep(0.05)
        self.assertEqual(len(self.panel.boots), 2)
        self.panel.wait_booted()
        after = self.link.info()
        self.assertEqual(after['reset'], 'task_wdt')
        self.assertEqual(self.panel.trace('task_wdt')[0]['task'], 'ad_usb_console')
        _, notice = panel_serial.restart_report(before['bootId'], after)
        self.assertIn('watchdog', notice)

    def test_a_crash_is_reported_to_the_host(self):
        import panel_serial
        before = self.link.info()
        self.panel.panic()
        self.panel.wait_booted()
        after = self.link.info()
        self.assertEqual(after['reset'], 'panic')
        log, notice = panel_serial.restart_report(before['bootId'], after)
        self.assertIn('crash', notice)

    def test_the_rom_boot_chatter_does_not_confuse_the_host(self):
        self.reboot()
        self.assertEqual(self.link.info()['reset'], 'sw')


@needs_panel
class Ota(PanelCase):
    IMAGE = ROOT / 'esp' / 'build' / 'idf6' / 'tessera.bin'

    def setUp(self):
        if not self.IMAGE.exists():
            self.skipTest('no firmware image: run `.local/devenv/dev fw`')
        super().setUp()

    def upload(self, data):
        import panel_serial
        boots = len(self.panel.boots)
        self.link.close()
        port = panel_serial.PanelSerial(self.panel.port, log=lambda *a: None, baud=921600)
        try:
            port.ota_upload(data)
        finally:
            port.close()
            self.link = Link(self.panel)
        deadline = time.time() + 15  # it restarts into the new slot on its own
        while len(self.panel.boots) == boots and time.time() < deadline:
            time.sleep(0.05)
        self.assertGreater(len(self.panel.boots), boots, 'the panel did not restart after the update')

    def test_update_then_confirm(self):
        self.upload(self.IMAGE.read_bytes())
        self.panel.wait_booted()
        ota = self.panel.state()['ota']
        self.assertEqual((ota['running'], ota['state']), (1, 'pending'))
        self.panel.advance(61000)  # the firmware confirms itself after a minute of healthy running
        self.panel.wait_for(lambda s: s['ota']['state'] == 'valid', 5, 'the new image to be confirmed')

    def test_a_crash_before_confirming_rolls_back(self):
        self.upload(self.IMAGE.read_bytes())
        self.panel.wait_booted()
        self.panel.panic()
        self.panel.wait_booted()
        self.assertEqual(self.panel.state()['ota']['running'], 0, 'the bootloader did not roll back')

    def test_a_damaged_image_is_refused(self):
        data = bytearray(self.IMAGE.read_bytes())
        data[len(data) // 2] ^= 0xFF
        # The host hashes what it sends, so the damage must look like the image's own: fix up the SHA-256 the
        # host sends by sending the damaged bytes; the panel's image check (checksum, appended hash) catches it.
        with self.assertRaises(OSError):
            self.upload(bytes(data))
        self.assertEqual(self.panel.state()['ota']['running'], 0)
        self.assertAlive()


@needs_panel
class Robustness(PanelCase):
    panel_options = {'baud': 0}  # no pacing: the host can outrun the panel's UART, as a fast USB bridge can

    def test_a_flood_without_newlines_does_not_hang_the_console(self):
        self.link.ser.write(b'A' * 200_000)
        self.link.send('')
        # A request sent into a full receive buffer is lost, on the board too; the host asks again every second.
        for _ in range(10):
            self.link.send('{"cmd":"get_info"}')
            try:
                self.link.json('info', seconds=1)
                break
            except TimeoutError:
                continue
        else:
            self.fail('the panel never answered again after the flood')
        # Whether the 8 KB ring overflowed (counters.uart_rx_dropped) depends on how fast this PC drains it; the panel
        # must recover either way.
        self.assertAlive()

    def test_protocol_fuzz(self):
        """Random and half-valid commands: the panel must answer get_info afterwards and never restart."""
        rng = random.Random(int(os.environ.get('FUZZ_SEED', '7')))
        verbs = ['AD_T3', 'AD_T3_DETAIL', 'AD_T3_TEXT', 'AD_AMBIENT', 'AD_BRIGHTNESS', 'AD_CFG_BEGIN', 'AD_CFG_DATA', 'AD_CFG_END', 'AD_CONTEXT',
                 'AD_DISPLAY_DIM', 'AD_DISPLAY_WAKE', 'AD_FEEDBACK', 'AD_GRID', 'AD_IMG_BEGIN', 'AD_IMG_DATA',
                 'AD_IMG_END', 'AD_MIXER', 'AD_NOTIFY', 'AD_PANEL_LOCK', 'AD_PRESS', 'AD_RAIL', 'AD_SCREEN', 'AD_STATS',
                 'AD_TIME', 'AD_VIEW', 'AD_OTA_DATA', 'AD_OTA_END', 'AD_OTA_ABORT', 'FQ_UI_STATUS', '{"cmd":"get_info"}']
        args = ['', '0', '-1', '99999999999', 'abc', '{}', '[]', '{"buttons":[{"id":0}]}', '{"grid":"0x0"}', 'é' * 50,
                '\x00\x01', '{' * 200, 'info 0', 'deck', 'ambient', 'agents', 't3', '7x4', '6x3', '8x4', '0 ' + 'zz' * 300,
                '{"t3":[{"id":"0123abcd","n":"x","s":"w"}]}', '{"id":"0123abcd","q":[{"t":"?","o":["a","b"]}]}',
                '{"id":"0123abcd","i":0,"n":2,"t":"half"}', '{"id":"0123abcd","i":5,"n":2,"t":"x"}',
                json.dumps({'buttons': [{'id': i, 'label': 'k' * 40} for i in range(40)]})]
        count = int(os.environ.get('FUZZ_LINES', '400'))
        for _ in range(count):
            line = rng.choice(verbs) + ' ' + ' '.join(rng.choice(args) for _ in range(rng.randrange(3)))
            self.link.ser.write(line.encode('utf-8', 'replace') + b'\n')
            if rng.random() < 0.05:
                self.panel.tap(rng.randrange(1280), rng.randrange(800), hold_ms=20)
        self.panel.sleep(500)
        self.assertAlive()


T3_LANES = json.dumps({'t3': [
    {'id': '0000000a', 'n': 'Pick the scroll approach', 'p': 'tessera-deck', 's': 'w', 'x': '', 'at': '11:05'},
    {'id': '0000000b', 'n': 'Port the touch driver', 'p': 'tessera-deck', 's': 'r', 'x': 'Running tests', 'at': '11:02'},
    {'id': '0000000c', 'n': 'Nightly build', 'p': 'tessera-deck', 's': 'f', 'x': 'dram0 overflowed', 'at': '08:15'}]})
T3_QUESTION = json.dumps({'id': '0000000a', 'n': 'Pick the scroll approach', 'p': 'tessera-deck', 'k': 'abc123_-', 's': 'w',
                          'q': [{'h': 'Scrolling', 't': 'How should long messages scroll?', 'o': ['Snapshot', 'Label']},
                                {'h': 'Fonts', 't': 'Which sizes?', 'o': ['24', '30', '34'], 'm': 1}],
                          'r': ['Now open a pull request']})
T3_LONG = '\n\n'.join(f'Paragraph {n}: ' + 'words that wrap over the card ' * 8 for n in range(30))


def t3_text_lines(tag, text, size=600):
    pieces = [text[i:i + size] for i in range(0, len(text), size)] or ['']
    return ['AD_T3_TEXT ' + json.dumps({'id': tag, 'i': i, 'n': len(pieces), 't': piece}) for i, piece in enumerate(pieces)]


@needs_panel
class QuickSettings(PanelCase):
    def open_drawer(self, x=650):
        self.link.heartbeat()
        self.panel.swipe(x, 12, x, 260)
        self.panel.sleep(200)
        self.assertIn('Quick settings', self.panel.texts())
        self.assertEqual(self.link.json('quick')['do'], 'read')

    def test_drawer_uses_the_cached_page_only_when_keys_are_unchanged(self):
        self.link.heartbeat()
        with self.panel.frame_steps():
            self.panel.sleep(500)
            keys_before = self.pixels(KEYS_AREA)
        self.open_drawer()
        with self.panel.frame_steps():
            self.panel.sleep(450)
            copies = self.picture_copies()
            self.panel.tap_text('Close')
            self.panel.sleep(300)
        self.assertGreater(self.picture_copies(), copies)
        self.assertEqual(keys_before, self.pixels(KEYS_AREA))
        self.open_drawer()
        self.link.layout(keys('Changed'))
        with self.panel.frame_steps():
            self.panel.sleep(450)
            self.panel.tap_text('Close')
            self.panel.sleep(300)
        self.assertIn('Changed', self.panel.texts())
        self.assertNotEqual(keys_before, self.pixels(KEYS_AREA))

    def test_controls_and_quiet_history(self):
        self.assertEqual(self.link.info()['quick'], 1)
        self.open_drawer()
        self.link.send('AD_OUTPUT Headphones')
        self.link.send('AD_INPUT Desk microphone')
        self.panel.sleep(160)
        for label, action in [('Headphones', 'output'), ('Desk microphone', 'input'), ('Reconnect', 'reconnect')]:
            self.panel.tap_text(label)
            self.assertEqual(self.link.json('quick')['do'], action)
        self.panel.tap_text('-')
        self.assertEqual(self.link.json('brightness')['level'], 90)
        self.panel.tap(915, 158)
        self.panel.tap_text('Close')
        self.link.request('AD_NOTIFY error 9 Build failed', 'AD_NOTIFY ')
        self.panel.sleep(150)
        self.assertNotIn('Build failed', self.panel.texts())
        self.assertIn('1', self.panel.texts())
        self.open_drawer(32)
        self.assertIn('Build failed', self.panel.texts())
        self.panel.tap_text('Close')
        self.assertNotIn('1', self.panel.texts())
        self.assertAlive()

    def test_completed_thread_counts_and_reopens(self):
        self.link.heartbeat()
        self.link.request('AD_T3 ' + T3_LANES, 'AD_T3 ')
        self.panel.sleep(180)
        lanes = json.loads(T3_LANES)
        lanes['t3'][1]['s'] = 'd'
        self.link.request('AD_T3 ' + json.dumps(lanes), 'AD_T3 ')
        self.panel.sleep(180)
        self.assertEqual(self.panel.texts().count('1'), 2)
        self.link.request('AD_RAIL {"rail":[{"k":"keys"}]}', 'AD_RAIL ')
        self.panel.sleep(180)
        self.assertEqual(self.panel.texts().count('1'), 1)
        self.open_drawer(1190)
        self.panel.tap_text('Completed   Port the touch driver')
        self.assertEqual(self.link.json('t3')['id'], '0000000b')
        self.assertAlive()

    def test_remembers_view_after_power_cycle(self):
        self.link.send('AD_VIEW mixer')
        self.panel.sleep(2300)
        self.reboot()
        self.panel.sleep(400)
        self.assertEqual(self.shown()['view'], 'mixer')


@needs_panel
class T3Screen(PanelCase):
    """The T3 Code screen (host/t3_link.py on the host side): lanes, an opened thread, answers, scrolling."""

    def setUp(self):
        super().setUp()
        self.link.heartbeat()
        self.assertAnswer('AD_T3 ' + T3_LANES, 'OK')

    def open_question(self):
        self.link.send('AD_VIEW t3')
        self.panel.sleep(200)
        self.panel.tap_text('Pick the scroll approach')
        opened = self.link.json('t3')
        self.assertEqual(opened, {'type': 't3', 'do': 'open', 'id': '0000000a', 'w': 626})
        self.assertAnswer('AD_T3_DETAIL ' + T3_QUESTION, 'OK')
        for line in t3_text_lines('0000000a', T3_LONG):
            self.assertAnswer(line, 'OK')
        self.panel.sleep(300)

    def test_a_waiting_thread_lights_the_rail_dot_but_never_takes_the_screen(self):
        self.panel.sleep(300)
        self.assertEqual(self.shown()['view'], 'keys')

    def test_open_answer_two_questions_and_close(self):
        self.open_question()
        self.assertEqual(self.shown()['t3'], '0000000a')
        self.link.heartbeat()
        self.panel.tap_text('Label')  # question 1 of 2: one pick moves on
        self.panel.sleep(150)
        for pick in ('24', '34'):  # question 2 takes several, then Send answer
            self.panel.tap_text(pick)
            self.panel.sleep(150)
        self.link.heartbeat()
        self.panel.tap_text('Send answer')
        self.assertEqual(self.link.json('t3'), {'type': 't3', 'do': 'answer', 'id': '0000000a', 'k': 'abc123_-', 'a': [1, [0, 2]]})
        self.panel.sleep(150)
        self.assertIsNotNone(self.panel.find('Sent') or self.panel.find('Your answers'))
        back = next(item['box'] for item in self.panel.ui_tree()
                    if item.get('clickable') and item['box'][0] < 200 and item['box'][3] < 80 and item['box'][0] > 104)
        self.panel.tap((back[0] + back[2]) / 2, (back[1] + back[3]) / 2)
        self.assertEqual(self.link.json('t3'), {'type': 't3', 'do': 'close', 'id': '0000000a'})
        self.panel.sleep(150)
        self.assertEqual(self.shown()['t3'], '')
        self.assertIsNotNone(self.panel.find('Port the touch driver'))
        self.assertAlive()

    def test_send_the_suggestion_on_a_finished_thread(self):
        self.link.send('AD_VIEW t3')
        self.panel.sleep(200)
        self.panel.tap_text('Port the touch driver')
        self.link.json('t3')
        detail = json.loads(T3_QUESTION)
        detail.update(id='0000000b', n='Port the touch driver', s='d')
        del detail['q']
        self.link.request('AD_T3_DETAIL ' + json.dumps(detail), 'AD_T3_DETAIL ')
        self.panel.sleep(200)
        self.assertIsNotNone(self.panel.find('Now open a pull request'))
        self.link.heartbeat()
        self.panel.tap_text('Send')
        self.assertEqual(self.link.json('t3'), {'type': 't3', 'do': 'reply', 'id': '0000000b', 'k': 'abc123_-', 'r': 0})
        self.link.request('AD_T3_DETAIL ' + json.dumps(dict(detail, n='Port the touch driver (2)')), 'AD_T3_DETAIL ')
        self.panel.sleep(200)  # the same state and no questions: the column keeps saying it was sent
        self.assertIsNotNone(self.panel.find('Sent'))

    def test_a_locked_panel_answers_nothing(self):
        self.open_question()
        self.assertAnswer('AD_PANEL_LOCK 1', 'OK 1')
        self.link.heartbeat()
        self.panel.tap_text('Snapshot')
        self.assertNothing('t3', seconds=0.5)

    def test_thread_and_scroll_resume_only_for_the_saved_thread(self):
        self.open_question()
        self.panel.swipe(450, 650, 450, 250, ms=300)
        self.panel.sleep(2400)
        message = (170, 130, 710, 680)
        before = self.pixels(message)
        self.reboot()
        self.link.heartbeat()
        self.link.send('AD_T3 ' + T3_LANES)
        self.assertEqual(self.link.json('t3')['id'], '0000000a')
        self.link.request('AD_T3_DETAIL ' + T3_QUESTION, 'AD_T3_DETAIL ')
        for line in t3_text_lines('0000000a', T3_LONG):
            self.link.request(line, 'AD_T3_TEXT ')
        self.panel.sleep(700)
        self.assertEqual(self.shown()['view'], 't3')
        self.assertEqual(self.shown()['t3'], '0000000a')
        self.assertEqual(before, self.pixels(message), 'scroll position changed')

    def test_the_message_scrolls_and_keeps_its_place_when_sent_again(self):
        self.open_question()
        # Compare the message viewport, excluding the clock and connection indicator.
        message = (170, 130, 710, 680)
        self.link.heartbeat()
        with self.panel.frame_steps():
            before = self.panel.screenshot().crop(message)
            self.panel.swipe(450, 650, 450, 250, ms=300)
            self.panel.sleep(800)
            scrolled = self.panel.screenshot().crop(message)
        self.assertNotEqual(before.tobytes(), scrolled.tobytes(), 'the message did not move')
        self.link.heartbeat()
        for line in t3_text_lines('0000000a', T3_LONG):  # the host sends the same words again on every poll
            self.link.request(line, 'AD_T3_TEXT ')
        with self.panel.frame_steps():
            self.panel.sleep(300)
        self.assertEqual(scrolled.tobytes(), self.pixels(message), 'the same words moved the message')
        self.assertAlive()

    def test_text_pieces_out_of_order_or_for_another_thread_are_refused(self):
        self.open_question()
        first, second = t3_text_lines('0000000a', 'x' * 900)
        self.assertAnswer(second, 'INVALID')
        self.assertAnswer(first, 'OK')
        self.assertAnswer(second.replace('0000000a', '0000000b'), 'INVALID')
        self.assertAlive()

    def test_a_host_that_starts_again_is_told_which_thread_is_open(self):
        self.open_question()
        self.panel.advance(4000)  # no heartbeat: the host is gone
        self.panel.sleep(100)
        self.link.heartbeat()
        self.assertEqual(self.link.json('t3'), {'type': 't3', 'do': 'open', 'id': '0000000a', 'w': 626})

    def test_settled_threads_history_and_restore(self):
        self.link.send('AD_VIEW t3')
        self.panel.sleep(200)
        self.panel.tap_text('Settled threads')
        self.assertEqual(self.link.json('t3'), {'type': 't3', 'do': 'settled', 'id': ''})
        history = json.dumps({'history': True, 'prev': False, 'more': True, 't3': [
            {'id': '0000001a', 'n': 'Archived build', 'p': 'tessera-deck', 's': 'i', 'x': '', 'at': '08:00'}]})
        self.assertAnswer('AD_T3 ' + history, 'OK')
        self.panel.sleep(200)
        self.assertIsNotNone(self.panel.find('Archived build'))
        self.panel.tap_text('Older')
        self.assertEqual(self.link.json('t3'), {'type': 't3', 'do': 'older', 'id': ''})
        self.panel.tap_text('Restore')
        self.assertEqual(self.link.json('t3'), {'type': 't3', 'do': 'restore', 'id': '0000001a'})
        self.panel.tap_text('Back')
        self.panel.sleep(200)
        self.assertIsNotNone(self.panel.find('Pick the scroll approach'))
        self.assertAlive()

    def test_rich_tile_picture_renders_and_rejects_invalid_chunks(self):
        import base64
        self.open_question()
        bad = json.dumps({'id': '0000000a', 'w': 100, 'h': 2, 'i': 0, 'n': 4, 'd': 'AAAA'})
        self.assertAnswer('AD_T3_TILE ' + bad, 'INVALID')
        # 626 x 12 = 7512 pixels -> 30 runs of 250 + 1 run of 12, bright accent RGB565 (0xF81F)
        runs = bytes([250, 0xF8, 0x1F]) * 30 + bytes([12, 0xF8, 0x1F])
        encoded = base64.b64encode(runs).decode('ascii')
        message = (170, 130, 710, 260)
        before = self.pixels(message)
        for offset in range(0, len(encoded), 64):
            chunk = json.dumps({'id': '0000000a', 'w': 626, 'h': 12, 'i': offset, 'n': len(encoded),
                                'd': encoded[offset:offset + 64]}, separators=(',', ':'))
            self.link.send('AD_T3_TILE ' + chunk)
        self.panel.sleep(300)
        after = self.pixels(message)
        self.assertNotEqual(before, after, 'the rich tile picture did not replace the text rendering')
        self.assertAlive()



@needs_panel
class CouchScreen(PanelCase):
    def setUp(self):
        super().setUp()
        self.assertEqual(self.link.info().get('couch'), 1)
        self.link.heartbeat()
        self.assertAnswer('AD_RAIL {"rail":[{"k":"keys"},{"k":"couch"}]}', 'OK')
        self.panel.sleep(200)
        self.panel.tap_text('Couch')
        self.wait_view('couch')
        self.panel.sleep(350)

    def test_second_finger_cancels_motion_and_long_rest_does_not_click(self):
        self.panel.swipe(400, 300, 620, 300, fingers=2)
        self.panel.sleep(100)  # the touch controller groups contacts less than 60 ms apart
        self.panel.tap(550, 400, hold_ms=550)
        self.panel.tap_text('Right click')
        self.assertEqual(self.link.json('couch')['do'], 'right')

    def test_pointer(self):
        self.link.heartbeat()
        self.panel.tap(500, 330)
        self.assertEqual(self.link.json('couch')['do'], 'left')
        self.panel.swipe(400, 320, 620, 320)
        self.assertGreater(self.link.json('couch')['x'], 0)
        self.link.heartbeat()
        self.panel.swipe(1180, 500, 1180, 230)
        self.assertGreater(self.link.json('couch')['v'], 0)
        self.link.heartbeat()
        self.panel.tap_text('Drag')
        self.panel.swipe(500, 300, 680, 420)
        self.assertEqual(self.link.json('couch')['do'], 'drag')
        self.link.wait(lambda line: '"do":"up"' in line, seconds=2)
        self.panel.tap_text('Right click')
        self.assertEqual(self.link.json('couch')['do'], 'right')

    def test_keyboard(self):
        self.panel.tap_text('Keyboard')
        self.panel.sleep(350)
        self.link.heartbeat()
        self.panel.tap_text('Shift')
        self.panel.tap_text('A')
        self.assertEqual(self.link.json('couch')['v'], ord('A'))
        self.panel.tap_text('Ctrl')
        self.panel.tap_text('c')
        self.assertEqual(self.link.json('couch')['mod'], 'ctrl')
        self.panel.tap_text('Shift')
        self.panel.tap_text('Enter')
        self.assertEqual(self.link.json('couch')['mod'], 'shift')
        self.panel.tap_text('Hide keys')
        self.panel.sleep(350)
        self.panel.tap_text('Desktop')
        self.assertEqual(self.link.json('couch')['v'], 'win+d')


@needs_panel
class SpotifyScreen(PanelCase):
    NOW = {'t': 'Song', 'a': 'Band', 'd': 'Laptop', 'on': 1, 'sh': 0, 'lk': 0, 'vol': 40, 'pos': 10, 'len': 200, 'ok': 1}

    def give(self, name, **body):
        self.link.heartbeat()
        line = json.dumps(body, ensure_ascii=False, separators=(',', ':'))
        self.assertAnswer(f'{name} {line}', 'OK')
        self.panel.sleep(150)

    def rows(self, rev=1, **more):
        self.give('AD_SPOTIFY_LIST', rev=rev, page=2, pages=5, rows=[{'t': f'List {i}', 's': 'Me', 'r': f'{i} songs', 'p': 1} for i in range(6)], **more)

    def setUp(self):
        super().setUp()
        self.assertEqual(self.link.info().get('spotifyRows'), 6)
        self.give('AD_SPOTIFY_NOW', **self.NOW)
        self.rows(tab=0)
        self.assertAnswer('AD_VIEW spotify', 'OK')
        self.panel.sleep(400)

    def said(self):
        self.panel.sleep(80)
        message = self.link.json('spotify')
        self.link.heartbeat()
        return {key: value for key, value in message.items() if key != 'type'}

    def test_rows_open_or_play_and_name_their_list(self):
        self.panel.tap_text('List 3')
        self.assertEqual(self.said(), {'do': 'row', 'i': 3, 'rev': 1})
        box = self.panel.find('List 3')
        self.panel.tap(1210, (box[1] + box[3]) / 2)
        self.assertEqual(self.said(), {'do': 'play', 'i': 3, 'rev': 1})
        self.panel.swipe(700, 560, 700, 260)
        self.assertEqual(self.said(), {'do': 'page', 'i': 1})
        self.panel.tap_text('Devices')
        self.assertEqual(self.said(), {'do': 'tab', 'i': 5})
        self.assertAlive()

    def test_an_opened_list_goes_back_with_a_swipe(self):
        self.give('AD_SPOTIFY_LIST', tab=0, open=1, head='My list', rev=2, rows=[{'t': 'A song', 's': 'Band', 'r': '3:00', 'on': 1}])
        self.assertTrue(self.panel.find('My list') and self.panel.find('A song'))
        self.panel.tap_text('Play all')
        self.assertEqual(self.said(), {'do': 'all'})
        self.panel.swipe(400, 400, 900, 400)
        self.assertEqual(self.said(), {'do': 'back'})

    def test_the_letters_type_a_search(self):
        self.give('AD_SPOTIFY_LIST', tab=4, q='', rev=3, rows=[])
        self.panel.sleep(300)
        self.assertTrue(self.panel.find('What do you want to hear?'))
        self.panel.tap(170, 180)
        self.assertEqual(self.said(), {'do': 'search', 'q': 'a'})
        self.panel.tap(240, 180)
        self.assertEqual(self.said(), {'do': 'search', 'q': 'ab'})
        self.assertTrue(self.panel.find('ab_'))

    def test_a_volume_drag_ends_on_the_last_level(self):
        self.panel.swipe(990, 730, 1080, 730, ms=300)
        self.panel.sleep(200)
        levels = []
        while True:
            try:
                levels.append(self.link.json('spotify', seconds=0.3)['i'])
            except TimeoutError:
                break
        self.assertGreater(len(levels), 0)
        self.assertGreater(levels[-1], levels[0])

    def test_broken_lines_are_refused(self):
        for name, body in (('AD_SPOTIFY_NOW', '{"vol":101}'), ('AD_SPOTIFY_NOW', '[]'), ('AD_SPOTIFY_NOW', '{"pos":1.5}'), ('AD_SPOTIFY_LIST', '{"rows":[1]}'),
                           ('AD_SPOTIFY_LIST', '{"tab":6,"rows":[]}'), ('AD_SPOTIFY_LIST', '{"rows":[{},{},{},{},{},{},{}]}'), ('AD_SPOTIFY_LIST', '{"page":3,"pages":2,"rows":[]}')):
            with self.subTest(body=body):
                self.assertAnswer(f'{name} {body}', 'INVALID')
        self.assertAlive()


@needs_panel
class LeftOver(PanelCase):
    """A screen opened just after its content changed. The tick that opens it queues all of it for drawing in strips, and
    the next tick builds a part of it again: that part must not take the place of the rest."""
    panel_options = {'frozen': True}

    @staticmethod
    def faders(count):
        return 'AD_MIXER ' + json.dumps({'faders': [{'id': f'f{i}', 'name': f'App {i}', 'level': 50, 'color': '#58E09B'}
                                                    for i in range(count)]}, separators=(',', ':'))

    def view(self, name, ms):
        self.link.heartbeat()
        self.assertAnswer('AD_VIEW ' + name, 'OK')
        self.panel.sleep(ms)

    def assertDrawnWhole(self):
        shown = self.pixels(ScreensAhead.CONTENT)
        self.panel.ctl('draw_path', turned=False)  # marks the whole screen
        self.panel.ctl('draw_path', turned=True)
        self.panel.sleep(300)
        self.assertTrue(shown == self.pixels(ScreensAhead.CONTENT), 'something of the screen before is still on the glass')

    def test_a_mixer_that_changed_just_before_it_opens_leaves_nothing_of_the_screen_before(self):
        """The bottom of the thread list's "Settled threads" button used to stay under the faders."""
        with self.panel.frame_steps():
            self.link.heartbeat()
            self.assertAnswer('AD_T3 ' + T3_LANES, 'OK')
            self.assertAnswer(self.faders(5), 'OK')
            self.view('keys', 2500)
            self.view('t3', 600)
            self.link.send(self.faders(4))
            self.view('mixer', 1500)
            self.assertEqual(len(self.panel.screenshot().crop((104, 782, 1280, 800)).getcolors(9999)), 1)
            self.assertDrawnWhole()

    def test_an_open_thread_whose_question_came_just_before_it_shows(self):
        with self.panel.frame_steps():
            self.link.heartbeat()
            self.assertAnswer('AD_T3 ' + T3_LANES, 'OK')
            self.assertAnswer(self.faders(5), 'OK')
            self.view('t3', 600)
            self.panel.tap_text('Pick the scroll approach')
            self.panel.sleep(600)
            self.view('mixer', 2500)
            self.link.send('AD_T3_DETAIL ' + T3_QUESTION)
            self.view('t3', 1500)
            self.assertTrue(self.panel.find('Snapshot'))
            self.assertDrawnWhole()

    def test_a_spotify_search_that_came_just_before_it_shows(self):
        with self.panel.frame_steps():
            self.link.heartbeat()
            self.assertAnswer('AD_SPOTIFY_NOW ' + json.dumps(dict(SpotifyScreen.NOW, on=0)), 'OK')  # paused: its clock stands
            self.assertAnswer('AD_SPOTIFY_LIST ' + json.dumps({'tab': 0, 'rows': [{'t': 'A list'}]}), 'OK')
            self.assertAnswer(self.faders(5), 'OK')
            self.view('mixer', 2500)
            self.link.send('AD_SPOTIFY_LIST ' + json.dumps({'tab': 4, 'q': '', 'rev': 2, 'rows': []}))
            self.view('spotify', 1500)
            self.assertTrue(self.panel.find('What do you want to hear?'))
            self.assertDrawnWhole()


@needs_panel
class ScreensAhead(PanelCase):
    """Screens open from pictures drawn ahead in idle scans (view_pictures.cpp). What shows at once, and what stays after
    the widgets were drawn over it, must be what LVGL draws on its own."""
    CONTENT = (104, 0, 1280, 800)  # beside the rail

    def setUp(self):
        super().setUp()
        self.link.heartbeat()
        faders = [{'id': f'f{i}', 'name': f'App {i}', 'level': 12 * i, 'color': '#58E09B'} for i in range(7)]
        voice = {'title': 'Squad', 'ready': True, 'mute': False, 'deaf': False, 'selfSpeaking': False, 'page': 1, 'pages': 1,
                 'channels': ['Lobby'], 'users': [{'id': str(100 + i), 'name': f'Person {i}', 'level': 30 * i, 'speaking': i == 1} for i in range(6)]}
        rows = [{'id': f'{i + 1:08d}', 'n': f'Thread number {i + 1} with a fairly long title here', 'p': 'tessera-deck',
                 's': state, 'x': 'Running the host tests on Windows', 'at': '11:00'} for i, state in enumerate('wrrdfd')]
        for name, body in (('AD_MIXER', {'faders': faders}), ('AD_DISCORD', voice), ('AD_T3', {'t3': rows})):
            self.assertAnswer(f'{name} ' + json.dumps(body, separators=(',', ':')), 'OK')
        self.assertAnswer('AD_TODO ' + TODO_LIST, 'OK')
        self.panel.sleep(2500)  # every screen drawn ahead while nothing happens

    def view(self, name, ms=400):
        self.link.heartbeat()
        self.link.send('AD_VIEW ' + name)
        self.panel.sleep(ms)

    def picture(self):
        return self.pixels(self.CONTENT)

    def test_each_screen_opens_from_its_picture_and_shows_what_lvgl_draws(self):
        for name in ('mixer', 'todo', 'discord', 't3'):
            with self.subTest(screen=name):
                self.view('keys')
                before = self.picture_copies()
                self.view(name, 40)
                at_once = self.picture()
                self.assertGreater(self.picture_copies(), before, 'not opened from its picture')
                self.panel.sleep(500)
                settled = self.picture()
                self.panel.ctl('glide', on=False)
                self.view('keys')
                self.view(name)
                drawn = self.picture()
                self.panel.ctl('glide', on=True)
                self.assertEqual(settled, drawn, 'what stays on the glass is not what LVGL draws')
                self.assertEqual(at_once, drawn, 'the picture is not what LVGL draws')
        self.assertAlive()

    def test_a_change_while_hidden_is_on_the_screen_when_it_opens(self):
        self.view('keys')
        line = json.dumps({'faders': [{'id': 'f0', 'name': 'Only one', 'level': 77, 'color': '#58E09B'}]}, separators=(',', ':'))
        self.assertAnswer('AD_MIXER ' + line, 'OK')
        self.view('mixer', 300)  # at once, before its picture can be made again
        soon = self.picture()
        self.panel.ctl('glide', on=False)
        self.view('keys')
        self.view('mixer')
        self.assertEqual(soon, self.picture())
        self.panel.ctl('glide', on=True)
        self.assertTrue(self.panel.find('Only one'))
        self.assertAlive()

    def test_a_list_changed_on_show_is_drawn_whole(self):
        self.view('t3')
        rows = [{'id': f'{i + 1:08d}', 'n': f'Changed {i + 1}', 'p': 'website', 's': 'r', 'x': 'Working', 'at': '11:05'} for i in range(4)]
        self.assertAnswer('AD_T3 ' + json.dumps({'t3': rows}, separators=(',', ':')), 'OK')
        self.panel.sleep(400)
        strips = self.picture()
        self.panel.ctl('draw_path', turned=False)  # marks the whole screen
        self.panel.ctl('draw_path', turned=True)
        self.panel.sleep(300)
        self.assertEqual(strips, self.picture())
        self.assertAlive()

    def test_turning_the_panel_makes_the_pictures_again(self):
        self.link.request('AD_ROTATION 270', 'AD_ROTATION')
        self.panel.sleep(3000)
        self.view('mixer')
        opened = self.picture()
        self.panel.ctl('glide', on=False)
        self.view('keys')
        self.view('mixer')
        self.assertEqual(opened, self.picture())
        self.panel.ctl('glide', on=True)
        self.assertAlive()


@needs_panel
class UiQuality(PanelCase):
    """What a person notices on the glass, checked from LVGL's own object tree."""
    MIN_TARGET_PX = 48  # about 8 mm at 0.17 mm per pixel; fingers need 7-10 mm

    def test_touch_targets_are_big_enough_and_on_screen(self):
        for item in self.panel.ui_tree():
            if not item.get('clickable') or item['depth'] == 0:
                continue
            x1, y1, x2, y2 = item['box']
            with self.subTest(item=item):
                self.assertGreaterEqual(min(x2 - x1 + 1, y2 - y1 + 1), self.MIN_TARGET_PX)
                self.assertTrue(0 <= x1 and 0 <= y1 and x2 < 1280 and y2 < 800, 'partly off the glass')

    def test_key_labels_fit_their_keys(self):
        tree = self.panel.ui_tree()
        for item in tree:
            if item.get('text') and item['parent'] >= 0 and tree[item['parent']]['type'] == 'lv_button':
                key = tree[item['parent']]['box']
                with self.subTest(label=item['text']):
                    self.assertGreaterEqual(item['box'][0], key[0])
                    self.assertLessEqual(item['box'][2], key[2])

    def test_the_screen_settles(self):
        """Nothing redraws forever on an idle deck (a stuck animation costs power and frame time)."""
        self.panel.wait_idle(quiet_ms=500, timeout=10)

    def test_page_flips_never_draw_on_the_buffer_being_shown(self):
        """The frame pipeline draws into the hidden frame buffer and swaps: no tearing, no refused PPA jobs."""
        self.panel.reset_counters()
        for command in ['AD_VIEW t3', 'AD_VIEW mixer', 'AD_VIEW status', 'AD_VIEW keys', 'AD_SCREEN ambient',
                        'AD_SCREEN deck']:
            self.link.send(command)
            self.panel.sleep(250)
        self.panel.sleep(500)
        counters = self.panel.state()['counters']
        self.assertGreater(counters.get('fb_swaps', 0), 5, counters)
        self.assertEqual(counters.get('tear_writes', 0), 0, counters)
        self.assertEqual(counters.get('ppa_rejected', 0), 0, counters)

    def test_a_late_copy_is_waited_for(self):
        """A DMA2D copy that takes far longer than it should: the frame waits for it. Were it given up on, it would land in
        a frame buffer already on the glass (tear_writes) and its signal would end the wait for a later copy."""
        def stats():
            line = self.link.request('FQ_TRACE', 'FQ_TRACE {')
            return json.loads(line.removeprefix('FQ_TRACE '))['stats']
        self.panel.wait_idle(quiet_ms=500, timeout=10)
        before = stats()
        self.panel.reset_counters()
        self.panel.fault('dma2d_late', count=4)
        self.link.send('AD_VIEW mixer')
        self.panel.sleep(2000)
        self.link.send('AD_VIEW keys')
        self.panel.sleep(1000)
        after = stats()
        self.assertGreater(after['ppaTimeouts'], before['ppaTimeouts'])
        self.assertGreater(after['frames'], before['frames'])
        self.assertEqual(after['ppaErrors'], before['ppaErrors'])
        counters = self.panel.state()['counters']
        self.assertEqual(counters.get('tear_writes', 0), 0, counters)
        self.assertAlive()

    def test_speed_bench_times_every_screen(self):
        """FQ_BENCH, the board-day speed test, runs here too: every screen is shown and timed, and the panel draws again
        afterwards (its test-only dry run must not leave the frame buffers behind)."""
        line = self.link.request('FQ_BENCH', 'FQ_BENCH ', seconds=60)
        report = json.loads(line.removeprefix('FQ_BENCH '))
        self.assertAlmostEqual(report['budgetMs'], 16.67, places=1)
        screens = {item['screen']: item for item in report['screens']}
        self.assertEqual(set(screens), {'keys', 'mixer', 'status', 'ambient'})
        for item in report['screens']:
            self.assertEqual(item['shown'], item['screen'], 'the bench timed a different screen than it asked for')
        self.assertTrue(report['turned'], 'stripes are not drawn turned')
        for item in report['screens']:
            for kind in ('frame', 'draw', 'uprightFrame', 'uprightDraw'):
                self.assertGreater(item[kind]['ms'], 0, item)
                self.assertLessEqual(item[kind]['bestMs'], item[kind]['worstMs'], item)
        self.assertEqual(report['memory'], {'hardware': False})
        self.panel.reset_counters()
        self.link.send('AD_VIEW mixer')
        self.panel.sleep(500)
        counters = self.panel.state()['counters']
        self.assertGreater(counters.get('fb_swaps', 0), 0, counters)
        self.assertEqual(counters.get('tear_writes', 0), 0, counters)
        self.assertTrue(self.panel.ctl('draw_path')['turned'], 'the bench left the old path on')
        self.assertAlive()


@needs_panel
class DrawPath(PanelCase):
    """The stripes are drawn already turned to the panel (turned_draw.c) instead of drawn upright and turned by the PPA.
    Both paths must put exactly the same pixels on the glass, on every screen and with layers (a pressed key) and
    overlays (a toast) in the picture."""
    panel_options = {'frozen': True}  # nothing moves between the two pictures

    def frame(self):
        dump = self.panel.dir / 'path.rgb565'
        self.assertTrue(self.panel.ctl('screenshot', path=str(dump))['ok'])
        return dump.read_bytes()

    def both_paths(self):
        """The same screen redrawn whole on each path. (Whole, because a screen built up from partial redraws can
        differ from a whole redraw by one colour step on some icon edges, on either path.)"""
        self.panel.sleep(600)
        self.assertEqual(self.panel.ctl('draw_path', turned=True), {'ok': True, 'turned': True})
        self.panel.sleep(200)
        turned = self.frame()
        self.assertEqual(self.panel.ctl('draw_path', turned=False), {'ok': True, 'turned': False})
        self.panel.sleep(200)
        upright = self.frame()
        self.assertEqual(self.panel.ctl('draw_path', turned=True), {'ok': True, 'turned': True})
        self.panel.sleep(200)
        return turned, upright

    def assertSamePixels(self, turned, upright, what):
        if turned == upright:
            return
        width = 800
        diff = [i // 2 for i in range(0, len(turned), 2) if turned[i:i + 2] != upright[i:i + 2]]
        xs, ys = [i % width for i in diff], [i // width for i in diff]
        self.fail(f'{what}: {len(diff)} pixels differ, panel box x {min(xs)}-{max(xs)} y {min(ys)}-{max(ys)}')

    def test_turned_stripes_match_the_ppa_on_every_screen(self):
        self.assertTrue(self.panel.ctl('draw_path')['turned'], 'turned drawing is not the default')
        scenes = [('keys', ['AD_SCREEN deck', 'AD_VIEW keys']), ('mixer', ['AD_VIEW mixer']),
                  ('status', ['AD_VIEW status']), ('t3', ['AD_T3 ' + T3_LANES, 'AD_VIEW t3']),
                  ('ambient', ['AD_SCREEN ambient']),
                  ('toast', ['AD_SCREEN deck', 'AD_VIEW keys', 'AD_NOTIFY info 9 Build finished'])]
        for name, commands in scenes:
            with self.subTest(screen=name):
                for command in commands:
                    self.link.send(command)
                    self.panel.sleep(150)
                self.assertSamePixels(*self.both_paths(), name)
        self.assertAlive()

    def test_six_t3_rows_match_after_in_place_text_changes(self):
        rows = [dict(id=f'{i+1:08d}', n=f'Thread number {i+1} with a fairly long title here',
                     p='tessera-deck', s=state, x='Running the host tests on Windows', at=f'11:0{i}')
                for i, state in enumerate('wrrdfd')]
        self.link.send('AD_VIEW t3')
        for stage in ('initial', 'changed', 'restored'):
            if stage == 'changed':
                rows[2].update(n='Ünicode and ellipses ' * 4, x='Shorter activity', at='12:30')
                rows[5].update(x='Final row')
            elif stage == 'restored':
                rows[2].update(n='New title', x='Finished')
                rows[5].update(x='Running the host tests on Windows')
            payload = json.dumps({'t3': rows}, separators=(',', ':'))
            self.assertAnswer('AD_T3 ' + payload, 'OK')
            self.panel.sleep(300)
            self.assertIn(rows[2]['at'], self.panel.texts())
            self.assertSamePixels(*self.both_paths(), f'six rows {stage}')
        self.assertAlive()

    def test_spotify_rows_match(self):
        self.link.heartbeat()
        self.assertAnswer('AD_SPOTIFY_NOW ' + json.dumps(dict(SpotifyScreen.NOW, on=0)), 'OK')  # paused: its clock stands
        rows = [{'t': f'List {i} with a name long enough to be cut somewhere on the narrower rows', 's': 'Ünal', 'r': f'{i} songs', **({'p': 1} if i % 2 else {'on': 1})} for i in range(6)]
        for tab in (0, 4):
            self.assertAnswer('AD_SPOTIFY_LIST ' + json.dumps({'tab': tab, 'q': 'abc', 'rows': rows}, ensure_ascii=False), 'OK')
            self.link.send('AD_VIEW spotify')
            self.assertSamePixels(*self.both_paths(), f'Spotify, tab {tab}')

    def test_a_pressed_key_matches_the_ppa(self):
        """A held key is drawn through a scaled layer, blended into the stripe as a picture."""
        self.link.send('AD_VIEW keys')
        self.panel.sleep(300)
        self.panel.touch((1280 // 14, 800 // 3))  # the middle of the first key
        try:
            self.assertSamePixels(*self.both_paths(), 'pressed key')
        finally:
            self.panel.touch()
        self.assertAlive()


TODO_LIST = json.dumps({'i': 0, 'n': 1, 'ack': 0, 'at': '14:32', 'items': [
    {'id': '0000000a', 't': 'Water the plants'}, {'id': '0000000b', 't': 'Pay the bill', 's': 1},
    {'id': '0000000c', 't': 'Send the photos', 'x': 1}]}, separators=(',', ':'))


@needs_panel
class TodoScreen(PanelCase):
    """The to-do screen (host/todo_service.py on the host side): the list and its ticks are kept on the panel's flash,
    survive a restart, and go to the host again until it acknowledges them."""

    def setUp(self):
        super().setUp()
        self.assertTrue(self.link.info().get('todoMax'))
        self.assertAnswer('AD_TODO ' + TODO_LIST, 'OK')
        self.assertAnswer('AD_VIEW todo', 'OK')
        self.panel.sleep(200)

    def saved(self, predicate):
        path = self.panel.dir / 'store' / 'todo.json'
        deadline = time.time() + 10
        while time.time() < deadline:
            try:
                data = json.loads(path.read_text('utf-8'))
                if predicate(data):
                    return data
            except (OSError, ValueError):
                pass
            self.panel.sleep(200)
        self.fail(f'todo.json never held what was expected: {path.read_text("utf-8") if path.exists() else "missing"}')

    def test_a_tick_survives_a_restart_and_is_sent_until_acknowledged(self):
        self.assertEqual(self.shown()['view'], 'todo')
        self.panel.tap_text('Water the plants')
        self.assertEqual(self.link.json('todo'), {'type': 'todo', 'do': 'done', 'id': '0000000a', 'n': 1})
        self.saved(lambda data: data['ops'] == [{'n': 1, 'do': 'd', 'id': '0000000a'}] and len(data['items']) == 3)
        self.reboot()
        self.link.send('AD_VIEW todo')
        self.panel.sleep(300)
        self.assertIsNotNone(self.panel.find('Water the plants'), self.panel.texts())  # the PC never said a word
        # A new link: the host's list says it has nothing (ack 0), so the panel sends its tick again.
        self.assertAnswer('AD_TODO ' + TODO_LIST, 'OK')
        self.assertEqual(self.link.json('todo'), {'type': 'todo', 'do': 'done', 'id': '0000000a', 'n': 1})
        acknowledged = json.loads(TODO_LIST)
        acknowledged.update(ack=1)
        acknowledged['items'][0]['x'] = 1
        self.assertAnswer('AD_TODO ' + json.dumps(acknowledged), 'OK')
        self.saved(lambda data: data['ops'] == [] and data['seq'] == 1)
        self.assertAlive(boots=2)

    def test_clear_done_and_a_list_kept_while_the_pc_has_none(self):
        self.panel.tap_text('Clear done')
        self.assertEqual(self.link.json('todo'), {'type': 'todo', 'do': 'clear', 'n': 1})
        self.panel.sleep(200)
        self.assertIsNone(self.panel.find('Send the photos'))
        keep = json.dumps({'i': 0, 'n': 1, 'keep': 1, 'ack': 1, 'e': 'Not signed in to Google Tasks', 'auth': 1})
        self.assertAnswer('AD_TODO ' + keep, 'OK')
        self.panel.sleep(200)
        self.assertIsNotNone(self.panel.find('Water the plants'))
        self.assertIsNotNone(self.panel.find('Sign-in needed on the PC'))
        self.assertAlive()
