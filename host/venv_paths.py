"""Where the project's own Python lives."""
from pathlib import Path

from platform_support import load

SCRIPTS = load('labels').VENV_SCRIPTS


def venv_python(root: Path, windowless: bool = False) -> Path:
    """The venv's python; `windowless` picks pythonw.exe (no console window)."""
    labels = load('labels')
    return Path(root) / 'host/.venv' / labels.VENV_SCRIPTS / (labels.VENV_PYTHON_WINDOWLESS if windowless else labels.VENV_PYTHON)
