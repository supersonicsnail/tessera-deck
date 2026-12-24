"""Stand-ins more than one test file needs: the time, web replies, serial ports and the programs of the system."""
import io
import json
import socket
import threading

import repo  # noqa: F401
import panel_serial


class Clock:
    """A clock the test moves: call it like time.time, or hand it to a module in place of `time`. A sleep moves it on."""

    def __init__(self, now=0.0):
        self.now = now

    def __call__(self):
        return self.now

    monotonic = __call__

    def sleep(self, seconds):
        self.now += seconds


class Reply(io.BytesIO):
    """What urlopen returns: `body` is bytes, text, or data that is sent as JSON."""

    def __init__(self, body, url='https://github.com/x', **headers):
        if not isinstance(body, (bytes, str)):
            body = json.dumps(body)
        super().__init__(body if isinstance(body, bytes) else body.encode())
        self.url, self.headers = url, headers

    def geturl(self):
        return self.url


def replying(body, seen=None):
    """An opener that gives every request the same reply and notes the addresses in `seen`."""
    def opener(request, timeout):
        if seen is not None:
            seen.append(request.full_url)
        return Reply(body)
    return opener


class SilentPort:
    """A pyserial port whose device never answers; `prints` is what it says without being asked."""
    port, prints = None, b''

    def __init__(self):
        self.dtr = self.rts = False
        self.pending = bytearray(self.prints)

    def open(self):
        pass

    def close(self):
        pass

    def reset_input_buffer(self):
        self.pending.clear()

    def write(self, raw):
        return len(raw)

    @property
    def in_waiting(self):
        return len(self.pending)

    def read(self, count):
        data, self.pending = bytes(self.pending[:count]), self.pending[count:]
        return data


def panel_on(port):
    """A PanelSerial that uses this port as it is: nothing is opened and no handshake has run."""
    panel = panel_serial.PanelSerial.__new__(panel_serial.PanelSerial)
    panel.ser, panel.rx, panel.write_lock, panel.log = port, bytearray(), threading.RLock(), lambda *_: None
    return panel


class FakeRun:
    """Replaces the runner of command line programs: notes the calls and answers those that contain a known word."""

    def __init__(self, answers=None):
        self.calls, self.answers = [], answers or {}

    def __call__(self, args, **kwargs):
        self.calls.append(args)
        return next((value for key, value in self.answers.items() if key in args), '')


def free_port():
    with socket.socket() as probe:
        probe.bind(('127.0.0.1', 0))
        return probe.getsockname()[1]
