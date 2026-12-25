"""How the host names programs: with `.exe` (spotify.exe). `plain()` is the form for comparing; `SUFFIX` goes into the
patterns that check a name.
"""
from platform_support import load

SUFFIX = load('labels').PROGRAM_SUFFIX


def plain(name: str) -> str:
    name = (name or '').strip().lower()
    return name[:-4] if name.endswith('.exe') else name
