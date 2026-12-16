"""Swipes on the panel (docs/USING.md, "Swipes"): which pages a sideways swipe moves between, what the host does with
the panel's `nav` line, and the page and profile positions it sends in AD_CONTEXT."""
import json
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'host'))
import host_support  # noqa: E402
from daemon_ticks import swipe_pages  # noqa: E402


def key(number, *actions, **more):
    return dict({'id': number, 'label': f'K{number}', 'actions': list(actions)}, **more)


def config():
    return {
        'default_profile': 'one',
        'profiles': {
            'one': {'pages': {'main': [key(1, {'type': 'folder', 'page': 'box'})],
                              'second': [key(1)],
                              'box': [key(1, {'type': 'back'})],
                              'third': [key(1)]}},
            'two': {'pages': {'main': [key(1)]}},
            'three': {'pages': {'main': [key(1)], 'more': [key(1)]}},
        },
    }


class SwipePages(unittest.TestCase):
    def test_pages_a_folder_key_opens_are_left_out(self):
        self.assertEqual(swipe_pages(config()['profiles']['one']), ['main', 'second', 'third'])

    def test_folders_opened_from_long_presses_states_timers_and_pinned_keys_are_left_out_too(self):
        profile = {'pinned': [key(9, {'type': 'folder', 'page': 'd'})],
                   'pages': {'main': [key(1, hold_actions=[{'type': 'folder', 'page': 'a'}]),
                                      key(2, states=[{'actions': [{'type': 'folder', 'page': 'b'}]}]),
                                      key(3, {'type': 'timer', 'actions': [{'type': 'folder', 'page': 'c'}]})],
                             'a': [], 'b': [], 'c': [], 'd': [], 'e': []}}
        self.assertEqual(swipe_pages(profile), ['main', 'e'])

    def test_the_first_page_stays_even_when_a_folder_key_opens_it(self):
        profile = {'pages': {'main': [key(1)], 'other': [key(1, {'type': 'folder', 'page': 'main'})]}}
        self.assertEqual(swipe_pages(profile), ['main', 'other'])

    def test_odd_shapes_do_not_break_it(self):
        self.assertEqual(swipe_pages({'pages': {'main': [None, 'x', key(1, actions='no')]}}), ['main'])
        self.assertEqual(swipe_pages({}), [])


class Navigate(host_support.HostCase):
    def make(self):
        daemon = self.daemon(config())
        daemon.profile, daemon.page, daemon.folder_stack = 'one', 'main', []
        daemon.push_page = lambda force=False: None
        return daemon

    def test_restore_page_and_folder_only_while_they_exist(self):
        import tempfile
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / 'profiles.json'
            data = config()
            path.write_text(json.dumps(data))
            daemon = host_support.test_daemon(path)
            daemon.page, daemon.folder_stack = 'box', ['main']
            daemon.remember_place()
            restored = host_support.test_daemon(path)
            self.assertEqual((restored.page, restored.folder_stack), ('box', ['main']))
            restored.place_path.write_text('{"profile":"one","page":"missing","folders":[]}')
            self.assertEqual(host_support.test_daemon(path).page, 'main')

    def test_page_steps_skip_folders_and_stop_at_the_ends(self):
        daemon = self.make()
        daemon.navigate('page', 1)
        self.assertEqual(daemon.page, 'second')
        daemon.navigate('page', 1)
        self.assertEqual(daemon.page, 'third')
        daemon.navigate('page', 1)
        self.assertEqual(daemon.page, 'third')
        daemon.navigate('page', -1)
        self.assertEqual(daemon.page, 'second')

    def test_no_page_step_inside_a_folder_and_back_leaves_it(self):
        daemon = self.make()
        daemon.switch_page('box', folder=True)
        daemon.navigate('page', 1)
        self.assertEqual((daemon.page, daemon.folder_stack), ('box', ['main']))
        daemon.navigate('back', -1)
        self.assertEqual((daemon.page, daemon.folder_stack), ('main', []))

    def test_a_refused_page_leaves_the_folder_open(self):
        daemon = self.make()
        daemon.switch_page('box', folder=True)

        def refuse(force=False):
            raise ValueError('too large')
        daemon.push_page = refuse
        with self.assertRaises(ValueError):
            daemon.navigate('back', -1)
        self.assertEqual((daemon.page, daemon.folder_stack), ('box', ['main']))

    def test_back_outside_a_folder_returns_from_a_rail_shortcut(self):
        daemon = self.make()
        daemon.rail_items = [{'k': 'keys'}, {'k': 'page', 'p': 'three', 'g': 'more'}]
        daemon.use_rail_shortcut(1)
        self.assertEqual((daemon.profile, daemon.page), ('three', 'more'))
        daemon.navigate('back', -1)
        self.assertEqual((daemon.profile, daemon.page), ('one', 'main'))

    def test_profile_steps_stop_at_the_ends_and_are_a_manual_choice(self):
        daemon = self.make()
        daemon.navigate('profile', -1)
        self.assertEqual(daemon.profile, 'one')
        daemon.auto_profile = 'one'
        daemon.navigate('profile', 1)
        self.assertEqual((daemon.profile, daemon.page), ('two', 'main'))
        self.assertIsNone(daemon.auto_profile)
        daemon.navigate('profile', 1)
        daemon.navigate('profile', 1)
        self.assertEqual(daemon.profile, 'three')

    def test_the_positions_go_with_the_context(self):
        daemon = self.make()
        self.assertEqual(daemon.swipe_position(), {'pageNo': 1, 'pages': 3, 'profileNo': 1, 'profiles': 3})
        daemon.switch_page('box', folder=True)
        self.assertEqual(daemon.swipe_position(), {'profileNo': 1, 'profiles': 3})

    def test_the_context_line_carries_the_positions(self):
        daemon = self.daemon(config())
        daemon.profile, daemon.page, daemon.folder_stack = 'one', 'second', []
        daemon.push_page(force=True)
        lines = [call.args[0] for call in daemon.panel.send_line.call_args_list if call.args[0].startswith('AD_CONTEXT ')]
        self.assertTrue(lines, daemon.panel.send_line.call_args_list)
        self.assertEqual(json.loads(lines[-1][11:]), {'profile': 'one', 'page': 'second', 'canBack': False,
                                                      'pageNo': 2, 'pages': 3, 'profileNo': 1, 'profiles': 3})

    def test_a_nav_job_on_a_dimmed_panel_only_wakes_it(self):
        daemon = self.make()
        daemon.dimmed = True
        daemon.wake_display = lambda: setattr(daemon, 'dimmed', False)
        daemon.handle_job(('nav', 'page', 1))
        self.assertEqual((daemon.page, daemon.dimmed), ('main', False))
        daemon.handle_job(('nav', 'page', 1))
        self.assertEqual(daemon.page, 'second')


if __name__ == '__main__':
    unittest.main()
