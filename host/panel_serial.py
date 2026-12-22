"""The USB link to the panel: identity handshake, line framing, layout and image transfer."""
from collections import OrderedDict
import hashlib
import json

import key_grid
from platform_support import load
import queue
import threading
import time
import zlib

try:
    import serial
except ImportError:
    serial = None

# The one panel Tessera runs on: the Waveshare ESP32-P4-WIFI6-DB with the 10.1" screen (docs/WS10.md).
BOARD_IDS = ('tessera-p4-ws10',)
# 5: the key grid (docs/GRID.md). Its firmware has always spoken 5; older protocols were for other boards.
SUPPORTED_PROTOCOLS = (5, 6)  # 6: the Wi-Fi link (docs/WIFI.md), otherwise the same lines
GRID_PROTOCOL = 5
HANDSHAKE_SECONDS = 2.5
# On Linux the kernel raises DTR and RTS when the port opens, before pyserial can lower them. The board's CH343P bridge
# wires those lines to EN and BOOT, so opening the port restarts the panel and it needs about 3 s to answer. Wait longer
# and ask again every second: a request sent while it boots is lost.
RESETS_ON_OPEN = load('labels').RESETS_ON_OPEN
RESET_HANDSHAKE_SECONDS = 10.0
ASK_AGAIN_SECONDS = 1.0
# It answers get_info before its boot screen has finished; a layout sent in that moment can lose bytes on the UART.
SETTLE_AFTER_RESET_SECONDS = 1.5
# What the panel reports in get_info, for the moment before it has answered: CacheLimit in esp/main/deck_images.cpp,
# the landscape screen, LAYOUT_MAX in esp/main/main.cpp.
PANEL_CACHE_BYTES = 16 * 1024 * 1024
PANEL_SIZE = (1280, 800)
OFFLINE_LAYOUT_BYTES = 16384
OTA_CHUNK = 512  # image bytes per AD_OTA_DATA line; OTA_CHUNK in esp/main/main.cpp
OTA_WINDOW = 2048  # the panel acknowledges every OTA_WINDOW bytes; OTA_ACK_BYTES in esp/main/main.cpp
OTA_ANSWER_SECONDS = 5  # the panel answers a window within tens of milliseconds; after this long the answer is lost
OTA_LOST_ANSWERS = 2  # windows in a row that may stay unanswered; unread windows would overflow the panel's buffer
IMG_CHUNK = 512  # image bytes per AD_IMG_DATA line; ImgChunk in esp/main/deck_images.cpp
IMG_WINDOW = 2048  # the panel acknowledges every IMG_WINDOW image bytes; ImgAckBytes in esp/main/deck_images.cpp
BIN_PIECE = 16384  # raw bytes per AD_IMG_BIN / AD_OTA_BIN piece over Wi-Fi; BIN_PIECE_MAX in esp/main/main.cpp
# Handshake "reset" reasons that mean the panel crashed or lost power rather than being restarted on purpose.
CRASH_RESETS = {'panic': 'a crash', 'int_wdt': 'a hang (interrupt watchdog)', 'task_wdt': 'a hang (task watchdog)',
                'wdt': 'a hang (watchdog)', 'brownout': 'a power dip (brownout)'}


def restart_report(previous_boot, info):
    """(log line, notice text or None) when the panel booted again since `previous_boot`; None when it did not."""
    boot = info.get('bootId')
    if previous_boot is None or boot is None or boot == previous_boot:
        return None
    reason = info.get('reset') if isinstance(info.get('reset'), str) else 'unknown'
    cause = CRASH_RESETS.get(reason)
    notice = f'The panel restarted after {cause}. It is running again.' if cause else None
    return f'Panel restarted ({reason})', notice


def layout_payload(buttons, grid=None, page=None, of=None):
    """The AD_CFG layout, with the grid its slot numbers count in. For a panel that keeps pages ahead (get_info
    "ahead"): the page's name, and for a page kept ahead the shown page it is beside (`of`); buttons None says there
    is no page that way."""
    body = {'none': True} if buttons is None else {'grid': key_grid.stamp(grid), 'buttons': buttons} if grid else {'buttons': buttons}
    if page is not None and buttons is not None:
        body['page'] = page
    if of is not None:
        body['of'] = of
    return json.dumps(body, ensure_ascii=True, separators=(',', ':'))


def layout_bytes(buttons, grid=None):
    return len(layout_payload(buttons, grid).encode())


