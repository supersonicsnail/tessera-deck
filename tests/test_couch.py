"""Windows events from a Couch screen, without sending input to the test PC."""
import json
from unittest.mock import call, patch

from host_support import HostCase
import cockpit
from couch import CouchInput


@patch('couch.windows')
class CouchTests(HostCase):
    def test_input_from_the_reader_and_drag_cleanup_on_disconnect(self, windows):
        daemon = self.daemon()
        daemon.device_info = {'couch': 1}
        daemon.rail_items = [{'k': 'keys'}, {'k': 'couch'}]
        events = [{'do': 'char', 'v': 65}, {'do': 'char', 'v': 99, 'mod': 'ctrl'},
                  {'do': 'key', 'v': 'alt+tab'}, {'do': 'right'}, {'do': 'scroll', 'v': -2},
                  {'do': 'drag', 'x': 2, 'y': -4}, {'do': 'drag', 'x': 0, 'y': 0}]
        daemon.panel.read_lines.side_effect = [[json.dumps(dict(event, type='couch')) for event in events], OSError()]
        daemon.reader_loop(daemon.panel)
        self.assertEqual(windows.mock_calls, [
            call.send_text('A'), call.send_hotkey('ctrl+c'), call.send_hotkey('alt+tab'),
            call.send_mouse('right'), call.send_mouse('scroll', amount=-2), call.set_drag(True),
            call.send_mouse('move', 2, -4), call.set_drag(False)])

    def test_modifier_and_release_retry(self, windows):
        couch = CouchInput()
        couch.apply({'do': 'key', 'v': 'enter', 'mod': 'shift'})
        couch.apply({'do': 'char', 'v': 47, 'mod': 'ctrl'})
        self.assertEqual(windows.send_hotkey.call_args_list, [call('shift+enter'), call('ctrl+slash')])
        couch.apply({'do': 'drag', 'x': 0, 'y': 0})
        windows.set_drag.side_effect = [OSError(), None]
        couch.release()
        couch.release()
        self.assertEqual(windows.set_drag.call_args_list, [call(True), call(False), call(False)])

    def test_drag_timeout(self, windows):
        couch = CouchInput()
        with patch('couch.time.monotonic', side_effect=[1, 1.3, 2]):
            couch.apply({'do': 'drag', 'x': 0, 'y': 0})
            couch.expire()
            windows.set_drag.assert_called_once_with(True)
            couch.expire()
            self.assertEqual(windows.set_drag.call_args_list, [call(True), call(False)])

    def test_unsafe_or_unavailable_input_is_ignored(self, windows):
        daemon, couch = self.daemon(), CouchInput()
        event = {'do': 'left'}
        daemon.device_info = {'couch': 1}
        couch.receive(daemon, daemon.panel, event)
        daemon.rail_items = [{'k': 'couch'}]
        daemon.panel_locked = True
        couch.receive(daemon, daemon.panel, event)
        daemon.panel_locked = False
        couch.receive(daemon, object(), event)
        with daemon.input_lock:
            couch.receive(daemon, daemon.panel, event)
        for bad in ({'do': 'key', 'v': 'ctrl+alt+delete'}, {'do': 'char', 'v': 0},
                    {'do': 'move', 'x': 20000, 'y': 0}, {'do': 'scroll', 'v': True}):
            self.assertFalse(couch.apply(bad))
        self.assertFalse(windows.mock_calls)
        self.assertEqual(cockpit.rail_items({'screens': ['keys', 'couch']}, {}, couch=False), [{'k': 'keys'}])
