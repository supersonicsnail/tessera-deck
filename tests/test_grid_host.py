"""The host on a panel with another key grid than 6 x 3 (docs/GRID.md): the link, the shown page, presses and actions,
typed key numbers, and the editors' page stamps."""
import json
from pathlib import Path
import shutil
import sys
import tempfile
import threading
import unittest
from unittest.mock import Mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'host'))
import host_support  # noqa: E402
import config_check  # noqa: E402
import config_store  # noqa: E402
import control_api  # noqa: E402
import deckctl  # noqa: E402
import key_grid  # noqa: E402
import panel_serial  # noqa: E402
from key_grid import Grid  # noqa: E402

G74, G84 = Grid(7, 4), Grid(8, 4)
INFO_74 = {'protocol': 5, 'cols': 7, 'rows': 4, 'grids': [[6, 3], [7, 4], [8, 4]]}


def link(info=None):
    """A PanelSerial without a port: send_line records the lines, and `answer` plays the panel's reply."""
    panel = panel_serial.PanelSerial.__new__(panel_serial.PanelSerial)
    panel.info = dict(info or INFO_74)
    panel.write_lock = threading.RLock()
    panel.cfg_done, panel.cfg_reply = threading.Event(), ''
    panel.grid_done, panel.grid_reply = threading.Event(), ''
    panel.ack_seconds = panel.grid_seconds = 1
    panel.log = Mock()
    panel.resets_on_open = lambda: False
    panel.sent = []
    panel.answer = lambda line: None

    def send_line(text):
        panel.sent.append(text)
        reply = panel.answer(text)
        if reply and reply.startswith('AD_CFG_END'):
            panel.cfg_reply = reply
            panel.cfg_done.set()
        elif reply and reply.startswith('AD_GRID'):
            panel.grid_reply = reply
            panel.grid_done.set()
    panel.send_line = send_line
    return panel


def layout_of(panel):
    """The layout the host sent last, joined from its AD_CFG_DATA lines."""
    start = max(i for i, line in enumerate(panel.sent) if line == 'AD_CFG_BEGIN')
    return json.loads(''.join(line[12:] for line in panel.sent[start:] if line.startswith('AD_CFG_DATA ')))


class LinkTests(unittest.TestCase):
    def test_protocol_5_names_the_grid_and_takes_its_layout_size(self):
        panel = link(dict(INFO_74, layoutMax=16384))
        self.assertEqual((panel.grid, panel.grids), (G74, [key_grid.DEFAULT, G74, G84]))
        panel.answer = lambda line: 'AD_CFG_END OK' if line == 'AD_CFG_END' else None
        panel.push_buttons([{'id': 28, 'label': 'Z'}])
        self.assertEqual(layout_of(panel)['grid'], [7, 4])
        self.assertEqual(panel.layout_max, 16384)
        big = [{'id': i, 'label': 'x' * 40, 'title': {'t': 'y' * 300}} for i in range(1, 29)]
        self.assertGreater(panel_serial.layout_bytes(big, G74), 8192)
        panel.push_buttons(big)  # over 8 KB, under the 16 KB the panel takes

    def test_a_grid_switched_elsewhere_raises_grid_changed(self):
        panel = link()
        panel.answer = lambda line: 'AD_CFG_END GRID 8x4' if line == 'AD_CFG_END' else None
        with self.assertRaises(panel_serial.GridChanged) as caught:
            panel.push_buttons([{'id': 1, 'label': 'A'}])
        self.assertEqual(caught.exception.grid, G84)
        self.assertEqual(panel.grid, G84)

    def test_choose_grid(self):
        panel = link()
        panel.answer = lambda line: 'AD_GRID OK 8x4' if line == 'AD_GRID 8x4' else None
        panel.choose_grid(G84)
        self.assertEqual(panel.grid, G84)
        with self.assertRaises(ValueError):
            panel.choose_grid(Grid(5, 2))  # not offered: never sent
        self.assertEqual(panel.sent, ['AD_GRID 8x4'])
        panel.answer = lambda line: 'AD_GRID INVALID'
        with self.assertRaises(ValueError):
            panel.choose_grid(G74)
        self.assertEqual(panel.grid, G84)

    def test_pages_ahead_go_with_their_step_and_name(self):
        panel = link(dict(INFO_74, ahead=1))
        self.assertTrue(panel.keeps_pages_ahead())
        self.assertFalse(link().keeps_pages_ahead())
        panel.answer = lambda line: 'AD_CFG_END OK 1' if line == 'AD_CFG_END' else None
        panel.push_ahead(1, [{'id': 1, 'label': 'A'}], 'two', 'one')
        self.assertEqual(panel.sent[0], 'AD_CFG_BEGIN +1')
        self.assertEqual(json.loads(panel.sent[1][12:]), {'grid': [7, 4], 'buttons': [{'id': 1, 'label': 'A'}], 'page': 'two', 'of': 'one'})
        panel.sent.clear()
        panel.push_ahead(-1, None, None, 'one')
        self.assertEqual(panel.sent[:2], ['AD_CFG_BEGIN -1', 'AD_CFG_DATA {"none":true,"of":"one"}'])
        panel.sent.clear()
        panel.info['layoutMax'] = 100  # too large to send: the panel hears there is none, and waits for the host on a swipe
        panel.push_ahead(1, [{'id': i, 'label': 'x' * 40} for i in range(1, 9)], 'big', 'one')
        self.assertEqual(panel.sent[1], 'AD_CFG_DATA {"none":true,"of":"one"}')

    def test_an_unusable_grid_is_refused_at_the_handshake(self):
        self.assertRaises(ValueError, key_grid.grids_from_info, {'protocol': 5, 'cols': 9, 'rows': 4, 'grids': [[9, 4]]})


