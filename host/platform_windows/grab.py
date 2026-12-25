"""Reading the buttons on the Windows desktop, and pressing one later without bringing its program to the front.

UI Automation runs on a thread of its own: it needs COM and real pixels, and a program that hangs must not hang the host.
"""
from __future__ import annotations

import ctypes
import io
import ntpath
import os
import threading
import time
from ctypes import wintypes
from pathlib import Path

from grab_map import pick, program_title, to_things

SCAN_SECONDS = 3.0
CONTROLS = {50000: 'Button', 50002: 'CheckBox', 50005: 'Hyperlink', 50007: 'ListItem', 50011: 'MenuItem',
            50013: 'RadioButton', 50015: 'Slider', 50019: 'TabItem', 50024: 'TreeItem', 50029: 'DataItem',
            50031: 'SplitButton'}
NAME, CONTROL, AUTOMATION_ID, RECT, OFFSCREEN = 30005, 30003, 30011, 30001, 30022
PRESSABLE = (30031, 30041, 30036, 30033)  # has Invoke, Toggle, SelectionItem, RangeValue
SUBTREE = 4
TASKBAR, DESKTOP = ('Shell_TrayWnd',), ('Progman', 'WorkerW')
FRAME_HOST = 'applicationframehost.exe'  # owns the windows of every Store app, so the title tells them apart


def _on_thread(work, seconds):
    """Run work() on a new thread with COM and per-monitor pixels; pass on its result or its error."""
    result = {}

    def body():
        try:
            set_dpi = ctypes.WinDLL('user32').SetThreadDpiAwarenessContext
            set_dpi.argtypes, set_dpi.restype = [ctypes.c_void_p], ctypes.c_void_p
            set_dpi(ctypes.c_void_p(-4))
        except (AttributeError, OSError):
            pass  # older Windows 10: the picture and the places still use the same pixels
        try:
            import comtypes
            comtypes.CoInitialize()
            try:
                result['value'] = work()
            finally:
                comtypes.CoUninitialize()
        except Exception as exc:  # handed to the caller below
            result['error'] = exc

    thread = threading.Thread(target=body, name='grab', daemon=True)
    thread.start()
    thread.join(seconds)
    if thread.is_alive():
        raise ValueError('The program did not answer in time')
    if 'error' in result:
        error = result['error']
        if isinstance(error, (ValueError, ImportError)):
            raise error
        raise ValueError(f'Windows did not allow it: {error}') from error
    return result['value']


def _automation():
    import comtypes.client
    comtypes.client.GetModule('UIAutomationCore.dll')
    from comtypes.gen import UIAutomationClient as uia
    try:
        client = comtypes.client.CreateObject('{e22ad333-b25f-460c-83d0-0581107395c9}', interface=uia.IUIAutomation2)
        client.ConnectionTimeout = client.TransactionTimeout = 1000  # ms: a hung program costs one second, not twenty
    except (OSError, AttributeError):
        client = comtypes.client.CreateObject('{ff48dba4-60ef-4201-aa87-54103eef594e}', interface=uia.IUIAutomation)
    return client, uia


def _process_name(pid):
    kernel = ctypes.WinDLL('kernel32')
    kernel.OpenProcess.restype = wintypes.HANDLE
    kernel.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    kernel.CloseHandle.argtypes = [wintypes.HANDLE]
    kernel.QueryFullProcessImageNameW.argtypes = [wintypes.HANDLE, wintypes.DWORD, wintypes.LPWSTR,
                                                  ctypes.POINTER(wintypes.DWORD)]
    handle = kernel.OpenProcess(0x1000, False, pid)
    if not handle:
        return ''
    try:
        text, size = ctypes.create_unicode_buffer(1024), wintypes.DWORD(1024)
        return ntpath.basename(text.value) if kernel.QueryFullProcessImageNameW(handle, 0, text, ctypes.byref(size)) else ''
    finally:
        kernel.CloseHandle(handle)


