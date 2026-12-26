"""What the tray's menu shows and what each entry does. The icon is a Mock; the menu entries are pystray's own."""
import importlib.util
import json
import os
import unittest
from unittest.mock import Mock, patch

if importlib.util.find_spec('pystray') is None:
    raise unittest.SkipTest('pystray is not installed')

import host_support
from repo import temp_folder
import tessera_tray as tray

RUNNING = {'running': True, 'device': {'connected': True, 'port': 'COM4', 'profile': 'main', 'page': 'audio', 'firmware': '0.9.0'}}


class TrayCase(unittest.TestCase):
    def setUp(self):
        self.folder = temp_folder(self)
        self.profiles = self.folder / 'profiles.json'
        self.profiles.write_text(json.dumps({'default_profile': 'main', 'display': {'brightness': 60}, 'profiles': {
            'main': {'match': [], 'pages': {'first': [], 'audio': []}}, 'coding': {'match': [], 'pages': {'editor': []}}}}), 'utf-8')
        self.autostart = False
        for name, value in (('PROFILES_PATH', self.profiles), ('COMMAND_PATH', self.folder / 'command.json'),
                            ('LOG_PATH', self.folder / 'deck.log'), ('PROBLEMS_PATH', self.folder / 'problems.txt'),
                            ('FIRST_RUN_PATH', self.folder / 'first.json'), ('UPDATE_CHECK_PATH', self.folder / 'update.json'),
                            ('STOPPED_PATH', self.folder / 'stopped.json'), ('firmware_installing', Mock(return_value=False)),
                            ('autostart_enabled', lambda: self.autostart), ('open_path', Mock())):
            self.enterContext(patch.object(tray, name, value))
        # these take their path as a default, bound to the real file when the module was read
        for function, path in ((tray.load_config, self.profiles), (tray.set_brightness, self.profiles), (tray.write_command, tray.COMMAND_PATH)):
            self.enterContext(patch.object(function, '__defaults__', (path,)))
        self.controller = Mock()
        self.app = host_support.tray_app(self.controller)
        self.app.background = lambda work, *args: self.app._guarded(work, *args)  # at once, so a test can look at the result

    def menu(self):
        """Every entry by its text; those of a submenu as 'Help/Open the host log'."""
        entries = {}

        def add(items, before=''):
            for item in items:
                entries[before + item.text] = item
                if item.submenu:
                    add(item.submenu.items, before + item.text + '/')
        add([item for item in self.app.menu_items() if item is not tray.pystray.Menu.SEPARATOR])
        return entries

    def click(self, text):
        self.menu()[text](self.app.icon)

    def notices(self):
        return [call.args[0] for call in self.app.icon.notify.call_args_list]


class MenuTests(TrayCase):
    def test_with_the_host_running_it_can_be_stopped_and_profiles_chosen(self):
        self.app.status = RUNNING
        menu = self.menu()
        self.assertIn('Connected · COM4 · main / audio', menu)
        self.assertEqual([menu[name].enabled for name in ('Start host', 'Restart host', 'Stop host', 'Profiles')], [False, True, True, True])
        self.assertEqual([menu[f'Profiles/{name}'].checked for name in ('main', 'coding')], [True, False])
        self.assertEqual([level for level in tray.BRIGHTNESS_LEVELS if menu[f'Brightness/{level}%'].checked], [60])

    def test_with_the_host_stopped_only_start_is_offered(self):
        menu = self.menu()
        self.assertIn('Host stopped', menu)
        self.assertEqual([menu[name].enabled for name in ('Start host', 'Restart host', 'Stop host', 'Profiles')], [True, False, False, False])

    def test_no_host_can_be_started_while_the_firmware_is_installed(self):
        tray.firmware_installing.return_value = True
        menu = self.menu()
        self.assertIn('Installing panel firmware …', menu)
        self.assertFalse(menu['Start host'].enabled)

    def test_a_broken_settings_file_does_not_break_the_menu(self):
        self.profiles.write_text('{broken')
        menu = self.menu()
        self.assertTrue(menu['Brightness/100%'].checked)
        self.assertNotIn('Profiles/main', menu)
        self.assertTrue(menu['Show notifications'].checked)


class ClickTests(TrayCase):
    def test_a_profile_and_a_brightness_reach_the_host(self):
        self.app.status = RUNNING
        self.click('Profiles/coding')
        self.assertEqual(json.loads(tray.COMMAND_PATH.read_text()), {'profile': 'coding', 'page': 'editor'})
        self.click('Brightness/40%')
        self.assertEqual(json.loads(self.profiles.read_text('utf-8'))['display']['brightness'], 40)

    def test_start_stop_and_restart(self):
        self.click('Start host')
        self.controller.start.assert_called_once()
        self.app.status = RUNNING
        self.click('Stop host')
        self.controller.stop.assert_called_once()
        self.assertTrue(self.app.user_stopped, 'it is not started again by itself')
        self.controller.reset_mock()
        self.click('Restart host')
        self.assertEqual([call[0] for call in self.controller.method_calls], ['stop', 'start'])

    def test_a_host_that_cannot_start_is_reported(self):
        self.controller.start.side_effect = OSError('no Python')
        self.click('Start host')
        self.assertEqual(self.notices(), ['no Python'])

    def test_notifications_can_be_switched_off(self):
        self.click('Show notifications')
        self.assertFalse(self.menu()['Show notifications'].checked)
        self.app.tell('Quiet, please')
        self.assertEqual(self.notices(), [])

    def test_start_with_windows_is_switched(self):
        with patch.object(tray, 'set_autostart') as set_autostart:
            self.click('Start with ' + tray.load('labels').AUTOSTART_NAME)
        set_autostart.assert_called_once_with(True)

    def test_the_editor_opens_once_for_a_double_click(self):
        with patch.object(tray.subprocess, 'Popen') as popen:
            self.click('Open editor')
            self.click('Open editor')
            self.click('Open the workbench')
        self.assertEqual([call.args[0][-1] for call in popen.call_args_list], ['--editor', '--bench'])

    def test_quit_leaves_the_host_alone_unless_asked(self):
        self.click('Quit tray')
        self.controller.stop.assert_not_called()
        self.app.icon.stop.assert_called_once()
        self.app.icon.stop.reset_mock()
        self.click('Quit and stop host')
        self.controller.stop.assert_called_once()
        self.app.icon.stop.assert_called_once()
        self.assertTrue(self.app.stop.is_set())