class DaemonCase(host_support.HostCase):
    """A daemon in its own folder: the grid it remembers on disk must not reach the other tests."""

    def setUp(self):
        super().setUp()
        folder = Path(tempfile.mkdtemp(prefix='tessera-grid-'))
        self.addCleanup(shutil.rmtree, folder, True)
        self.profiles = folder / 'profiles.json'
        shutil.copyfile(host_support.PROFILES, self.profiles)

    def make(self, profile, grid=G74):
        daemon = host_support.test_daemon(self.profiles)
        daemon.config = {'default_profile': 'p', 'profiles': {'p': profile}}
        daemon.profile, daemon.page = 'p', next(iter(profile['pages']))
        daemon.panel, daemon.log, daemon.publish_runtime = Mock(grid=grid), Mock(), Mock()
        daemon.panel.feedback = Mock()
        daemon.grid = grid
        daemon.stop.clear()
        daemon.ran = []
        daemon.run_command = Mock()
        original = daemon.run_action

        def run_action(action):
            if action['type'] == 'set':
                daemon.ran.append(action['value'])
                return True
            return original(action)
        daemon.run_action = run_action
        return daemon


def key(number, label, **extra):
    return dict(id=number, label=label, actions=extra.pop('actions', [{'type': 'set', 'name': 'k', 'value': label}]), **extra)


