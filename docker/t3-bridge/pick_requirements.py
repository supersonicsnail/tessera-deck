"""Print the entries of a pip-compile lock file (with their hashes) for the named packages, so the image installs
exactly what the host is tested with. Usage: pick_requirements.py requirements.lock name [name ...]"""
import re
import sys


def pick(text: str, names: set[str]) -> str:
    out, keep, found = [], False, set()
    for line in text.splitlines():
        start = re.match(r'^([A-Za-z0-9_.-]+)==', line)
        if start:
            name = start.group(1).lower()
            keep = name in names
            if keep:
                found.add(name)
        elif not line.startswith(' '):
            keep = False
        if keep and not line.lstrip().startswith('#'):
            out.append(line)
    missing = names - found
    if missing:
        raise SystemExit(f'not in the lock file: {", ".join(sorted(missing))}')
    return '\n'.join(out) + '\n'


if __name__ == '__main__':
    with open(sys.argv[1], encoding='utf-8') as lock:
        sys.stdout.write(pick(lock.read(), {name.lower() for name in sys.argv[2:]}))
