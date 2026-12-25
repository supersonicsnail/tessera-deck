"""Grabbing buttons from the Windows desktop: what becomes which key, and finding the button again."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'host'))
sys.path.insert(0, str(Path(__file__).resolve().parent))

from action_preview import preview  # noqa: E402
from config_check import _check_action  # noqa: E402
from grab_map import in_sight, pick, to_things  # noqa: E402
from platform_marks import linux_only, windows_only  # noqa: E402
from platform_support import load  # noqa: E402

SCREEN = (1000, 500)


def element(name, control='Button', **more):
    return {'name': name, 'control': control, 'automation_id': '', 'process': 'discord.exe', 'app': 'Discord',
            'rect': (100, 100, 200, 150), **more}


def action_of(*args, **more):
    things = to_things([element(*args, **more)], SCREEN)
    return things[0]['key']['actions'][0] if things else None


class Mapping(unittest.TestCase):
    def test_a_button_keeps_both_its_names(self):
        action = action_of('Mute')
        self.assertEqual((action['type'], action['process'], action['names']), ('button', 'discord.exe', ['Mute', 'Unmute']))

    def test_sturdier_actions(self):
        program = action_of('Google Chrome - 1 running window', place='taskbar', automation_id='Appid: Chrome',
                            running=['chrome.exe'])
        self.assertEqual(program, {'type': 'open', 'target': 'shell:AppsFolder\\Chrome', 'process': 'chrome.exe', 'reuse': True})
        self.assertEqual(action_of('Speakers: 40%', place='taskbar')['type'], 'audio')
        self.assertEqual(action_of('Next', process='Spotify.exe'), {'type': 'hotkey', 'keys': 'medianext'})
        self.assertEqual(action_of('Next', process='setup.exe')['type'], 'button')
        self.assertEqual(action_of('Notes', 'ListItem', path='C:\\Notes.txt'), {'type': 'open', 'target': 'C:\\Notes.txt'})
        self.assertEqual(action_of('Recycle Bin', 'ListItem', place='desktop')['target'], 'shell:RecycleBinFolder')
        self.assertEqual(action_of('User volume', 'Slider')['target'], 'app:discord.exe')

    def test_every_action_passes_the_config_check(self):
        for args, more in ((('Mute',), {}), (('User volume', 'Slider'), {}), (('Play',), {'process': 'vlc.exe'}),
                           (('Chrome',), {'place': 'taskbar', 'automation_id': 'Appid: Chrome'})):
            with self.subTest(args):
                _check_action(action_of(*args, **more), {}, {})

    def test_leaves_out_what_is_no_use(self):
        for item in (element(''), element('Close'), element('Zoom', 'Slider'), element('Tiny', rect=(1, 1, 4, 4)),
                     element('Off', rect=(2000, 0, 2100, 50)), element('Under', above=[(0, 0, 500, 500)])):
            self.assertEqual(to_things([item], SCREEN), [], item['name'])
        self.assertEqual(len(to_things([element('Same'), element('Same')], SCREEN)), 1)
        many = [element(f'B{i}') for i in range(400)]
        self.assertEqual(len(to_things(many, SCREEN)), 150)

    def test_the_place_is_a_fraction_of_the_screen(self):
        self.assertEqual(to_things([element('Mute')], SCREEN)[0]['rect'], {'x': 0.1, 'y': 0.2, 'w': 0.1, 'h': 0.1})
        self.assertTrue(in_sight((100, 100, 200, 150), [(0, 0, 120, 120)], SCREEN))


class Finding(unittest.TestCase):
    def test_by_id_then_by_name(self):
        action = {'name': 'Mute', 'names': ['Mute', 'Unmute'], 'control': 'Button', 'automation_id': 'mic'}
        renamed, by_id = element('Unmute'), element('Stummschalten', automation_id='mic')
        self.assertIs(pick([renamed, by_id], action), by_id)
        self.assertIs(pick([element('Mute', 'ListItem'), renamed], action), renamed)
        shared = [element('Other', automation_id='mic'), element('Another', automation_id='mic')]
        self.assertIsNone(pick(shared, action))


class Action(unittest.TestCase):
    def test_validation(self):
        good = {'type': 'button', 'process': 'discord.exe', 'name': 'Mute'}
        _check_action(good, {}, {})
        for change in ({'process': ''}, {'name': ''}, {'name': 'x' * 201}, {'names': 'Mute'}, {'window': 3}):
            with self.subTest(change), self.assertRaises(ValueError):
                _check_action({**good, **change}, {}, {})

    def test_preview(self):
        result = preview([{'type': 'button', 'process': 'discord.exe', 'name': 'Mute'}], {})
        self.assertEqual((result['ok'], result['steps'][0]['text']), (True, 'Press "Mute" in discord'))

    @linux_only
    def test_linux_says_it_needs_windows(self):
        for call in (load('grab').scan, lambda: load('grab').press({})):
            with self.assertRaisesRegex(ValueError, 'needs Windows'):
                call()

    @windows_only
    def test_scan_and_a_closed_program(self):
        found = load('grab').scan()
        self.assertTrue(found['image'].startswith(b'\x89PNG'))
        self.assertGreater(found['width'], 0)
        self.assertIsInstance(found['things'], list)
        with self.assertRaisesRegex(ValueError, 'Notrunning is not open'):
            load('grab').press({'type': 'button', 'process': 'notrunning.exe', 'name': 'Mute'})


if __name__ == '__main__':
    unittest.main()