class ShownPageTests(DaemonCase):
    def test_bottom_row_survives_swipe_without_rewriting_the_profile(self):
        profile = {'pages': {'one': [key(22, 'mic'), key(24, 'a')], 'two': [key(24, 'b')]},
                   'grids': {'one': [7, 4], 'two': [7, 4]}, 'pinned': [key(7, 'pin', actions=[{'type': 'press', 'id': 8}])]}
        daemon = self.make(profile)
        daemon.page = 'two'
        self.assertEqual(daemon.find_button(22)['label'], 'mic')
        self.assertEqual(daemon.find_button(24)['label'], 'b')
        self.assertEqual(daemon.find_button(8)['actions'][0]['id'], 9)
        self.assertEqual(profile['pinned'][0]['id'], 7)
        self.assertEqual(len(profile['pages']['one']), 2)

    def test_a_6x3_page_keeps_its_cells_on_7x4(self):
        daemon = self.make({'pages': {'main': [key(6, 'end of row 1'), key(7, 'row 2'), key(18, 'last')]}})
        shown = {b['label']: b['id'] for b in daemon.current_buttons()}
        self.assertEqual(shown, {'end of row 1': 6, 'row 2': 8, 'last': 20})

    def test_a_page_on_6x3_is_unchanged(self):
        page = [key(i, f'k{i}') for i in range(1, 19)]
        daemon = self.make({'pages': {'main': page}, 'pinned': [key(18, 'pin')]}, grid=key_grid.DEFAULT)
        self.assertEqual([b['id'] for b in daemon.current_buttons()], list(range(1, 19)))
        self.assertEqual(next(b for b in daemon.current_buttons() if b['id'] == 18)['label'], 'pin')

    def test_a_7x4_page_on_a_6x3_panel_hides_keys_and_says_how_many(self):
        page = [key(7, 'column 7'), key(22, 'row 4'), key(8, 'row 2')]
        daemon = self.make({'pages': {'main': page}, 'grids': {'main': [7, 4]}}, grid=key_grid.DEFAULT)
        self.assertEqual([(b['id'], b['label']) for b in daemon.current_buttons()], [(7, 'row 2')])
        self.assertEqual(len(daemon.placement().hidden), 2)

    def test_live_keys_carry_live_to_the_panel(self):
        daemon = self.make({'pages': {'main': [dict(key(1, 'clock'), span=2, live='clock')]}})
        self.assertTrue(daemon.current_buttons()[0]['live'])

    def test_grid_changed_on_push_places_the_page_again(self):
        daemon = self.make({'pages': {'main': [key(7, 'row 2')]}}, grid=G74)
        pushed = []

        def push(buttons):
            pushed.append([b['id'] for b in buttons])
            if len(pushed) == 1:
                daemon.panel.grid = key_grid.DEFAULT
                raise panel_serial.GridChanged(key_grid.DEFAULT)
        daemon.panel.push_buttons = push
        daemon.push_page(force=True)
        self.assertEqual(pushed, [[8], [7]])
        self.assertEqual(daemon.grid, key_grid.DEFAULT)
        self.assertEqual(key_grid.load_last_grid(daemon.grid_path), key_grid.DEFAULT)

    def test_the_last_grid_is_kept_on_disk(self):
        daemon = self.make({'pages': {'main': []}})
        daemon.note_grid(G84)
        self.assertEqual(host_support.test_daemon(self.profiles).grid, G84)


class PagesAheadTests(DaemonCase):
    """A panel that keeps pages ahead (get_info "ahead") gets the pages either side of the shown one after each page."""

    def make_ahead(self):
        daemon = self.make({'pages': {'one': [key(1, 'first')], 'two': [key(1, 'second'), key(2, 'open', actions=[
            {'type': 'page', 'page': 'folder'}])], 'three': [key(1, 'third')], 'folder': [key(1, 'inside')]}})
        daemon.panel.keeps_pages_ahead = lambda: True
        daemon.panel.push_ahead = Mock()
        return daemon

    def ahead(self, daemon):
        return [(c.args[0], c.args[2], c.args[1] and [b['label'] for b in c.args[1]], c.args[3]) for c in daemon.panel.push_ahead.call_args_list]

    def test_the_pages_either_side_follow_the_shown_one(self):
        daemon = self.make_ahead()
        daemon.page = 'two'
        daemon.push_page(force=True)
        self.assertEqual(daemon.panel.push_buttons.call_args.kwargs, {'page': 'two'})
        self.assertEqual(self.ahead(daemon), [(-1, 'one', ['first'], 'two'), (1, 'three', ['third'], 'two')])
        daemon.panel.push_ahead.reset_mock()
        daemon.push_page()  # the same page again (live values): the pages ahead are not sent again
        self.assertEqual(self.ahead(daemon), [])
        daemon.page = 'one'
        daemon.push_page()
        self.assertEqual(self.ahead(daemon), [(-1, None, None, 'one'), (1, 'two', ['second', 'open'], 'one')])

    def test_in_a_folder_there_are_none(self):
        daemon = self.make_ahead()
        daemon.page, daemon.folder_stack = 'folder', ['two']
        daemon.push_page(force=True)
        self.assertEqual(self.ahead(daemon), [(-1, None, None, 'folder'), (1, None, None, 'folder')])

    def test_a_panel_that_does_not_keep_them_gets_none(self):
        daemon = self.make({'pages': {'one': [key(1, 'first')], 'two': [key(1, 'second')]}})
        daemon.push_page(force=True)
        self.assertEqual(daemon.panel.push_buttons.call_args.kwargs, {})
        daemon.panel.push_ahead.assert_not_called()

    def test_a_failed_send_is_tried_again_on_the_next_push(self):
        daemon = self.make_ahead()
        daemon.page = 'two'
        daemon.panel.push_ahead.side_effect = TimeoutError('no answer')
        daemon.push_page(force=True)
        daemon.panel.push_ahead.side_effect = None
        daemon.panel.push_ahead.reset_mock()
        daemon.push_page()
        self.assertEqual(len(self.ahead(daemon)), 2)


