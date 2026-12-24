"""Runs the tests of `python -m unittest discover -s tests` in several processes at once.

    python tests/run_parallel.py                             every test, one process per CPU
    python tests/run_parallel.py -j4 tests.test_wifi_link    only these names, as unittest takes them
    python tests/run_parallel.py --shard 2/4                 the second quarter; the four shards together are every test

Each process ("worker") asks for the next piece of work when it is done with the last one, the slowest first. A piece is a
test file, or part of one when the file would keep a worker busy for long. test_times.json has how long tests took
(--record writes it); it only decides the order and the shards, a test that is not in it still runs.

The exit code is 0 only when every test that was found has run and passed. A worker that dies or hangs is a failure of
the test it was running, and the tests behind it go to a new worker.
"""
import argparse
from collections import Counter
import faulthandler
import json
import os
from pathlib import Path
import secrets
import shutil
import signal
import socket
import socketserver
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import warnings

TESTS = Path(__file__).resolve().parent
ROOT = TESTS.parent
TIMES = TESTS / 'test_times.json'
SYSTEM = 'windows' if sys.platform == 'win32' else 'linux'
BAD = ('FAIL', 'ERROR', 'unexpected success')

# Tests that cannot share the machine with other tests: they run one by one after the rest. A name covers all below it.
RUN_ALONE = ()


def plain(name):
    """A test has one name, whether it was found by discovery (test_x) or given by name (tests.test_x)."""
    return name.removeprefix('tests.')


def covered(name, names):
    name = plain(name)
    return any(name == other or name.startswith(other + '.') for other in map(plain, names))


def flatten(suite):
    for item in suite:
        if isinstance(item, unittest.TestSuite):
            yield from flatten(item)
        else:
            yield item


# The worker

def load(source):
    """The tests of a source, always in the same order: a file (`test_x.py`, loaded as discovery does) or a name."""
    loader = unittest.TestLoader()
    if source.endswith('.py'):
        return list(flatten(loader.discover(str(TESTS), pattern=source)))
    return list(flatten(loader.loadTestsFromNames([source])))


class Result(unittest.TestResult):
    """Sends what happens to each test to the parent."""

    def __init__(self, send, timeout):
        super().__init__()
        self.send, self.timeout = send, timeout
        self.clear()

    def clear(self):
        self.problems, self.skips, self.status = [], [], 'ok'

    @staticmethod
    def printed():
        """How much was written so far: stdout and stderr of a worker are one file, which its child processes share."""
        sys.stdout.flush()
        sys.stderr.flush()
        return os.fstat(1).st_size

    def startTest(self, test):
        super().startTest(test)
        self.clear()
        self.position, self.started = self.printed(), time.perf_counter()
        self.send(event='start', index=test.parallel_index, position=self.position)
        faulthandler.dump_traceback_later(self.timeout, file=sys.__stderr__)  # shows where a test hangs, before the parent ends it

    def stopTest(self, test):
        faulthandler.cancel_dump_traceback_later()
        self.send(event='stop', index=test.parallel_index, status=self.status, seconds=time.perf_counter() - self.started,
                  problems=self.problems, skips=self.skips, position=self.position, end=self.printed())
        self.clear()
        super().stopTest(test)

    def note(self, test, status, text):
        owner = getattr(test, 'test_case', test)  # a subtest belongs to its test
        if hasattr(owner, 'parallel_index'):
            if status == 'skipped':
                self.skips.append(text)
            else:
                self.problems.append(f'{status}: {test}\n{text}')
            if self.status not in BAD:
                self.status = status
        else:  # setUpClass, setUpModule or their tear-down: no test of its own
            self.send(event='fixture', name=test.id(), status=status, text=text)

    def addError(self, test, err):
        self.note(test, 'ERROR', self._exc_info_to_string(err, test))

    def addFailure(self, test, err):
        self.note(test, 'FAIL', self._exc_info_to_string(err, test))

    def addSubTest(self, test, subtest, err):
        if err is not None:
            status = 'FAIL' if issubclass(err[0], test.failureException) else 'ERROR'
            self.note(subtest, status, self._exc_info_to_string(err, test))

    def addSkip(self, test, reason):
        self.note(test, 'skipped', reason)

    def addExpectedFailure(self, test, err):
        self.status = 'expected failure'

    def addUnexpectedSuccess(self, test):
        self.note(test, 'unexpected success', '')


