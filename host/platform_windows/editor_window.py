"""The editor's own window on Windows: a WebView2 window with the taskbar identity, the work-area fit and raising an
editor that is already open."""
import logging
import os
import threading

APP_USER_MODEL_ID = 'Tessera.Editor'


def _user32():
    """user32 with the types of the calls made here and in bring_to_front. Without them ctypes passes a window handle as
    a 32-bit int: a handle above that raises, and one read back can differ from the same handle in a callback."""
    import ctypes
    from ctypes import wintypes
    user32 = ctypes.WinDLL('user32', use_last_error=True)
    handle, number = wintypes.HWND, ctypes.c_int
    for name, result, arguments in (
            ('GetWindowThreadProcessId', wintypes.DWORD, [handle, ctypes.POINTER(wintypes.DWORD)]),
            ('IsWindowVisible', wintypes.BOOL, [handle]), ('GetWindowTextLengthW', number, [handle]),
            ('GetWindowTextW', number, [handle, wintypes.LPWSTR, number]), ('IsIconic', wintypes.BOOL, [handle]),
            ('ShowWindow', wintypes.BOOL, [handle, number]), ('SetForegroundWindow', wintypes.BOOL, [handle]),
            ('GetForegroundWindow', handle, []), ('BringWindowToTop', wintypes.BOOL, [handle]),
            ('SetWindowPos', wintypes.BOOL, [handle, handle, number, number, number, number, wintypes.UINT])):
        function = getattr(user32, name)
        function.restype, function.argtypes = result, arguments
    return user32


def _editor_window(user32, pid):
    """The visible window of process `pid` titled Tessera, or None. An Explorer window of a folder named Tessera has
    the same title, so the title alone is not enough."""
    import ctypes
    from ctypes import wintypes
    found = []
    callback_type = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

    @callback_type
    def visit(hwnd, _):
        owner = wintypes.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid and user32.IsWindowVisible(hwnd):
            length = user32.GetWindowTextLengthW(hwnd)
            title = ctypes.create_unicode_buffer(length + 1)
            user32.GetWindowTextW(hwnd, title, length + 1)
            if title.value == 'Tessera':
                found.append(hwnd)
                return False
        return True

    user32.EnumWindows.argtypes = [callback_type, wintypes.LPARAM]
    user32.EnumWindows(visit, 0)
    return found[0] if found else None


def activate_window(pid):
    """Restore the existing native editor instead of opening a duplicate."""
    if os.name != 'nt':
        return False
    try:
        user32 = _user32()
        window = _editor_window(user32, pid)
        if window is None:
            return False
        from platform_windows.input import bring_to_front
        bring_to_front(user32, window)
        return True
    except (AttributeError, OSError, ValueError):
        return False


def brand_taskbar_identity():
    """Give this process its own Windows identity.

    Without one, Windows groups the editor window under pythonw.exe and shows the Python
    file icon on the taskbar instead of the window's own icon.
    """
    if os.name != 'nt':
        return
    import ctypes
    try:
        ctypes.windll.shell32.SetCurrentProcessExplicitAppUserModelID(APP_USER_MODEL_ID)
    except (AttributeError, OSError):
        pass


def fit_to_work_area(window):
    """Fill the screen without covering the taskbar: a maximized WebView2 window can end up under it."""
    try:
        import ctypes
        from ctypes import wintypes
        window.events.shown.wait(15)
        user32 = _user32()
        area = wintypes.RECT()
        if not user32.SystemParametersInfoW(0x30, 0, ctypes.byref(area), 0):  # SPI_GETWORKAREA: the screen minus the taskbar
            return
        handle = _editor_window(user32, os.getpid())
        if handle:
            user32.ShowWindow(handle, 9)  # SW_RESTORE, so the size below applies
            user32.SetWindowPos(handle, None, area.left, area.top, area.right - area.left, area.bottom - area.top, 0x0044)  # no z-order change, show
    except (AttributeError, OSError, ValueError):
        pass


def make_closing():
    """The window's closing handler. WebView2 never runs the page's beforeunload, so the page is asked here: it sends the
    edit that is still waiting for its timer, and if anything is left unsaved the user decides. The question runs on its
    own thread because the handler runs on the window's thread, which the page's answer needs."""
    asked, leaving = threading.Event(), threading.Event()

    def ask(window):
        try:
            answer, got = [], threading.Event()
            window.evaluate_js('flushBeforeClose()', lambda result: (answer.append(result), got.set()))
            got.wait(8)
            if answer and answer[0] is True and not window.create_confirmation_dialog(
                    'Tessera', 'Some changes are not saved. Close the editor and lose them?'):
                return
            leaving.set()
            window.destroy()
        except Exception:
            logging.getLogger(__name__).warning('Could not ask the editor page before closing', exc_info=True)
            leaving.set()
            window.destroy()
        finally:
            asked.clear()

    def closing(window, geometry, save_geometry):
        if leaving.is_set():
            return None
        if not asked.is_set():
            asked.set()
            save_geometry(dict(geometry))
            threading.Thread(target=ask, args=(window,), daemon=True).start()
        return False
    return closing


def open_native_window(url, geometry_of, save_geometry, min_window, root):
    """Open the editor in a native WebView2 window. True when the window was shown and closed; False on any failure
    (the caller then opens a browser). `geometry_of(screen)` and `save_geometry(dict)` remember the last size and place."""
    if os.name != 'nt':
        return False  # the caller opens a browser tab
    brand_taskbar_identity()
    closing = make_closing()
    try:
        import webview
        webview.settings['ALLOW_DOWNLOADS'] = True  # Export saves through a download; pywebview cancels them all without this
        screen = webview.screens[0]
        width, height, x, y = geometry_of(screen)
        window = webview.create_window('Tessera', url, width=width, height=height, x=x, y=y,
                                       min_size=(min(min_window[0], screen.width), min(min_window[1], screen.height)),
                                       background_color='#0A0E10', text_select=True)
        # Remember the last size and place: the events give logical pixels, the same units create_window takes.
        geometry = {}
        window.events.resized += lambda width, height: geometry.update(width=width, height=height)
        window.events.moved += lambda x, y: geometry.update(x=x, y=y)
        window.events.closing += lambda: closing(window, geometry, save_geometry)
        webview.start(fit_to_work_area if x is None else None, (window,), private_mode=True,
                      storage_path=str(root / 'host/.webview-data'), icon=str(root / 'host/tessera.ico'))
        return True
    except Exception:
        logging.getLogger(__name__).warning('WebView2 window failed; using the browser', exc_info=True)
    return False


def open_page_window(url, opened, root, size=None):
    """Show a page until its window is closed: True. False when that fails. With a `size` it is a normal window (the
    Workbench), without one it covers the whole screen ("Make keys from Windows").
    `opened(window)` gets the window, whose hide, show and destroy the server uses."""
    if os.name != 'nt':
        return False
    brand_taskbar_identity()
    try:
        import webview
        if size:
            screen = webview.screens[0]
            shape = {'width': min(size[0], screen.width), 'height': min(size[1], screen.height), 'text_select': True}
        else:
            shape = {'fullscreen': True, 'frameless': True, 'easy_drag': False}
        window = webview.create_window('Tessera', url, background_color='#0A0E10', **shape)
        opened(window)
        window.events.shown += lambda: activate_window(os.getpid())
        webview.start(private_mode=True, storage_path=str(root / ('host/.webview-bench' if size else 'host/.webview-grab')),
                      icon=str(root / 'host/tessera.ico'))
        return True
    except Exception:
        logging.getLogger(__name__).warning('The page window failed; using the browser', exc_info=True)
    return False