class HelpTests(TrayCase):
    def test_the_log_opens_when_there_is_one(self):
        self.click('Help/Open the host log')
        self.assertIn('no host log yet', self.notices()[0])
        tray.LOG_PATH.touch()
        self.click('Help/Open the host log')
        tray.open_path.assert_called_once_with(tray.LOG_PATH)

    def test_recent_problems_become_a_text_file(self):
        with patch('diagnostics.recent_problems', return_value=[]):
            self.click('Help/Recent problems')
        self.assertEqual(self.notices(), ['No problems in the host log.'])
        with patch('diagnostics.recent_problems', return_value=['12:00 the panel is gone']):
            self.click('Help/Recent problems')
        self.assertIn('12:00 the panel is gone\n', tray.PROBLEMS_PATH.read_text('utf-8'))
        tray.open_path.assert_called_once_with(tray.PROBLEMS_PATH)

    def test_diagnostics_are_saved_and_shown(self):
        with patch('setup_tool.diagnostics', return_value=self.folder / 'report.zip'), patch.object(tray.subprocess, 'Popen') as popen:
            self.click('Help/Save diagnostics for a bug report')
        self.assertEqual(popen.call_args.args[0], ['explorer', '/select,', str(self.folder / 'report.zip')])
        self.assertIn('report.zip', self.notices()[0])

    def test_the_data_folder_opens(self):
        self.click('Help/Open the data folder')
        tray.open_path.assert_called_once_with(tray.ROOT / 'host')

    @patch.dict(os.environ)
    def test_a_check_for_updates_always_answers(self):
        os.environ.pop('TESSERA_PACKAGED', None)
        with patch('updates.check', return_value={'newer': False}):
            self.click('Help/Check for updates')
        self.assertIn('is the newest version', self.notices()[0])
        with patch('updates.check', return_value={'newer': True, 'latest': '99.0', 'notes': 'Faster'}):
            self.click('Help/Check for updates')
        self.assertIn('Faster', self.notices()[1])
        with patch('updates.check', side_effect=OSError('no network')):
            self.click('Help/Check for updates')
        self.assertEqual(self.notices()[2], 'no network')


class RefreshTests(TrayCase):
    def refresh(self, status):
        self.controller.status.return_value = status
        self.app.refresh()

    def test_the_icon_and_the_notices_follow_the_panel(self):
        self.app.asked_autostart = True
        waiting = {'running': True, 'device': {'connected': False, 'error': 'COM4 is in use'}}
        self.refresh(waiting)
        self.assertEqual(self.app.icon.title, 'Tessera — COM4 is in use')
        self.refresh(RUNNING)
        self.refresh(waiting)
        self.assertEqual(self.notices(), ['The panel is connected.', 'The panel was disconnected.'])

    def test_the_first_connection_explains_what_comes_next_and_asks_about_autostart(self):
        self.app.asked_autostart = False
        with patch.object(self.app, 'ask_about_autostart') as ask:
            self.refresh(RUNNING)
            self.refresh(RUNNING)
        ask.assert_called_once()
        self.assertIn('Open the editor', self.notices()[0])

    def test_the_menu_is_rebuilt_only_when_it_would_look_different(self):
        self.app.asked_autostart = True
        self.refresh(RUNNING)
        self.refresh(RUNNING)
        self.assertEqual(self.app.icon.update_menu.call_count, 1)
        self.autostart = True
        self.refresh(RUNNING)
        self.assertEqual(self.app.icon.update_menu.call_count, 2)

    def test_only_notices_from_after_the_start_are_shown(self):
        self.app.show_notices([{'id': 4, 'message': 'old'}])
        self.app.show_notices([{'id': 4, 'message': 'old'}, {'id': 5, 'title': 'Timer', 'message': 'Tea is ready'}])
        self.app.icon.notify.assert_called_once_with('Tea is ready', 'Timer')

    def test_a_problem_is_told_once_and_only_when_it_lasts(self):
        self.app.status = {'running': True}
        for now in (0, 10, tray.TROUBLE_SECONDS, tray.TROUBLE_SECONDS + 5):
            self.app.report_trouble('The panel is not connected', now)
        self.assertEqual(self.notices(), ['The panel is not connected'])


if __name__ == '__main__':
    unittest.main()