def _windows():
    """Visible top-level windows, topmost first."""
    user, dwm = ctypes.WinDLL('user32'), ctypes.WinDLL('dwmapi')
    handles = []
    callback_type = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    user.EnumWindows.argtypes = [callback_type, wintypes.LPARAM]
    for name in ('IsWindowVisible', 'IsIconic'):
        getattr(user, name).argtypes = [wintypes.HWND]
    for name in ('GetWindowTextW', 'GetClassNameW'):
        getattr(user, name).argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
    user.GetWindowRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
    user.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
    user.GetWindowLongW.argtypes = [wintypes.HWND, ctypes.c_int]
    dwm.DwmGetWindowAttribute.argtypes = [wintypes.HWND, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD]
    callback = callback_type(lambda hwnd, _: handles.append(hwnd) or True)
    user.EnumWindows(callback, 0)
    found = []
    for hwnd in handles:
        cloaked = wintypes.DWORD()
        dwm.DwmGetWindowAttribute(hwnd, 14, ctypes.byref(cloaked), 4)
        if not user.IsWindowVisible(hwnd) or cloaked.value:
            continue
        title, kind = ctypes.create_unicode_buffer(512), ctypes.create_unicode_buffer(256)
        user.GetWindowTextW(hwnd, title, 512)
        user.GetClassNameW(hwnd, kind, 256)
        rect, pid = wintypes.RECT(), wintypes.DWORD()
        # the frame Windows draws, without the invisible resize border
        if dwm.DwmGetWindowAttribute(hwnd, 9, ctypes.byref(rect), ctypes.sizeof(rect)):
            user.GetWindowRect(hwnd, ctypes.byref(rect))
        user.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        place = 'taskbar' if kind.value in TASKBAR else 'desktop' if kind.value in DESKTOP else ''
        found.append({'hwnd': hwnd, 'title': title.value, 'place': place, 'pid': pid.value,
                      'process': _process_name(pid.value), 'minimised': bool(user.IsIconic(hwnd)),
                      'see_through': bool(user.GetWindowLongW(hwnd, -20) & 0x20),  # clicks pass through an overlay
                      'rect': (rect.left, rect.top, rect.right, rect.bottom)})
    return found


def _ours(window):
    return window['pid'] in (os.getpid(), os.getppid()) or window['title'].startswith('Tessera')


def _either(client, conditions):
    made = conditions[0]
    for condition in conditions[1:]:
        made = client.CreateOrCondition(made, condition)
    return made


def _elements(client, hwnd, condition):
    request = client.CreateCacheRequest()
    for prop in (NAME, CONTROL, AUTOMATION_ID, RECT):
        request.AddProperty(prop)
    found = client.ElementFromHandle(hwnd).FindAllBuildCache(SUBTREE, condition, request)
    result = []
    for index in range(found.Length):
        item = found.GetElement(index)
        rect = item.CachedBoundingRectangle
        result.append({'name': item.CachedName or '', 'control': CONTROLS.get(item.CachedControlType, ''),
                       'automation_id': item.CachedAutomationId or '', 'item': item,
                       'rect': (rect.left, rect.top, rect.right, rect.bottom)})
    return result


def _explorer_folders():
    """{window handle: folder} of the open Explorer windows."""
    folders = {}
    try:
        import comtypes.client
        windows = comtypes.client.CreateObject('Shell.Application', dynamic=True).Windows()
        for index in range(windows.Count):
            try:
                window = windows.Item(index)
                # tabs share one handle, so a file is looked for in the folder of each
                folders.setdefault(int(window.HWND), []).append(Path(window.Document.Folder.Self.Path))
            except Exception:  # a window that is closing, or not a folder
                continue
    except Exception:  # without it, files become plain buttons
        pass
    return folders


def _desktop_folders():
    homes = [os.environ.get(name) for name in ('USERPROFILE', 'OneDrive', 'PUBLIC')]
    return [Path(home) / 'Desktop' for home in homes if home]


def _files(folders):
    """{shown name: path}: Explorer may hide the ending, so both spellings are kept."""
    files = {}
    for folder in folders:
        try:
            for path in folder.iterdir():
                files.setdefault(path.name, path)
                files.setdefault(path.stem, path)
        except OSError:
            continue
    return files


