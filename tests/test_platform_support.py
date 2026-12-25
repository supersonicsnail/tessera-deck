"""platform_windows loads without Windows too: the virtual panel's tests and the T3 bridge use shared modules on Linux."""
import json
import subprocess
import sys
import unittest

from repo import ROOT
import platform_support

PROBE = """
import importlib, json, sys
for name in sys.argv[1].split(','):
    sys.modules[name] = None  # the system library is missing
sys.path.insert(0, 'host')
failed = {}
for name in sys.argv[2:]:
    try:
        importlib.import_module(name)
    except Exception as exc:
        failed[name] = f'{type(exc).__name__}: {exc}'
print(json.dumps(failed))
"""
WINDOWS_ONLY = 'msvcrt,winreg,winsound,_winapi,win32pdh,win32api,win32con,win32gui,pycaw,comtypes,winrt'


class PlatformTests(unittest.TestCase):
    def test_load_gives_a_module_of_platform_windows(self):
        self.assertEqual(platform_support.load('autostart').__name__, 'platform_windows.autostart')

    @unittest.skipIf(platform_support.IS_WINDOWS, 'subprocess and others need these libraries on Windows; here they are missing for real')
    def test_the_modules_import_without_the_windows_libraries(self):
        names = sorted(f'platform_windows.{path.stem}' for path in (ROOT / 'host/platform_windows').glob('*.py'))
        result = subprocess.run([sys.executable, '-I', '-c', PROBE, WINDOWS_ONLY, *names], cwd=ROOT,
                                capture_output=True, text=True, timeout=120)
        self.assertEqual(result.returncode, 0, result.stderr[-500:])
        self.assertEqual(json.loads(result.stdout.splitlines()[-1]), {})


if __name__ == '__main__':
    unittest.main()