class PressTests(DaemonCase):
    def test_a_panel_press_runs_the_key_shown_there(self):
        daemon = self.make({'pages': {'main': [key(7, 'row 2')]}})
        self.assertTrue(daemon.dispatch_press(8))
        self.assertEqual(daemon.ran, ['row 2'])
        daemon.panel.feedback.assert_called_with(8, True)

    def test_press_actions_count_in_the_grid_of_their_page(self):
        # a 6 x 3 page: "press 7" is row 2, column 1, which the 7 x 4 panel shows as slot 8
        page = [key(1, 'caller', actions=[{'type': 'press', 'id': 7}]), key(7, 'row 2'), key(8, 'not me')]
        daemon = self.make({'pages': {'main': page}})
        self.assertTrue(daemon.dispatch_press(1))
        self.assertEqual(daemon.ran, ['row 2'])

    def test_a_hidden_key_still_runs_when_another_key_presses_it(self):
        page = [key(1, 'caller', actions=[{'type': 'press', 'id': 22}]), key(22, 'row 4')]
        daemon = self.make({'pages': {'main': page}, 'grids': {'main': [7, 4]}}, grid=key_grid.DEFAULT)
        self.assertNotIn('row 4', [b['label'] for b in daemon.current_buttons()])
        self.assertTrue(daemon.dispatch_press(1))
        self.assertEqual(daemon.ran, ['row 4'])
        self.assertEqual([c.args for c in daemon.panel.feedback.call_args_list], [(1, True)])  # no slot to flash

    def test_a_pinned_key_wins_the_cell_an_action_names(self):
        profile = {'pages': {'main': [key(1, 'caller', actions=[{'type': 'press', 'id': 2}]), key(2, 'page key')]},
                   'pinned': [key(2, 'pinned key')]}
        daemon = self.make(profile)
        daemon.dispatch_press(1)
        self.assertEqual(daemon.ran, ['pinned key'])

    def test_a_pinned_keys_actions_count_in_the_pinned_grid(self):
        # pinned keys on 7 x 4, the page on 6 x 3: the pinned "press 8" is row 2, column 1, the page's key 7
        profile = {'pages': {'main': [key(7, 'row 2 of the page')]}, 'pinned_grid': [7, 4],
                   'pinned': [key(7, 'pin', actions=[{'type': 'press', 'id': 8}])]}
        daemon = self.make(profile)
        self.assertTrue(daemon.dispatch_press(7))
        self.assertEqual(daemon.ran, ['row 2 of the page'])

    def test_a_pinned_timer_keeps_its_grid_after_release(self):
        press = {'type': 'press', 'id': 8}
        timer = {'type': 'timer', 'seconds': 1, 'name': 'later', 'actions': [press]}
        daemon = self.make({'pages': {'main': [key(7, 'correct'), key(8, 'wrong')]},
                            'pinned_grid': [7, 4], 'pinned': [key(7, 'pin', actions=[timer])]})
        daemon.live._clock = lambda: 0
        self.assertTrue(daemon.dispatch_press(7))
        daemon.live._clock = lambda: 2
        daemon.start_actions(daemon.live.tick()[0]['actions'])
        self.assertEqual(daemon.ran, ['correct'])
        self.assertEqual(press, {'type': 'press', 'id': 8})

    def test_state_actions_and_toggle_states_follow_the_stored_key(self):
        states = [{'label': 'Off'}, {'label': 'On'}]
        page = [key(1, 'caller', actions=[{'type': 'state', 'button': 7, 'state': 1}]),
                dict(key(7, 'toggle'), states=states)]
        daemon = self.make({'pages': {'main': page}})
        daemon.dispatch_press(1)
        self.assertEqual(daemon.button_states, {('p', 'main', 7): 1})
        self.assertEqual(next(b for b in daemon.current_buttons() if b['id'] == 8)['label'], 'On')
        daemon.set_button_state(8, 0)  # typed numbers are panel slots
        self.assertEqual(daemon.button_states, {('p', 'main', 7): 0})

    def test_a_loop_through_presses_is_still_refused(self):
        page = [key(1, 'a', actions=[{'type': 'press', 'id': 2}]), key(2, 'b', actions=[{'type': 'press', 'id': 1}])]
        daemon = self.make({'pages': {'main': page}})
        self.assertFalse(daemon.dispatch_press(1))
        self.assertIn('Circular', daemon.last_action['error'])
        self.assertEqual(daemon.active_press, [])


