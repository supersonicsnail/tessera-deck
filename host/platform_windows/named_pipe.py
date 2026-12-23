"""Non-blocking availability check for Windows named pipes (used by Discord IPC)."""
import ctypes


def peek(stream) -> int:
    """Return the number of bytes available to read from a Windows named pipe without blocking."""
    import msvcrt

    available = ctypes.c_ulong()
    handle = ctypes.c_void_p(msvcrt.get_osfhandle(stream.fileno()))
    if not ctypes.windll.kernel32.PeekNamedPipe(handle, None, 0, None, ctypes.byref(available), None):
        raise ConnectionError('Named pipe closed')
    return int(available.value)
