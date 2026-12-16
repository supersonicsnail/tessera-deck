"""Clock format for the Linux companion."""
import locale
import os
import subprocess
import time


def clock_format() -> str:
    """Follow the session's regional time format, with the desktop preference on GNOME."""
    now = time.monotonic()
    if now < getattr(clock_format, 'expires', 0):
        return clock_format.cached
    pattern = locale.nl_langinfo(locale.T_FMT)
    try:
        # Read LC_TIME in a child, avoiding a process-wide locale change on the host's worker threads.
        if 'GNOME' in os.environ.get('XDG_CURRENT_DESKTOP', '').upper():
            result = subprocess.run(['gsettings', 'get', 'org.gnome.desktop.interface', 'clock-format'],
                                    capture_output=True, text=True, timeout=1, check=False)
            if result.stdout.strip() in ("'12h'", "'24h'"):
                pattern = '%I' if '12h' in result.stdout else '%H'
        else:
            result = subprocess.run(['locale', 't_fmt'], capture_output=True, text=True, timeout=1, check=False)
            if result.returncode == 0:
                pattern = result.stdout
    except (OSError, subprocess.TimeoutExpired):
        pass
    clock_format.cached = '12h' if any(token in pattern for token in ('%I', '%l', '%r', '%p')) else '24h'
    clock_format.expires = now + 60
    return clock_format.cached