class TypedNumberTests(DaemonCase):
    def test_the_api_counts_in_the_panel_grid(self):
        grid = Mock(spec=['grid'], grid=G74)
        self.assertEqual(control_api._button({'button': 28}, control_api._grid_of(grid)), 28)
        self.assertEqual(control_api._button({'button': '2:7'}, G74), 14)
        for wrong in (29, 0, True, '5:1', '8', 1.0, None):
            with self.subTest(button=wrong), self.assertRaises(control_api.ApiError):
                control_api._button({'button': wrong}, G74)
        with self.assertRaises(control_api.ApiError):
            control_api._button({'button': 19})  # without a grid, 6 x 3
        self.assertEqual(control_api._grid_of(object()), key_grid.DEFAULT)

    def test_deckctl_passes_rows_and_columns_on(self):
        parser = deckctl.build_parser()
        self.assertEqual(parser.parse_args(['press', '28']).button, 28)
        self.assertEqual(parser.parse_args(['state', '2:7', 'next']).button, '2:7')
        with self.assertRaises(SystemExit), unittest.mock.patch('sys.stderr'):
            parser.parse_args(['press', 'x'])

    def test_the_command_file_takes_any_key_of_the_panel(self):
        daemon = self.make({'pages': {'main': [key(28, 'last')]}, 'grids': {'main': [7, 4]}})
        daemon.enqueue = Mock()
        command = self.profiles.with_name('deck-command.local.json')
        command.write_text(json.dumps({'profile': 'p', 'page': 'main', 'press': 28, 'at': __import__('time').time()}))
        daemon.take_command(command)
        self.assertIn(unittest.mock.call(('api-press', 28)), daemon.enqueue.call_args_list)


class GridChoiceTests(DaemonCase):
    def test_the_editors_grid_choice_reaches_the_panel(self):
        daemon = self.make({'pages': {'main': [key(7, 'row 2')]}}, grid=G74)
        daemon.enqueue = Mock()
        command = self.profiles.with_name('deck-command.local.json')
        command.write_text(json.dumps({'grid': '8x4'}))
        daemon.take_command(command)
        daemon.enqueue.assert_called_once_with(('grid', G84))
        daemon.panel.grids = [key_grid.DEFAULT, G74, G84]
        daemon.panel.choose_grid = Mock(side_effect=lambda grid: setattr(daemon.panel, 'grid', grid))  # as PanelSerial does
        daemon.handle_job(('grid', G84))
        daemon.panel.choose_grid.assert_called_once_with(G84)
        self.assertEqual(daemon.grid, G84)
        self.assertEqual(json.loads(self.profiles.with_name('deck-grid.local.json').read_text()), {'grid': [8, 4]})

    def test_the_editor_reads_the_last_grid(self):
        import tessera_app
        key_grid.save_last_grid(self.profiles.with_name(key_grid.LAST_GRID_FILE), G74)
        editor = tessera_app.Editor(self.profiles, dashboard=lambda: {'running': False, 'device': {}})
        self.assertEqual(editor.read_for_editor()['grid'], [7, 4])
        with self.assertRaises(ValueError):  # no panel that offers it
            editor.command('grid', {'grid': '8x4'})


