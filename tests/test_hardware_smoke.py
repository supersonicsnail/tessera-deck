"""tests/hardware_smoke.py opens the board at the speed the host uses, not a fixed one."""
import unittest
from unittest.mock import MagicMock, patch

import repo  # noqa: F401
import hardware_smoke
import host_runtime


class SmokeSpeedTest(unittest.TestCase):
    def opened_at(self, vid, baud=None):
        port = MagicMock(device='COM9', vid=vid)
        with patch('serial.tools.list_ports.comports', return_value=[port]), \
                patch.object(hardware_smoke.serial, 'Serial') as opened:
            hardware_smoke.Panel('COM9', baud)
        return opened.call_args.kwargs['baudrate']

    def test_the_ch343_bridge_gets_the_firmware_console_speed(self):
        self.assertEqual(self.opened_at(host_runtime.CH340_VID), host_runtime.UART_BAUD)

    def test_the_p4s_own_usb_gets_the_default(self):
        self.assertEqual(self.opened_at(host_runtime.ESPRESSIF_VID), host_runtime.DEFAULT_BAUD)

    def test_a_speed_given_by_hand_wins(self):
        self.assertEqual(self.opened_at(host_runtime.CH340_VID, 115200), 115200)