def _scan():
    from PIL import ImageGrab
    started = time.monotonic()
    windows = _windows()
    picture = ImageGrab.grab()
    output = io.BytesIO()
    picture.save(output, 'PNG', compress_level=1)
    client, _ = _automation()
    condition = client.CreateAndCondition(
        client.CreatePropertyCondition(OFFSCREEN, False),
        _either(client, [client.CreatePropertyCondition(prop, True) for prop in PRESSABLE]))
    folders = _explorer_folders()
    running = list(dict.fromkeys(window['process'] for window in windows if window['process']))
    elements, above = [], []
    for window in windows:
        if window['minimised'] or _ours(window) or window['see_through']:
            continue
        # the taskbar and desktop are quick and always wanted; other windows stop at the time budget
        if window['place'] or time.monotonic() - started < SCAN_SECONDS:
            try:
                elements += _window_elements(client, condition, window, folders, running, list(above))
            except Exception:  # one program that refuses must not cost the rest
                pass
        above.append(window['rect'])
    width, height = picture.size
    # the taskbar and desktop go first, so a window full of buttons cannot push them past the limit
    elements.sort(key=lambda element: not element['place'])
    return {'image': output.getvalue(), 'width': width, 'height': height, 'things': to_things(elements, (width, height))}


def _window_elements(client, condition, window, folders, running, above):
    found = [element for element in _elements(client, window['hwnd'], condition) if element['control']]
    place, process = window['place'], window['process']
    where = _desktop_folders() if place == 'desktop' else folders.get(window['hwnd'], [])
    files = _files(where) if where else {}
    app = {'taskbar': 'Taskbar', 'desktop': 'Desktop'}.get(place) or (
        window['title'] if process.lower() == FRAME_HOST else program_title(process))
    for element in found:
        path = files.get(element['name']) if element['control'] == 'ListItem' else None
        element.update(process=process, app=app, place=place, above=above, running=running,
                       window=window['title'] if process.lower() == FRAME_HOST else '',
                       path=str(path) if path else '', folder=bool(path and path.is_dir()))
        del element['item']
    return found


def scan() -> dict:
    """A picture of the main screen and everything on it that can become a key."""
    return _on_thread(_scan, 15)


def _press_element(item, uia):
    for pattern, interface, method in ((10000, 'IUIAutomationInvokePattern', 'Invoke'),
                                       (10015, 'IUIAutomationTogglePattern', 'Toggle'),
                                       (10010, 'IUIAutomationSelectionItemPattern', 'Select'),
                                       (10018, 'IUIAutomationLegacyIAccessiblePattern', 'DoDefaultAction')):
        found = item.GetCurrentPattern(pattern)
        if found:  # an empty pointer means the element does not have it
            getattr(found.QueryInterface(getattr(uia, interface)), method)()
            return True
    return False


def _press(action):
    process, title = action['process'].lower(), action.get('window', '')
    windows = [window for window in _windows() if window['process'].lower() == process]
    if process == FRAME_HOST and title:
        windows = [window for window in windows if window['title'] == title]
    app = title if process == FRAME_HOST and title else program_title(action['process'])
    if not windows:
        raise ValueError(f'{app} is not open')
    client, uia = _automation()
    wanted = [client.CreatePropertyCondition(NAME, name) for name in [action['name'], *action.get('names', [])]]
    if action.get('automation_id'):
        wanted.append(client.CreatePropertyCondition(AUTOMATION_ID, action['automation_id']))
    condition = _either(client, wanted)
    for window in windows:
        try:
            element = pick(_elements(client, window['hwnd'], condition), action)
        except Exception:  # this window does not answer; the button may be in another one
            continue
        if element:
            if not _press_element(element['item'], uia):
                raise ValueError(f'"{action["name"]}" in {app} cannot be pressed')
            return
    raise ValueError(f'"{action["name"]}" is not in {app} right now')


def press(action: dict) -> None:
    """Press the button an action of type `button` names; ValueError says plainly why it could not."""
    _on_thread(lambda: _press(action), 6)


def listen_for_shortcut(pressed):
    """Calls `pressed` for every Ctrl+Alt+K, until the program ends. Returns at once when another program owns it."""
    user32 = ctypes.WinDLL('user32', use_last_error=True)
    if not user32.RegisterHotKey(None, 1, 0x4003, ord('K')):  # MOD_NOREPEAT | MOD_CONTROL | MOD_ALT
        return
    message = wintypes.MSG()
    # Windows sends the shortcut to the thread that registered it
    while user32.GetMessageW(ctypes.byref(message), None, 0, 0) > 0:
        if message.message == 0x0312:  # WM_HOTKEY
            pressed()