def panel_grid(info):
    """The key grid of a panel from its get_info answer. ValueError for a grid nobody can use."""
    return key_grid.grid_from_info(info)


class GridChanged(ValueError):
    """The panel answered a layout with AD_CFG_END GRID: it shows another grid now (switched from elsewhere)."""

    def __init__(self, grid):
        super().__init__(f'The panel shows {grid} keys now')
        self.grid = grid


class DeviceRejected(ValueError):
    """The port answers, but it is not a compatible Tessera panel."""
    kind = 'other'  # 'silent' (no answer), 'board' (another device) or 'protocol' (incompatible firmware)

    def __init__(self, message, kind='other', info=None):
        super().__init__(message)
        self.kind = kind
        self.info = info  # the panel's get_info answer when it was a Tessera panel with another protocol


class MessageTooLong(OSError):
    """More than 32 KiB without a newline: a connected panel is broken, a silent board talks at another speed."""


class PanelSerial:
    """Serialized writes and byte-based framing retain split UTF-8 and newlines."""
    def __init__(self, port, log, baud=None):
        if serial is None:
            raise RuntimeError('Install host/requirements.txt first')
        self.log = log
        self.write_lock = threading.RLock()
        self.rx = bytearray()
        self.cfg_done = threading.Event()
        self.cfg_reply = ''
        self.grid_done = threading.Event()
        self.grid_reply = ''
        self.asset_done = threading.Event()
        self.asset_reply = ''
        self.assets_sent = OrderedDict()  # name -> decoded bytes on the panel, oldest first
        self.answers = queue.Queue(maxsize=32)  # AD_WIFI_* and AD_LINK_* answers, for the daemon's wifi_ask
        self.ser = serial.Serial()
        if baud is None:
            from host_runtime import port_baud
            baud = port_baud(port)
        self.ser.port, self.ser.baudrate = port, baud
        self.ser.timeout, self.ser.write_timeout = 0.1, 2
        self.ser.dtr = self.ser.rts = False  # on the UART boards these lines drive EN and IO0
        # On Linux this takes flock, which esptool and idf.py also take, so they see a busy port instead of flashing
        # through the host's pings. A monitor that does not lock can still open it. Windows opens ports exclusively.
        self.ser.exclusive = True
        self.ser.open()
        self.info = {}
        try:
            self.verify()
        except BaseException:
            self.ser.close()
            raise

    def verify(self):
        """Ask the device who it is and check board and protocol before anything is configured.

        Key events that arrive before the answer belong to an earlier session and are discarded.
        """
        self.ser.reset_input_buffer()
        self.send_line('{"cmd":"get_info"}')
        started = time.monotonic()
        deadline = started + (max(HANDSHAKE_SECONDS, RESET_HANDSHAKE_SECONDS) if self.resets_on_open() else HANDSHAKE_SECONDS)
        asked = started
        heard = []  # the last lines that were not protocol messages
        while time.monotonic() < deadline:
            if self.resets_on_open() and time.monotonic() - asked >= ASK_AGAIN_SECONDS:
                asked = time.monotonic()
                self.send_line('{"cmd":"get_info"}')
            try:
                lines = self.read_lines()
            except MessageTooLong:
                # A board whose ROM prints at 115200 reads as endless bytes at 921600: no answer, so it counts as
                # silent and the installer asks the chip with esptool instead of calling the port unusable.
                lines = []
            for line in lines:
                try:
                    message = json.loads(line) if line.startswith('{') else None
                except ValueError:
                    message = None  # a broken line is still something it printed
                if message is None and line:
                    heard = (heard + [line])[-4:]
                if isinstance(message, dict) and message.get('type') == 'info':
                    self.accept(message)
                    if self.resets_on_open():
                        time.sleep(SETTLE_AFTER_RESET_SECONDS)
                        self.ser.reset_input_buffer()  # the boot log and the answers to the repeated questions
                    return
        # A firmware that does not start often still prints its boot log or crash; that is what a report needs.
        pending = bytes(self.rx).decode('utf-8', 'replace').strip()  # a last line without its newline
        heard = heard + [pending] if pending else heard
        printed = f'; it printed: {" | ".join(heard)[-400:]}' if heard else ''
        raise DeviceRejected(f'{self.ser.port} did not identify itself as a Tessera panel{printed}', 'silent')

    def resets_on_open(self):
        return RESETS_ON_OPEN and str(getattr(getattr(self, 'ser', None), 'port', '')).startswith('/dev/')

    def accept(self, info):
        if info.get('boardId') not in BOARD_IDS:
            raise DeviceRejected(f'{self.ser.port} is a different device (board {info.get("boardId")!r})', 'board')
        protocol = info.get('protocol', 1)
        if type(protocol) is not int or protocol not in SUPPORTED_PROTOCOLS:
            raise DeviceRejected(f'Firmware protocol {protocol!r} is not supported (this host speaks '
                                 f'{GRID_PROTOCOL}); update the firmware or the host', 'protocol', info)
        try:
            key_grid.grids_from_info(info)
        except ValueError as exc:
            raise DeviceRejected(f'The panel reported a key grid Tessera cannot use: {exc}. Update the firmware or the host',
                                 'protocol', info) from exc
        self.info = dict(info, protocol=protocol)

    @property
    def grid(self):
        return panel_grid(getattr(self, 'info', {}))

    @property
    def grids(self):
        return key_grid.grids_from_info(getattr(self, 'info', {}))

    @property
    def layout_max(self):
        value = getattr(self, 'info', {}).get('layoutMax')
        return value if type(value) is int and value > 0 else OFFLINE_LAYOUT_BYTES

    def layout_grid(self):
        """The grid named in a layout."""
        return self.grid

    grid_seconds = 4

    def choose_grid(self, grid):
        """AD_GRID: switch a panel that offers it to `grid`. The answer names the grid the panel shows now."""
        if grid not in self.grids:
            raise ValueError(f'This panel offers {", ".join(map(str, self.grids))} keys, not {grid}')
        with self.write_lock:
            self.grid_done.clear()
            self.grid_reply = ''
            self.send_line(f'AD_GRID {grid}')
            if not self.grid_done.wait(self.grid_seconds):
                raise TimeoutError('The panel did not answer the change of key grid')
            if self.grid_reply != f'AD_GRID OK {grid}':
                raise ValueError(f'The panel refused {grid} keys: {self.grid_reply}')
            self._set_grid(grid)

    @property
    def image_size(self):
        size = self.info.get('imgSize')
        return size if type(size) is int and 1 <= size <= 160 else 72

    def _set_grid(self, grid):
        self.info = dict(self.info, cols=grid.cols, rows=grid.rows)
        if self.info.get('imgBpp') == 3:
            self.info['imgSize'] = {6: 160, 7: 112, 8: 104}[grid.cols]

    @property
    def cache_bytes(self):
        value = self.info.get('imgCache')
        return value if type(value) is int and value > 0 else PANEL_CACHE_BYTES

    @property
    def screen_size(self):
        w, h = self.info.get('w'), self.info.get('h')
        return (w, h) if type(w) is int and type(h) is int and w > 0 and h > 0 else PANEL_SIZE

    def close(self):
        self.ser.close()

    def send_line(self, text):
        raw = (text + '\n').encode('utf-8')
        with self.write_lock:
            if self.ser.write(raw) != len(raw):
                raise OSError('Incomplete USB write')

    carries_binary = False  # PanelLink: the encrypted TCP stream takes raw bytes; the USB console keeps hex lines

    def binary_piece(self) -> int:
        """Bytes per binary piece on this link, or 0 for hex lines (USB, or a panel without "bin" in get_info)."""
        if not self.carries_binary:
            return 0
        piece = getattr(self, 'info', {}).get('bin')
        return min(piece, BIN_PIECE) if type(piece) is int and piece >= 1024 else 0

    def send_piece(self, verb, offset, data):
        """One binary piece: the header line, then exactly len(data) raw bytes (docs/PROTOCOL.md, binary pieces)."""
        raw = f'{verb} {offset} {len(data)}\n'.encode() + data
        with self.write_lock:
            if self.ser.write(raw) != len(raw):
                raise OSError('Incomplete write')

    def read_lines(self):
        self.rx.extend(self.ser.read(max(1, min(self.ser.in_waiting, 4096))))
        if len(self.rx) > 32768:
            self.rx.clear()
            raise MessageTooLong('USB message too long')
        result = []
        while (end := self.rx.find(b'\n')) >= 0:
            result.append(bytes(self.rx[:end]).decode('utf-8', 'replace').strip())
            del self.rx[:end + 1]
        return result

    def expect(self, command, wanted, seconds):
        """Read until the panel answers `command`; anything but `command wanted` raises OSError with its answer.

        Only for a port no reader thread owns (the firmware installer opens its own connection).
        """
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            for line in self.read_lines():
                if line == f'{command} {wanted}':
                    return
                if line.startswith(command + ' '):
                    raise OSError(line)
        raise TimeoutError(f'The panel did not answer {command}')

    def ota_confirmed(self, done, seconds):
        """True when the panel confirms it holds `done` bytes of the image, False when no answer comes in time.

        A confirmation of fewer bytes is the answer to an earlier window that arrived late, and is passed over.
        """
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            for line in self.read_lines():
                if not line.startswith('AD_OTA_DATA '):
                    continue
                count = line.removeprefix('AD_OTA_DATA OK ')
                if count.isdecimal() and int(count) == done:
                    return True
                if not (count.isdecimal() and int(count) < done):
                    raise OSError(line)
        return False

    def ota_upload(self, data, progress=lambda percent: None):
        """Stream an application image into the panel's idle slot; the panel verifies it and restarts into it.

        Firmware up to 1.2.10 now and then loses a line it prints right after a flash write, which is when it answers a
        window. Its answer names the bytes it holds in all, so the next answer makes a lost one good: the upload goes
        on after a silent window. A panel that really missed data refuses the next line (FAIL offset), and AD_OTA_END
        refuses an image that is not complete.
        """
        with self.write_lock:
            self.send_line(f'AD_OTA_BEGIN {len(data)} {hashlib.sha256(data).hexdigest()}')
            self.expect('AD_OTA_BEGIN', 'OK', 30)
            silent = 0
            piece = self.binary_piece()
            for offset in range(0, len(data) if piece else 0, piece or 1):  # over Wi-Fi: raw pieces, each answered
                self.send_piece('AD_OTA_BIN', offset, data[offset:offset + piece])
                done = min(len(data), offset + piece)
                if not self.ota_confirmed(done, OTA_ANSWER_SECONDS):
                    raise TimeoutError('The panel did not answer AD_OTA_BIN')
                progress(done * 100 / len(data))
            for offset in range(0, len(data) if not piece else 0, OTA_CHUNK):
                self.send_line(f'AD_OTA_DATA {offset} ' + data[offset:offset + OTA_CHUNK].hex())
                done = min(len(data), offset + OTA_CHUNK)
                if done % OTA_WINDOW == 0 or done == len(data):  # wait while the panel erases and writes flash
                    if self.ota_confirmed(done, OTA_ANSWER_SECONDS):
                        silent = 0
                        progress(done * 100 / len(data))
                    elif (silent := silent + 1) > OTA_LOST_ANSWERS:
                        raise TimeoutError('The panel did not answer AD_OTA_DATA')
            self.send_line('AD_OTA_END')
            self.expect('AD_OTA_END', 'OK', 60)  # the panel checks the whole image before it answers

    ack_seconds = 4

    def keeps_pages_ahead(self):
        """The panel builds the pages either side of the shown one ahead, so a swipe shows them at once."""
        return self.info.get('ahead') == 1

    def push_ahead(self, step, buttons, page, of):
        """The page `step` (-1 or +1) from the shown page `of`, or None: there is none that way. A page too large to
        send is sent as none: the swipe then waits for the host, as it always did. The panel drops it if it no longer
        shows `of` (a swipe crossed it on the link)."""
        payload = layout_payload(buttons, self.layout_grid(), page, of)
        if len(payload.encode()) > self.layout_max:
            payload = layout_payload(None, of=of)
        self.push_payload(payload, step)

    def push_buttons(self, buttons, page=None):
        payload = layout_payload(buttons, self.layout_grid(), page)
        if len(payload.encode()) > self.layout_max:
            raise ValueError('The button layout is too large')
        try:
            self.push_payload(payload)
        except (TimeoutError, ValueError) as exc:  # lost on the way (timeout) or damaged (INVALID): same port, once more
            # An INVALID answer is a refusal and is not retried, except on the Linux UART link, where it is almost
            # always a damaged line, and failing here would close and reopen the port, which restarts the panel.
            if isinstance(exc, ValueError) and not (self.resets_on_open() and str(exc).startswith('AD_CFG_END INVALID')):
                raise
            self.log('The panel did not accept the button layout; sending it once more')
            self.push_payload(payload)  # the layout replaces the old one, so sending it twice is harmless

    def push_payload(self, payload, step=0):
        with self.write_lock:
            self.cfg_done.clear()
            self.cfg_reply = ''
            self.send_line(f'AD_CFG_BEGIN {step:+d}' if step else 'AD_CFG_BEGIN')
            for i in range(0, len(payload), 380):
                self.send_line('AD_CFG_DATA ' + payload[i:i+380])
            self.send_line('AD_CFG_END')
            if not self.cfg_done.wait(self.ack_seconds):
                raise TimeoutError('The panel did not acknowledge the button layout')
            if self.cfg_reply.startswith('AD_CFG_END GRID '):  # switched from elsewhere: the host pushes the page again
                grid = key_grid.parse_grid(self.cfg_reply[16:])
                self._set_grid(grid)
                raise GridChanged(grid)
            if not self.cfg_reply.startswith('AD_CFG_END OK'):
                raise ValueError(self.cfg_reply)

    def feedback(self, button_id, ok, wake=True):
        # A touch proves the panel is alive. Wake the backlight as part of the
        # response so a dark display can recover without a cable reconnect.
        # wake=False while the host has the panel dimmed: lighting it then would
        # leave it lit for good, since the host only dims a panel it thinks is awake.
        if wake:
            self.send_line('AD_DISPLAY_WAKE')
        self.send_line(f'AD_FEEDBACK {"ok" if ok else "alert"} {button_id}')

    image_seconds = 15

    def _image_answer(self, wanted, what) -> None:
        """Wait for the AD_IMG_* line the reader loop hands over; anything but `wanted` raises with the panel's answer."""
        if not self.asset_done.wait(self.image_seconds):
            raise TimeoutError(f'The panel did not acknowledge {what}')
        if self.asset_reply != wanted:
            raise ValueError(self.asset_reply)
        self.asset_done.clear()  # the panel says nothing more until the next window is sent
        self.asset_reply = ''

    def push_assets(self, buttons, assets):
        shown = sorted({b.get('icon', '') for b in buttons if b.get('icon', '').startswith('im:')})
        for name in shown:
            if name in self.assets_sent:
                self.assets_sent.move_to_end(name)
                continue
            raw = assets.read(name)
            with self.write_lock:
                self.asset_done.clear()
                self.asset_reply = ''
                present = False
                if self.info.get('imgHas') == 1:
                    self.send_line(f'AD_IMG_HAS {name}')
                    if not self.asset_done.wait(self.image_seconds):
                        raise TimeoutError('The panel did not answer the image lookup')
                    present = self.asset_reply == 'AD_IMG_HAS OK'
                    self._image_answer('AD_IMG_HAS OK' if present else 'AD_IMG_HAS MISS', 'the image lookup')
                if not present:
                    # As for firmware updates, the panel answers every IMG_WINDOW bytes and the host waits for it,
                    # so the 8 KB receive buffer cannot overrun and no pauses are needed.
                    self.send_line(f'AD_IMG_BEGIN {name} {len(raw)} {zlib.crc32(raw)} ack')
                    piece = self.binary_piece()
                    if piece:  # over Wi-Fi: raw pieces, half the bytes of hex, each acknowledged
                        for offset in range(0, len(raw), piece):
                            self.send_piece('AD_IMG_BIN', offset, raw[offset:offset + piece])
                            self._image_answer(f'AD_IMG_DATA OK {min(len(raw), offset + piece)}', 'the image data')
                    for offset in range(0, len(raw) if not piece else 0, IMG_CHUNK):
                        self.send_line(f'AD_IMG_DATA {offset} ' + raw[offset:offset + IMG_CHUNK].hex())
                        done = min(len(raw), offset + IMG_CHUNK)
                        if done % IMG_WINDOW == 0 or done == len(raw):
                            self._image_answer(f'AD_IMG_DATA OK {done}', 'the image data')
                    self.send_line('AD_IMG_END')
                    self._image_answer('AD_IMG_END OK ' + name, 'the image')
                bpp = 3 if self.info.get('imgBpp') == 3 else 4
                self.assets_sent[name] = raw[4] * raw[5] * bpp * raw[6]
            # The panel keeps cache_bytes of decoded images and drops the oldest ones no key shows; forget
            # those here too, so they are sent again when a page needs them.
            while sum(self.assets_sent.values()) > self.cache_bytes:
                oldest = next((key for key in self.assets_sent if key not in shown), None)
                if oldest is None:
                    break
                del self.assets_sent[oldest]
