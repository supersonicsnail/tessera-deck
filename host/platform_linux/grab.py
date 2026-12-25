"""Grabbing buttons from the desktop needs Windows; on Linux both functions say so."""

NEEDS_WINDOWS = 'Grabbing and pressing buttons inside other programs needs Windows'


def scan() -> dict:
    raise ValueError(NEEDS_WINDOWS)


def press(action: dict) -> None:
    raise ValueError(NEEDS_WINDOWS)