def worker():
    sys.path[0] = os.getcwd()  # as with `python -m unittest`
    sys.path += [str(TESTS), str(ROOT / 'host')]  # some files count on a file before them for these, and here any may be first
    port, token, timeout = json.loads(sys.stdin.readline())
    faulthandler.enable()
    connection = socket.create_connection(('127.0.0.1', port))
    connection.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

    def send(**message):
        connection.sendall(json.dumps(message).encode() + b'\n')

    send(event='hello', token=token)
    # A server looks every half second whether it should stop, and some 200 tests start one and stop it. This only makes
    # them notice sooner.
    socketserver.BaseServer.serve_forever.__defaults__ = (0.02,)
    if not sys.warnoptions:
        warnings.simplefilter('default')  # as unittest's own runner does
    for line in connection.makefile(encoding='utf-8'):
        task = json.loads(line)
        if task['do'] == 'stop':
            break
        tests = load(task['source'])
        if task['do'] == 'list':
            send(event='done', ids=[test.id() for test in tests])
            continue
        chosen = []
        for index, name in task['tests']:
            if index >= len(tests) or tests[index].id() != name:
                raise RuntimeError(f'{name} is not where it was found in {task["source"]}')
            tests[index].parallel_index = index
            chosen.append(tests[index])
        del tests
        suite = unittest.TestSuite(chosen)
        del chosen  # the suite lets go of each test when it is done, as in a normal run
        with warnings.catch_warnings():
            suite.run(Result(send, timeout))
        send(event='done')


# The parent

class WorkerLost(Exception):
    pass


