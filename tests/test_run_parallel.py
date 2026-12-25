"""tests/run_parallel.py on a small folder of tests of its own: no test may get lost, and nothing bad may look like a pass."""
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

RUNNER = Path(__file__).resolve().parent / 'run_parallel.py'
GOOD = """
import unittest
class First(unittest.TestCase):
    def test_a(self): pass
    def test_b(self): pass
    def test_c(self): pass
class Second(unittest.TestCase):
    def test_a(self): pass
    @unittest.skip('not today')
    def test_skip(self): pass
"""
BAD = """
import os, time, unittest
class Bad(unittest.TestCase):
    def test_1_ok(self): pass
    def test_2_fails(self):
        print('printed by the test')
        self.fail('wrong')
    def test_3_one_subtest_fails(self):
        for i in range(3):
            with self.subTest(i=i): self.assertNotEqual(i, 1)
    def test_4_ends_the_process(self): os._exit(0)
    def test_5_hangs(self): time.sleep(100)
    def test_6_ok(self): pass
    @unittest.expectedFailure
    def test_7_passes_unexpectedly(self): pass
class NoSetUp(unittest.TestCase):
    @classmethod
    def setUpClass(cls): raise ValueError('no set-up')
    def test_never_runs(self): pass
"""


class RunParallelTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        (self.root / 'tests').mkdir()
        shutil.copy(RUNNER, self.root / 'tests')

    def write(self, **files):
        for name, text in files.items():
            (self.root / 'tests' / f'{name}.py').write_text(text, 'utf-8')

    def run_tests(self, *options):
        """The exit code, {test: outcome} and everything printed."""
        result = subprocess.run([sys.executable, 'tests/run_parallel.py', '-j2', *options], cwd=self.root,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=120)
        lines = re.findall(r'^ *[\d.]+s (\S+) \.\.\. (.+)$', result.stdout, re.MULTILINE)
        self.assertEqual(len(lines), len(dict(lines)), result.stdout)
        return result.returncode, dict(lines), result.stdout

    def test_it_runs_what_unittest_runs(self):
        self.write(test_good=GOOD, test_more=GOOD, helper='raise SystemExit("not a test file")')
        code, outcomes, printed = self.run_tests()
        self.assertEqual(code, 0, printed)
        self.assertEqual(outcomes, {f'{file}.{name}': "skipped 'not today'" if 'skip' in name else 'ok'
                                    for file in ('test_good', 'test_more')
                                    for name in ('First.test_a', 'First.test_b', 'First.test_c', 'Second.test_a', 'Second.test_skip')})
        self.assertIn('Ran 10 tests', printed)
        self.assertIn('OK (skipped=2)', printed)
        serial = subprocess.run([sys.executable, '-m', 'unittest', 'discover', '-s', 'tests'], cwd=self.root,
                                capture_output=True, text=True, timeout=60)
        self.assertIn('Ran 10 tests', serial.stderr)
        code, outcomes, printed = self.run_tests('--fail-on-skip', 'tests.test_good')
        self.assertEqual((code, len(outcomes)), (1, 5), printed)

    def test_every_kind_of_failure_is_reported_and_the_tests_behind_it_still_run(self):
        self.write(test_bad=BAD, test_good=GOOD, test_import='import no_such_module')
        code, outcomes, printed = self.run_tests('--timeout', '2')
        self.assertEqual(code, 1)
        self.assertEqual({name.rpartition('.')[2]: outcome for name, outcome in outcomes.items() if 'test_good' not in name}, {
            'test_1_ok': 'ok', 'test_2_fails': 'FAIL', 'test_3_one_subtest_fails': 'FAIL', 'test_4_ends_the_process': 'ERROR',
            'test_5_hangs': 'ERROR', 'test_6_ok': 'ok', 'test_7_passes_unexpectedly': 'unexpected success',
            'test_never_runs': 'ERROR', 'test_import': 'ERROR'})
        self.assertEqual(sum('test_good' in name for name in outcomes), 5)
        for text in ('AssertionError: wrong', 'printed by the test', '(i=1)', 'died (exit code 0)', 'in test_5_hangs',
                     'ValueError: no set-up', "No module named 'no_such_module'", 'FAILED (failures=2, errors=4'):
            self.assertIn(text, printed)

    def test_the_shards_together_are_every_test_once(self):
        self.write(test_good=GOOD, test_more=GOOD, test_third=GOOD)
        (self.root / 'tests/test_times.json').write_text(json.dumps({'linux': {'test_good.First.test_a': 9, 'test_more.First.test_b': 5}}))
        shards = [self.run_tests('--shard', f'{number}/3') for number in (1, 2, 3)]
        self.assertEqual([code for code, _, _ in shards], [0, 0, 0])
        names = [name for _, outcomes, _ in shards for name in outcomes]
        self.assertEqual((len(names), len(set(names))), (15, 15))
        alone = next(outcomes for _, outcomes, _ in shards if 'test_good.First.test_a' in outcomes)
        self.assertEqual(len(alone), 1, 'the 9 s test fills a shard')

    def test_a_test_that_runs_alone_comes_last_and_an_excluded_one_is_counted(self):
        self.write(test_good=GOOD)
        code, outcomes, printed = self.run_tests('--alone', 'test_good.First', '--exclude', 'tests.test_good.Second.test_a')
        self.assertEqual(code, 0, printed)
        self.assertEqual(list(outcomes), ['test_good.Second.test_skip', *(f'test_good.First.test_{letter}' for letter in 'abc')])
        self.assertIn('1 tests left out by --exclude', printed)

    def test_no_tests_is_a_failure(self):
        self.assertEqual(self.run_tests()[0], 1)
        self.write(test_empty='')
        self.assertEqual(self.run_tests()[0], 1)

    def test_a_test_that_did_not_run_is_a_failure(self):
        self.write(test_good=GOOD)
        runner = self.root / 'tests/run_parallel.py'
        text = runner.read_text('utf-8')
        broken = text.replace('pieces.append(piece)\n    return', 'pieces.append(piece[1:])\n    return')
        self.assertNotEqual(broken, text)
        runner.write_text(broken, 'utf-8')
        code, outcomes, printed = self.run_tests()
        self.assertEqual((code, len(outcomes)), (1, 4), printed)
        self.assertIn('5 tests were found but 4 ran. Missing: test_good.First.test_a', printed)


if __name__ == '__main__':
    unittest.main()
