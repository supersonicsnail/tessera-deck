"""A port that does not answer as a Tessera panel: what it printed goes into the error, so a report shows why."""
import sys
import unittest
from unittest.mock import patch

from fakes import SilentPort, panel_on
from repo import ROOT
sys.path.insert(0, str(ROOT / 'tools'))
import panel_serial


class Printing(SilentPort):
    """Its firmware prints but never answers get_info."""
    port = 'COM7'

    def reset_input_buffer(self):  # it goes on printing
        pass


class SilentPortTests(unittest.TestCase):
    def rejected(self, output):
        with patch.object(panel_serial, 'HANDSHAKE_SECONDS', 0.05), self.assertRaises(panel_serial.DeviceRejected) as raised:
            port = Printing()
            port.pending.extend(output)
            panel_on(port).verify()
        self.assertEqual(raised.exception.kind, 'silent')
        return str(raised.exception)

    def test_the_last_lines_it_printed_are_in_the_error(self):
        log = b'ESP-ROM:esp32p4-eco2\nbuild:Mar 2025\nI (25) boot: chip revision: v3.2\n{"type":"key"}\n\n' \
              b"Guru Meditation Error: Core  0 panic'ed (Load access fault)\nRebooting...\n"
        message = self.rejected(log)
        self.assertIn('did not identify itself', message)
        self.assertIn("Guru Meditation Error: Core  0 panic'ed (Load access fault) | Rebooting...", message)
        self.assertNotIn('ESP-ROM', message)  # only the last four lines
        self.assertNotIn('"type"', message)

    def test_a_broken_json_line_and_a_last_line_without_newline_are_in_the_error(self):
        message = self.rejected(b'{"type":"info"\npanic: boot failed')
        self.assertIn('{"type":"info" | panic: boot failed', message)

    def test_a_port_that_prints_nothing_says_only_that(self):
        self.assertEqual(self.rejected(b''), 'COM7 did not identify itself as a Tessera panel')