class StoredPageTests(unittest.TestCase):
    def test_stamps_follow_renames_and_deletes(self):
        profile = {'pages': {'a': [], 'b': []}, 'grids': {'a': [7, 4]}}
        key_grid.rename_page_stamp(profile, 'a', 'c')
        self.assertEqual(profile['grids'], {'c': [7, 4]})
        key_grid.drop_page_stamp(profile, 'c')
        self.assertNotIn('grids', profile)
        key_grid.stamp_new_page(profile, 'b', key_grid.DEFAULT)
        self.assertNotIn('grids', profile)
        key_grid.stamp_new_page(profile, 'b', G84)
        self.assertEqual(profile['grids'], {'b': [8, 4]})

    def test_config_version_3_only_for_other_grids(self):
        config = {'version': 2, 'profiles': {'p': {'pages': {'main': []}, 'grids': {'main': [6, 3]}}}}
        migrated = config_store.migrate(config)
        self.assertEqual(migrated['version'], config_store.PLAIN_VERSION)
        self.assertNotIn('grids', migrated['profiles']['p'])
        config['profiles']['p']['grids'] = {'main': [7, 4]}
        self.assertEqual(config_store.migrate(config)['version'], config_store.CONFIG_VERSION)

    def test_pinned_grid_conversion_includes_nested_timers(self):
        steps = [{'type': 'press', 'id': 7}, {'type': 'state', 'button': 8, 'state': 1}]
        timer = {'type': 'timer', 'name': 'outer', 'seconds': 1, 'actions': [
            {'type': 'timer', 'name': 'inner', 'seconds': 1, 'actions': steps}]}
        profile = {'match': [], 'pages': {'main': [key(22, 'shared', actions=[])]},
                   'grids': {'main': [7, 4]}, 'pinned': [key(1, 'pin', actions=[timer])]}
        moved = key_grid.shared_row(profile)['pinned'][0]['actions'][0]['actions'][0]['actions']
        self.assertEqual((moved[0]['id'], moved[1]['button']), (8, 9))

    def test_legacy_timer_saved_with_panel_numbering_still_loads(self):
        timer = {'type': 'timer', 'name': 'tea', 'seconds': 5, 'actions': [{'type': 'press', 'id': 20}]}
        profile = {'match': [], 'pages': {'main': [key(1, 'start', actions=[timer])]}}
        data = json.dumps({'default_profile': 'p', 'profiles': {'p': profile}}).encode()
        loaded = config_store.check(data)
        self.assertEqual(loaded['profiles']['p']['pages']['main'][0]['actions'], [timer])

    def test_checks_count_in_each_lists_grid(self):
        def profile(page, **extra):
            return {'default_profile': 'p', 'profiles': {'p': dict({'match': [], 'pages': {'main': page}}, **extra)}}
        config_check.validate_config(profile([key(28, 'last', actions=[{'type': 'press', 'id': 28}])],
                                             grids={'main': [7, 4]}))
        with self.assertRaises(ValueError):
            config_check.validate_config(profile([key(19, 'past 6 x 3')]))
        with self.assertRaises(ValueError):
            config_check.validate_config(profile([key(1, 'a', actions=[{'type': 'press', 'id': 19}])]))
        with self.assertRaises(ValueError):
            config_check.validate_config(profile([], grids={'gone': [7, 4]}))


if __name__ == '__main__':
    unittest.main()
