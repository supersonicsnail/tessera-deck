"""The script types a script step can run, and how a script path is written. What runs each type
is in platform_windows/programs.py (py launcher, cmd, AutoHotkey ...)."""
import re

SCRIPT_SUFFIXES = ('.py', '.pyw', '.ps1', '.bat', '.cmd', '.ahk', '.js')
BATCH_SUFFIXES = ('.bat', '.cmd')
SCRIPT_VARIABLE = re.compile(r'%([^%\s]+)%')  # %NAME% only: $NAME is a legal folder name, so expandvars is not used


def script_text(path: str) -> str:
    """A script step's path as typed: without the spaces around it and the quotes of Explorer's Copy as path."""
    return path.strip().strip('"').strip()
