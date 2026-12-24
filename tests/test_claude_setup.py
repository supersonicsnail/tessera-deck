"""Connecting Claude Code: Tessera's hooks are added and removed without touching anything else.

The PermissionRequest hook (the panel answering Claude's questions) went with the agents screen: it is never added
any more, only found and removed. old_install() writes what an older Tessera installed."""
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'host'))
import adapters
import claude_setup

PYTHON, DECKCTL = Path('C:/py/python.exe'), Path('C:/tessera/host/deckctl.py')
OTHER = {'matcher': '*', 'hooks': [{'type': 'command', 'command': 'other-tool --log'}]}


def old_install(events, python, deckctl, home):
    """The hooks an older Tessera installed with both parts on: the event hooks and the PermissionRequest hook."""
    claude_setup.update(events, False, python, deckctl, home)
    path = claude_setup.settings_path(home)
    document = json.loads(path.read_text(encoding='utf-8')) if path.exists() else {}
    command = adapters.deckctl_command(python, deckctl).removesuffix('adapter claude') + 'permission'
    document.setdefault('hooks', {}).setdefault('PermissionRequest', []).append(
        {'matcher': '', 'hooks': [{'type': 'command', 'timeout': 30, 'command': command}]})
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(document), encoding='utf-8')


class SetupTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.home = Path(self.directory.name)
        (self.home / '.claude').mkdir()
        self.file = self.home / '.claude' / 'settings.json'

    def write(self, document):
        self.file.write_text(json.dumps(document), encoding='utf-8')

    def update(self, events, allow):
        return claude_setup.update(events, allow, PYTHON, DECKCTL, self.home)

    def test_the_event_hooks_are_installed_and_other_hooks_and_settings_stay(self):
        self.write({'model': 'opus', 'hooks': {'PreToolUse': [OTHER], 'Stop': [OTHER]}})
        self.assertEqual(self.update(True, False), {'events': True, 'permission': False})
        document = json.loads(self.file.read_text(encoding='utf-8'))
        self.assertEqual(document['model'], 'opus')
        self.assertIn(OTHER, document['hooks']['PreToolUse'])
        self.assertEqual(len(document['hooks']['PreToolUse']), 2)
        self.assertNotIn('PermissionRequest', document['hooks'])

    def test_the_permission_hook_is_never_added_and_an_old_one_is_taken_out(self):
        with self.assertRaisesRegex(ValueError, 'T3'):
            self.update(True, True)
        self.write({'hooks': {'PreToolUse': [OTHER]}})
        old_install(True, PYTHON, DECKCTL, self.home)
        self.assertEqual(claude_setup.state(self.home), {'events': True, 'permission': True})
        self.assertEqual(self.update(True, False), {'events': True, 'permission': False})
        self.assertNotIn('PermissionRequest', json.loads(self.file.read_text(encoding='utf-8'))['hooks'])

    def test_running_it_twice_changes_nothing_and_removing_restores_the_original(self):
        original = {'hooks': {'PreToolUse': [OTHER]}}
        self.write(original)
        self.update(True, False)
        once = self.file.read_text(encoding='utf-8')
        self.update(True, False)
        self.assertEqual(self.file.read_text(encoding='utf-8'), once)
        self.assertEqual(self.update(False, False), {'events': False, 'permission': False})
        self.assertEqual(json.loads(self.file.read_text(encoding='utf-8')), original)

    def test_a_backup_is_kept_and_an_unreadable_file_is_never_touched(self):
        self.write({'hooks': {}})
        self.update(True, False)
        self.assertTrue(list((self.home / '.claude').glob('settings.tessera-backup-*.json')))
        self.file.write_text('{broken', encoding='utf-8')
        with self.assertRaises(ValueError):
            self.update(True, True)
        self.assertEqual(self.file.read_text(encoding='utf-8'), '{broken')

    @unittest.skipIf(os.name == 'nt', 'Windows has no permission bits')
    def test_backups_and_temp_files_are_private_and_settings_keep_their_mode(self):
        replace = os.replace
        replaced = []

        def swap(source, target):
            replaced.append(Path(source).stat().st_mode & 0o777)
            replace(source, target)

        for mode in (0o600, 0o644):
            with self.subTest(mode=oct(mode)):
                self.write({'env': {'TOKEN': 'secret'}})
                self.file.chmod(mode)
                replaced.clear()
                old = os.umask(0)  # the least private default an account can have
                try:
                    with patch.object(claude_setup.os, 'replace', swap):
                        self.update(True, False)
                finally:
                    os.umask(old)
                self.assertEqual(replaced, [0o600])
                self.assertEqual(self.file.stat().st_mode & 0o777, mode)
                backups = list(self.file.parent.glob('settings.tessera-backup-*.json'))
                self.assertEqual(len(backups), 1)
                for backup in backups:
                    self.assertEqual(backup.stat().st_mode & 0o777, 0o600)
                    backup.unlink()

    def test_a_file_waiting_at_the_old_temporary_name_is_left_alone(self):
        self.write({'model': 'opus'})
        bait = self.file.with_suffix('.tmp')
        bait.write_text('mine', encoding='utf-8')
        self.update(True, False)
        self.assertEqual(bait.read_text(encoding='utf-8'), 'mine')
        self.assertTrue(claude_setup.state(self.home)['events'])
        self.assertEqual(list(self.file.parent.glob('settings.json.*')), [])

    def test_two_changes_in_the_same_second_keep_the_original_in_a_backup(self):
        original = {'model': 'opus'}
        self.write(original)
        with patch.object(claude_setup.time, 'strftime', return_value='20260101-120000'):
            self.update(True, False)
            self.update(False, False)
        backups = sorted((self.home / '.claude').glob('settings.tessera-backup-*.json'))
        self.assertEqual(len(backups), 2)
        self.assertIn(original, [json.loads(item.read_text(encoding='utf-8')) for item in backups])

    def test_a_missing_file_is_created_and_the_events_cover_what_the_adapter_reads(self):
        self.assertEqual(claude_setup.state(self.home), {'events': False, 'permission': False})
        self.update(True, False)
        hooks = json.loads(self.file.read_text(encoding='utf-8'))['hooks']
        self.assertEqual(set(hooks), set(adapters.CLAUDE_EVENTS))


    def test_hooks_that_run_another_folders_deckctl_do_not_count_as_on(self):
        # after Tessera moves to a new folder the old hooks still run the old copy, which is not what the user switched on
        old, new = Path('D:/old/host/deckctl.py'), Path('D:/new/host/deckctl.py')
        old_install(True, Path('D:/old/python.exe'), old, self.home)
        self.assertEqual(claude_setup.state(self.home, new), {'events': False, 'permission': False})
        self.assertEqual(claude_setup.state(self.home, old), {'events': True, 'permission': True})

    def test_switching_on_from_the_new_folder_replaces_the_old_folders_hooks(self):
        old, new = Path('D:/old/host/deckctl.py'), Path('D:/new/host/deckctl.py')
        old_install(True, Path('D:/old/python.exe'), old, self.home)
        claude_setup.update(True, False, Path('D:/new/python.exe'), new, self.home)
        commands = [hook['command'] for group in json.loads(self.file.read_text(encoding='utf-8'))['hooks'].values()
                    for entry in group for hook in entry['hooks']]
        self.assertTrue(commands)
        self.assertFalse([command for command in commands if str(old) in command])
        self.assertEqual(claude_setup.state(self.home, new), {'events': True, 'permission': False})

    def test_removing_for_one_folder_leaves_another_folders_hooks(self):
        old, new = Path('D:/old/host/deckctl.py'), Path('D:/new/host/deckctl.py')
        old_install(True, Path('D:/new/python.exe'), new, self.home)
        claude_setup.update(False, False, Path('D:/old/python.exe'), old, self.home, only_this=True)
        self.assertEqual(claude_setup.state(self.home, new), {'events': True, 'permission': True})
        claude_setup.update(False, False, Path('D:/new/python.exe'), new, self.home, only_this=True)
        self.assertEqual(claude_setup.state(self.home), {'events': False, 'permission': False})


if __name__ == '__main__':
    unittest.main()
