"""What the host gives the panel for the time it is away (docs/WIFI.md, presence): the night hours, and moving from
Wi-Fi to USB when the cable is plugged in."""
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'host'))
import host_support  # noqa: E402
import tesserad as deck  # noqa: E402


class NightHours(host_support.HostCase):
    def lines(self, daemon):
        return [call.args[0] for call in daemon.panel.send_line.call_args_list if call.args[0].startswith('AD_NIGHT')]

    def test_the_night_hours_go_with_the_brightness_once_until_they_change(self):
        daemon = self.daemon()
        daemon.config['display'] = {'brightness': 80, 'night': {'from': '22:00', 'to': '07:00', 'brightness': 20}}
        daemon.apply_brightness()
        daemon.apply_brightness()
        self.assertEqual(self.lines(daemon), ['AD_NIGHT 22:00 07:00 20'])
        daemon.config['display'] = {'brightness': 80}
        daemon.apply_brightness()
        self.assertEqual(self.lines(daemon), ['AD_NIGHT 22:00 07:00 20', 'AD_NIGHT off'])

    def test_an_empty_window_is_off(self):
        daemon = self.daemon()
        daemon.config['display'] = {'night': {'from': '22:00', 'to': '22:00', 'brightness': 20}}
        daemon.apply_brightness()
        self.assertEqual(self.lines(daemon), ['AD_NIGHT off'])


class UsbWhileOnWifi(host_support.HostCase):
    def wifi_daemon(self):
        daemon = self.daemon()
        daemon.port = 'wifi:192.168.1.40'
        daemon.connection_failed.clear()
        daemon.args.port = None
        return daemon

    def tick(self, daemon, ports):
        daemon.usb_checked_at = float('-inf')
        with patch.object(deck, '_espressif_ports', return_value=ports), \
                patch.object(deck, 'pinned_port', return_value=None):
            daemon.usb_tick()

    def test_a_port_that_appears_moves_the_host_to_usb(self):
        daemon = self.wifi_daemon()
        self.tick(daemon, [])
        self.assertFalse(daemon.connection_failed.is_set())
        self.tick(daemon, ['COM7'])
        self.assertTrue(daemon.connection_failed.is_set())

    def test_a_port_that_was_already_there_or_failed_before_does_not(self):
        daemon = self.wifi_daemon()
        self.tick(daemon, ['COM7'])  # plugged in when the host chose Wi-Fi: USB did not answer then
        self.tick(daemon, ['COM7'])
        daemon.passed_over['COM9'] = ['serial', 'silent', 3]
        self.tick(daemon, ['COM7', 'COM9'])
        self.assertFalse(daemon.connection_failed.is_set())

    def test_on_usb_nothing_is_listed(self):
        daemon = self.daemon()
        daemon.port = 'COM7'
        daemon.connection_failed.clear()
        with patch.object(deck, '_espressif_ports') as listed:
            daemon.usb_tick()
        listed.assert_not_called()


if __name__ == '__main__':
    unittest.main()
