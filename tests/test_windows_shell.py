"""The Windows shell from Python: what a shortcut starts, and the programs in the Start menu."""
import json
import os
from pathlib import Path
import subprocess
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from platform_marks import windows_only_module
windows_only_module(__name__)

from platform_windows import shell  # noqa: E402
from repo import temp_folder  # noqa: E402


def said(text):
    return patch.object(shell, '_powershell', return_value=SimpleNamespace(stdout=text))


class ShortcutTests(unittest.TestCase):
    def test_a_real_shortcut_gives_the_program_it_starts(self):
        link, program = temp_folder(self) / 'Größe & Co.lnk', Path(os.environ['SYSTEMROOT']) / 'System32' / 'notepad.exe'
        made = shell._powershell("$s = (New-Object -ComObject WScript.Shell).CreateShortcut($env:LINK); $s.TargetPath = $env:PROGRAM; $s.Save()",
                                 60, env=dict(os.environ, LINK=str(link), PROGRAM=str(program)))
        self.assertTrue(link.exists(), made.stderr)
        self.assertEqual(shell.shortcut_target(link).casefold(), str(program).casefold())

    def test_anything_else_is_its_own_target(self):
        with patch.object(shell, '_powershell') as powershell:
            self.assertEqual(shell.shortcut_target(r'C:\Apps\tool.exe'), r'C:\Apps\tool.exe')
        powershell.assert_not_called()

    def test_a_shortcut_that_cannot_be_read_is_its_own_target(self):
        with said(''):
            self.assertEqual(shell.shortcut_target(r'C:\broken.lnk'), r'C:\broken.lnk')
        with patch.object(shell, '_powershell', side_effect=subprocess.TimeoutExpired('powershell', 10)):
            self.assertEqual(shell.shortcut_target(r'C:\slow.lnk'), r'C:\slow.lnk')


class StartMenuTests(unittest.TestCase):
    def setUp(self):
        self.home = temp_folder(self)
        self.enterContext(patch.dict(os.environ, {name: str(self.home / name) for name in ('APPDATA', 'PROGRAMDATA', 'USERPROFILE', 'PUBLIC')}))

    def shortcut(self, *parts):
        path = self.home.joinpath(*parts)
        path.parent.mkdir(parents=True, exist_ok=True)
        path.touch()
        return str(path)

    def test_shortcuts_and_store_apps_are_one_list_without_doubles(self):
        mine = self.shortcut('APPDATA', 'Microsoft/Windows/Start Menu/Programs', 'Tools', 'zeta.lnk')
        self.shortcut('PROGRAMDATA', 'Microsoft/Windows/Start Menu/Programs', 'Zeta.lnk')
        desk = self.shortcut('PUBLIC', 'Desktop', 'Beta.lnk')
        self.shortcut('USERPROFILE', 'Desktop', 'Uninstall Beta.lnk')
        self.shortcut('USERPROFILE', 'Desktop', 'notes.txt')
        apps = [{'Name': 'Calculator', 'AppID': 'Microsoft.Calc!App'}, {'Name': 'BETA', 'AppID': 'x'}, {'Name': 'Nameless', 'AppID': ''}]
        with said(json.dumps(apps)):
            self.assertEqual(shell.scan_programs(), [
                {'name': 'Beta', 'target': desk}, {'name': 'Calculator', 'target': 'shell:AppsFolder\\Microsoft.Calc!App'},
                {'name': 'zeta', 'target': mine}])

    def test_one_store_app_comes_without_a_list_around_it(self):
        with said('{"Name": "Calculator", "AppID": "calc"}'):
            self.assertEqual([item['name'] for item in shell.scan_programs()], ['Calculator'])

    def test_the_shortcuts_stay_when_powershell_fails(self):
        self.shortcut('PUBLIC', 'Desktop', 'Beta.lnk')
        for answer in (said('not json'), said('[null]'), patch.object(shell, '_powershell', side_effect=OSError)):
            with answer:
                self.assertEqual([item['name'] for item in shell.scan_programs()], ['Beta'])


if __name__ == '__main__':
    unittest.main()