class Worker:
    def __init__(self, run, number):
        self.run, self.buffer, self.position = run, b'', 0
        self.log = run.folder / f'worker-{number}.log'
        command = [sys.executable, *[f'-W{option}' for option in sys.warnoptions]]
        if run.options.coverage:
            command += ['-m', 'coverage', 'run', '--parallel-mode', f'--data-file={run.folder / "coverage"}',
                        f'--source={run.options.coverage}', *([f'--omit={run.options.omit}'] if run.options.omit else [])]
        token = secrets.token_hex(16)
        with socket.create_server(('127.0.0.1', 0)) as server, open(self.log, 'wb') as log:
            self.process = subprocess.Popen([*command, str(Path(__file__).resolve()), '--worker'], stdin=subprocess.PIPE,
                                            stdout=log, stderr=log, start_new_session=os.name == 'posix')
            run.workers.append(self)
            try:
                self.process.stdin.write(json.dumps([server.getsockname()[1], token, run.options.timeout]).encode() + b'\n')
                self.process.stdin.close()
            except OSError:
                pass  # it died already; the loop below says so
            server.settimeout(1)
            deadline = time.monotonic() + 120
            while True:
                try:
                    self.connection = server.accept()[0]
                except TimeoutError:
                    if self.process.poll() is not None or time.monotonic() > deadline:
                        self.lose('did not start')
                    continue
                self.connection.settimeout(1)
                if self.read(30).get('token') == token:
                    break
                self.connection.close()

    def lose(self, what):
        self.kill()
        text = self.output(self.position, self.log.stat().st_size)[-20000:]
        raise WorkerLost(f'the worker process {what} (exit code {self.process.returncode}). What it printed:\n{text}')

    def kill(self):
        """The worker and what its tests started."""
        if os.name == 'posix':
            try:
                os.killpg(self.process.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
        elif self.process.poll() is None:
            subprocess.run(['taskkill', '/F', '/T', '/PID', str(self.process.pid)], capture_output=True)
        self.process.wait()

    def send(self, **message):
        try:
            self.connection.sendall(json.dumps(message).encode() + b'\n')
        except OSError:
            self.lose('died')

    def read(self, timeout):
        deadline = time.monotonic() + timeout
        while b'\n' not in self.buffer:
            try:
                data = self.connection.recv(1 << 16)
            except TimeoutError:
                if time.monotonic() > deadline:
                    self.lose(f'said nothing for {timeout:.0f} s and was ended')
                continue
            except OSError:
                data = b''
            if not data:
                try:
                    self.process.wait(10)
                except subprocess.TimeoutExpired:
                    pass
                self.lose('died')
            self.buffer += data
        line, _, self.buffer = self.buffer.partition(b'\n')
        return json.loads(line)

    def output(self, start, end):
        with open(self.log, 'rb') as log:
            log.seek(start)
            return log.read(end - start).decode('utf-8', 'replace').strip()

    def stop(self):
        """Lets the worker end by itself: coverage writes its data then."""
        self.send(do='stop')
        try:
            self.process.wait(60)
        except subprocess.TimeoutExpired:
            self.lose('did not end after its last test')
        if self.process.returncode:
            self.lose('ended badly after its last test')
        self.connection.close()


class Test:
    def __init__(self, source, index, name, weight=0.02):
        self.source, self.index, self.name, self.weight = source, index, name, weight
        self.group = name.rpartition('.')[0]
        self.status, self.seconds, self.text = None, 0.0, ''


def split(tests, limit):
    """Pieces of work of at most about `limit` seconds, each from one source: files, classes, and tests of a long class."""
    groups = {}
    for test in tests:
        groups.setdefault(test.source, {}).setdefault(test.group, []).append(test)
    pieces = []
    for classes in groups.values():
        piece, weight = [], 0.0
        for members in classes.values():
            whole = sum(test.weight for test in members) <= limit
            for part in [members] if whole else [[test] for test in members]:
                more = sum(test.weight for test in part)
                if piece and weight + more > limit:
                    pieces.append(piece)
                    piece, weight = [], 0.0
                piece = piece + part
                weight += more
        pieces.append(piece)
    return sorted(pieces, key=lambda piece: -sum(test.weight for test in piece))  # a stable sort: always the same result


def shard(tests, number, count):
    """The tests of shard `number` of `count`. Depends on nothing but the tests and their recorded times."""
    loads, chosen = [0.0] * count, []
    for piece in split(tests, max(sum(test.weight for test in tests) / count / 16, 1.0)):
        lightest = loads.index(min(loads))
        loads[lightest] += sum(test.weight for test in piece)
        if lightest == number - 1:
            chosen += piece
    chosen = set(map(id, chosen))
    return [test for test in tests if id(test) in chosen]


def read_times():
    try:
        return json.loads(TIMES.read_text('utf-8'))
    except FileNotFoundError:
        return {}


def give_weights(tests, times):
    """The recorded seconds of each test, from the other system if this one has none. Fast tests are not recorded."""
    known = {seen: seconds for system in sorted(times, key=lambda system: system == SYSTEM) for seen, seconds in times[system].items()}
    for test in tests:
        test.weight = known.get(plain(test.name), 0.02)


class Run:
    def __init__(self, options, folder):
        self.options, self.folder = options, folder
        self.lock = threading.Lock()
        self.workers, self.idle, self.problems, self.tests = [], [], [], []
        self.found, self.started, self.stopping = {}, 0, False

    def work(self, jobs, count, handle):
        """Gives the jobs out to `count` workers, in order. handle(worker, job) returns what is left of a job, or None."""
        jobs = list(jobs)
        busy = [0]

        def loop():
            worker = None
            while not self.stopping:
                with self.lock:
                    job = jobs.pop(0) if jobs else None
                    busy[0] += job is not None
                    if job is None and not busy[0]:
                        break
                if job is None:  # a lost worker may still give back the rest of its job
                    time.sleep(0.05)
                    continue
                left = None
                try:
                    worker = worker or self.idle_worker()
                    left = handle(worker, job)
                except WorkerLost as error:
                    worker = None
                    left = self.lost(job, str(error))
                except Exception as error:  # a fault of this script must not look like a pass
                    self.problem(f'run_parallel.py: {type(error).__name__}: {error}')
                    self.stopping = True
                finally:
                    with self.lock:
                        busy[0] -= 1
                        if left:
                            jobs.insert(0, left)
            if worker:
                with self.lock:
                    self.idle.append(worker)

        threads = [threading.Thread(target=loop, daemon=True) for _ in range(min(count, len(jobs)))]
        for thread in threads:
            thread.start()
        for thread in threads:
            while thread.is_alive():
                thread.join(0.5)  # in steps: Windows does not see Ctrl+C in a long wait

    def idle_worker(self):
        with self.lock:
            if self.idle:
                return self.idle.pop()
            self.started += 1
            number = self.started
        return Worker(self, number)

    def problem(self, text):
        with self.lock:
            self.problems.append(text)

    def lost(self, job, text):
        if isinstance(job, str):
            self.problem(f'{job} could not be loaded: {text}')
            return None
        waiting = [test for test in job if test.status is None]
        if not waiting:
            self.problem(text)
            return None
        self.finish(waiting[0], 'ERROR', 0.0, text)
        return waiting[1:]

    def list_source(self, worker, source):
        worker.send(do='list', source=source)
        found = worker.read(self.options.timeout)['ids']
        with self.lock:
            self.found[source] = found

    def run_piece(self, worker, piece):
        by_index = {test.index: test for test in piece}
        fixtures = []
        worker.send(do='run', source=piece[0].source, tests=[[test.index, test.name] for test in piece])
        while True:
            message = worker.read(self.options.timeout * 1.1 + 1)  # the worker shows where it hangs first
            if message['event'] == 'start':
                worker.position = message['position']
            elif message['event'] == 'stop':
                test = by_index[message['index']]
                text = '\n'.join(message['problems'])
                if message['status'] in BAD:
                    printed = worker.output(message['position'], message['end'])
                    text += f'\nWhat it printed:\n{printed}' if printed else ''
                else:
                    text = '; '.join(message['skips'])
                self.finish(test, message['status'], message['seconds'], text)
            elif message['event'] == 'fixture':
                fixtures.append(message)
                if message['status'] != 'skipped':
                    self.problem(f'{message["status"]}: {message["name"]}\n{message["text"]}')
            elif message['event'] == 'done':
                break
        for test in piece:  # the tests behind a setUpClass or setUpModule that failed or skipped
            if test.status is None:
                skips = [item for item in fixtures if item['status'] == 'skipped' and
                         item['name'].partition('(')[2].rstrip(')') in (test.group, test.group.rpartition('.')[0])]
                if skips:
                    self.finish(test, 'skipped', 0.0, skips[0]['text'])
                else:
                    self.finish(test, 'ERROR', 0.0, 'It did not run' + (': ' + fixtures[0]['name'] if fixtures else ''))

    def finish(self, test, status, seconds, text):
        with self.lock:
            if test.status is not None:
                self.problems.append(f'{test.name} ran twice')
            test.status, test.seconds, test.text = status, seconds, text
            print(f'{seconds:7.2f}s {test.name} ... {status}' + (f' {text!r}' if status == 'skipped' else ''), flush=True)

    def main(self):
        options, begin = self.options, time.monotonic()
        if options.names:
            sources = list(dict.fromkeys(options.names))
        else:
            sources = sorted(path.name for path in TESTS.glob('test*.py'))
            for package in TESTS.glob('*/__init__.py'):  # unittest would look into it, this script does not
                self.problem(f'{package.parent} is a package: its tests are not run. Remove its __init__.py')
        self.work(sources, options.jobs, self.list_source)
        everything = [Test(source, index, name)
                      for source in sources for index, name in enumerate(self.found.get(source, []))]
        give_weights(everything, read_times())
        tests = [test for test in everything if not covered(test.name, options.exclude)]
        if len(tests) < len(everything):
            print(f'{len(everything) - len(tests)} tests left out by --exclude')
        if options.shard:
            count = len(tests)
            tests = shard(tests, *options.shard)
            print(f'Shard {options.shard[0]}/{options.shard[1]}: {len(tests)} of {count} tests')
        self.tests = tests
        names = [*RUN_ALONE, *options.alone]
        alone = [test for test in tests if covered(test.name, names)]
        together = [test for test in tests if not covered(test.name, names)]
        listed = time.monotonic() - begin
        limit = max(sum(test.weight for test in together) / options.jobs / 8, 1.0)
        self.work(split(together, limit), options.jobs, self.run_piece)
        if alone and not self.stopping:
            print(f'{len(alone)} tests that run alone:')
            self.work(split(alone, limit), 1, self.run_piece)
        stops = [threading.Thread(target=self.stop_worker, args=(worker,)) for worker in self.idle]
        for thread in stops:
            thread.start()
        for thread in stops:
            thread.join()
        return self.report(len(tests), listed, time.monotonic() - begin)

    def stop_worker(self, worker):
        try:
            worker.stop()
        except WorkerLost as error:
            self.problem(str(error))

    def report(self, planned, listed, seconds):
        options, tests = self.options, self.tests
        counts = Counter(test.status for test in tests)
        ran = planned - counts[None]
        if ran != planned:
            self.problem(f'{planned} tests were found but {ran} ran. Missing: ' +
                         ', '.join(test.name for test in tests if test.status is None))
        if not planned:
            self.problem('No tests were found')
        if options.fail_on_skip and counts['skipped']:
            self.problem('Skipped, with --fail-on-skip:\n' + '\n'.join(
                f'{test.name}: {test.text}' for test in tests if test.status == 'skipped'))
        line = '-' * 70
        print(f'{line}\nSlowest:')
        for test in sorted(tests, key=lambda test: -test.seconds)[:options.slowest]:
            print(f'{test.seconds:7.2f}s {test.name}')
        for test in tests:
            if test.status in BAD:
                print(f'{"=" * 70}\n{test.status}: {test.name}\n{line}\n{test.text}')
        if options.coverage and not self.coverage():
            self.problem('The coverage report failed')
        for problem in self.problems:
            print(f'{"=" * 70}\n{problem}')
        bad = any(counts[status] for status in BAD) or self.problems
        details = [f'{key}={counts[status]}' for key, status in (
            ('failures', 'FAIL'), ('errors', 'ERROR'), ('unexpected successes', 'unexpected success'),
            ('skipped', 'skipped'), ('expected failures', 'expected failure')) if counts[status]]
        details += [f'other problems={len(self.problems)}'] if self.problems else []
        print(f'{line}\nRan {ran} tests in {seconds:.1f}s ({options.jobs} at once, {sum(test.seconds for test in tests):.1f}s '
              f'of tests, {listed:.1f}s to find them)\n\n{"FAILED" if bad else "OK"}'
              f'{" (" + ", ".join(details) + ")" if details else ""}', flush=True)
        if options.record and not bad:
            self.record()
        return 1 if bad else 0

    def coverage(self):
        """What `coverage run` and `coverage report` of one process would leave: .coverage and the table."""
        files = list(self.folder.glob('coverage.*'))
        if len(files) != self.started:
            self.problem(f'{self.started} workers left {len(files)} coverage files')
        sys.stdout.flush()
        tool = [sys.executable, '-m', 'coverage']
        limit = [] if self.options.fail_under is None else [f'--fail-under={self.options.fail_under}']
        return (subprocess.run([*tool, 'combine', '--quiet', *map(str, files)]).returncode == 0
                and subprocess.run([*tool, 'report', *limit]).returncode == 0)

    def record(self):
        times = read_times()
        mine = times.setdefault(SYSTEM, {})
        for test in self.tests:
            mine.pop(plain(test.name), None)
            if test.seconds >= 0.2:
                mine[plain(test.name)] = round(test.seconds, 1)
        TIMES.write_text(json.dumps(times, indent=1, sort_keys=True) + '\n', 'utf-8', newline='\n')


def shard_option(text):
    number, _, count = text.partition('/')
    if not (number.isdigit() and count.isdigit() and 1 <= int(number) <= int(count)):
        raise argparse.ArgumentTypeError('must be like 1/4')
    return int(number), int(count)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('names', nargs='*', help='modules, classes or tests; none: every test in tests/')
    parser.add_argument('-j', '--jobs', type=int, default=os.cpu_count() or 1, help='worker processes (default: one per CPU)')
    parser.add_argument('--shard', type=shard_option, metavar='I/N', help='only the tests of this shard')
    parser.add_argument('--alone', action='append', default=[], metavar='NAME', help='run this after the others, on its own')
    parser.add_argument('--exclude', action='append', default=[], metavar='NAME', help='leave this out')
    parser.add_argument('--fail-on-skip', action='store_true', help='a skipped test is a failure')
    parser.add_argument('--timeout', type=float, default=300, metavar='SECONDS', help='for one test (default: 300)')
    parser.add_argument('--slowest', type=int, default=15, metavar='N', help='how many slow tests to list')
    parser.add_argument('--record', action='store_true', help=f'write the times to {TIMES.name}')
    parser.add_argument('--coverage', metavar='SOURCE', help='measure this folder, as coverage run --source')
    parser.add_argument('--omit', metavar='PATTERNS', help='as coverage run --omit')
    parser.add_argument('--fail-under', type=float, metavar='PERCENT', help='as coverage report --fail-under')
    options = parser.parse_args()
    options.jobs = max(options.jobs, 1)
    sys.stdout.reconfigure(errors='backslashreplace')
    folder = Path(tempfile.mkdtemp(prefix='run-parallel-'))
    run = Run(options, folder)
    try:
        return run.main()
    except KeyboardInterrupt:
        print('Stopped')
        return 130
    finally:
        run.stopping = True
        for left in run.workers:
            if left.process.poll() is None:
                left.kill()
        shutil.rmtree(folder, ignore_errors=True)


if __name__ == '__main__':
    if sys.argv[1:] == ['--worker']:
        worker()
    else:
        sys.exit(main())
