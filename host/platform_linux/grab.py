"""Grabbing buttons from the desktop needs Windows; on Linux both functions say so."""

NEEDS_WINDOWS = 'Grabbing and pressing buttons inside other programs needs Windows'


def scan() -> dict:
    raise ValueError(NEEDS_WINDOWS)


def press(action: dict) -> None:
    raise ValueError(NEEDS_WINDOWS)


def listen_for_shortcut(pressed):
    """There is no desktop grabbing here, so there is no shortcut for it either."""
