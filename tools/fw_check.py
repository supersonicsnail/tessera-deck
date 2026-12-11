"""Static checks of the firmware build that need no board: sizes, the partition table, sdkconfig and host constants.

    python tools/fw_check.py [--build esp/build/idf6]      (or `.local/devenv/dev fw-check`)

Each check prints PASS, WARN or FAIL with the numbers behind it; the exit code is 1 when any check fails. The host and
the firmware each keep their own copy of several protocol constants (chunk sizes, windows, the cache, the baud rate);
a mismatch there breaks uploads on the board only, so it is checked here, where it is cheap.
"""
import argparse
import ast
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parent.parent
results = []


def report(status, name, detail):
    results.append(status)
    print(f'{status:4}  {name}: {detail}')


def check(ok, name, detail, warn=False):
    report('PASS' if ok else ('WARN' if warn else 'FAIL'), name, detail)


def size(text):
    text = text.strip()
    if not text:
        return None
    if text[-1] in 'KkMm':
        return int(text[:-1], 0) * (1024 if text[-1] in 'Kk' else 1024 * 1024)
    return int(text, 0)


def partitions(csv_path, table_offset):
    """(name, type, subtype, offset, size) with offsets filled in as gen_esp32part.py does."""
    rows, at = [], table_offset + 0x1000
    for line in csv_path.read_text().splitlines():
        line = line.split('#')[0].strip()
        if not line:
            continue
        name, kind, sub, offset, length = [c.strip() for c in line.split(',')[:5]]
        start = size(offset)
        if start is None:
            align = 0x10000 if kind == 'app' else 0x1000
            start = (at + align - 1) // align * align
        rows.append((name, kind, sub, start, size(length)))
        at = start + size(length)
    return rows


def sdkconfig(header):
    values = {}
    for line in header.read_text().splitlines():
        match = re.match(r'#define (CONFIG_\w+) (.*)', line)
        if match:
            value = match.group(2).strip()
            values[match.group(1)] = value.strip('"') if value.startswith('"') else value
    return values


def c_constant(path, name):
    """The integer a C/C++ file gives `name` (constexpr ... NAME = expr, or #define NAME expr)."""
    text = path.read_text()
    match = re.search(rf'\b{name}\s*=\s*([^,;]+)[,;]', text) or re.search(rf'#define\s+{name}\s+(.+)', text)
    if not match:
        raise LookupError(f'{name} not found in {path}')
    expr = re.sub(r'(\d+)(?:ULL|LL|UL|U|L)\b', r'\1', match.group(1)).replace('size_t', '')
    return int(eval(expr, {'__builtins__': {}}))  # constant arithmetic from our own sources


def py_constant(path, name):
    for node in ast.parse(path.read_text()).body:
        if isinstance(node, ast.Assign) and any(getattr(t, 'id', None) == name for t in node.targets):
            return eval(compile(ast.Expression(node.value), str(path), 'eval'), {'__builtins__': {}})
    raise LookupError(f'{name} not found in {path}')


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('--build', default=str(ROOT / 'esp' / 'build' / 'idf6'))
    args = parser.parse_args(argv)
    build = Path(args.build)
    header = build / 'config' / 'sdkconfig.h'
    if not header.exists():
        print(f'no {header}: build the firmware first (`.local/devenv/dev fw`)')
        return 2
    cfg = sdkconfig(header)
    flash = size(cfg['CONFIG_ESPTOOLPY_FLASHSIZE'].replace('MB', 'M'))
    table_offset = int(cfg.get('CONFIG_PARTITION_TABLE_OFFSET', '0x8000'), 0)
    parts = partitions(ROOT / 'esp' / 'partitions.csv', table_offset)

    # ---------------------------------------------------------------------------------------------- sizes
    app = build / 'tessera.bin'
    slots = [p for p in parts if p[1] == 'app']
    if app.exists():
        smallest = min(p[4] for p in slots)
        used = app.stat().st_size / smallest
        check(used < 1, 'app fits its OTA slot', f'{app.stat().st_size:,} of {smallest:,} bytes ({used:.0%})')
        check(used < 0.85, 'app slot headroom', f'{used:.0%} used; above 85% the next features will not fit', warn=True)
    else:
        report('WARN', 'app fits its OTA slot', f'{app} missing')
    boot = build / 'bootloader' / 'bootloader.bin'
    boot_at = int(cfg.get('CONFIG_BOOTLOADER_OFFSET_IN_FLASH', '0x2000'), 0)
    if boot.exists():
        room = table_offset - boot_at
        check(boot.stat().st_size <= room, 'bootloader fits before the partition table',
              f'{boot.stat().st_size:,} of {room:,} bytes')
        check(boot.stat().st_size <= 0.9 * room, 'bootloader headroom',
              f'{boot.stat().st_size / room:.0%} of its room; a bootloader option or IDF update can overflow it '
              '(moving the table needs a USB flash of every board)', warn=True)

    # ---------------------------------------------------------------------------------------------- partitions
    end = max(p[3] + p[4] for p in parts)
    check(end <= flash, 'partitions fit the flash', f'end 0x{end:X}, flash 0x{flash:X} ({cfg["CONFIG_ESPTOOLPY_FLASHSIZE"]})')
    check(end >= 0.75 * flash, 'flash in use', f'{(flash - end) / 2**20:.0f} MiB after the last partition is unused',
          warn=True)
    ordered = sorted(parts, key=lambda p: p[3])
    overlaps = [(a[0], b[0]) for a, b in zip(ordered, ordered[1:], strict=False) if a[3] + a[4] > b[3]]
    check(not overlaps, 'partitions do not overlap', overlaps or 'none')
    misaligned = [p[0] for p in slots if p[3] % 0x10000]
    check(not misaligned, 'app slots are 64 KiB aligned', misaligned or 'yes')
    check(len(slots) >= 2 and any(p[2] == 'ota' for p in parts), 'two OTA slots and otadata', [p[0] for p in slots])
    check(slots[0][3] == 0x10000, 'ota_0 at 0x10000 (where esptool writes the app)', f'0x{slots[0][3]:X}')

    # ---------------------------------------------------------------------------------------------- sdkconfig
    def on(name):
        return cfg.get(name) == '1'
    check(on('CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE'), 'rollback on (a bad update boots the old image)', '')
    check(on('CONFIG_ESP_TASK_WDT_EN'), 'task watchdog on', f'{cfg.get("CONFIG_ESP_TASK_WDT_TIMEOUT_S")} s')
    check(on('CONFIG_SPIRAM'), 'PSRAM on (frame and draw buffers live there)', '')
    rotation = int(cfg.get('CONFIG_TESSERA_DISPLAY_ROTATION', '90'))
    check(rotation in (90, 270), 'landscape rotation', rotation)
    baud = int(cfg.get('CONFIG_ESP_CONSOLE_UART_BAUDRATE', '0'))
    host_baud = py_constant(ROOT / 'host' / 'host_runtime.py', 'UART_BAUD')
    check(baud == host_baud, 'UART baud: firmware = host', f'{baud} / {host_baud}')
    check(not on('CONFIG_LV_USE_LOG') or cfg.get('CONFIG_LV_LOG_LEVEL_WARN') == '1', 'LVGL logging is quiet',
          'logging at INFO/TRACE costs frame time', warn=True)

    # ---------------------------------------------------------------------------------------------- protocol constants
    main_cpp, images = ROOT / 'esp' / 'main' / 'main.cpp', ROOT / 'esp' / 'main' / 'deck_images.cpp'
    serial_py = ROOT / 'host' / 'panel_serial.py'
    for fw_file, fw_name, host_name in [(main_cpp, 'OTA_CHUNK', 'OTA_CHUNK'), (main_cpp, 'OTA_ACK_BYTES', 'OTA_WINDOW'),
                                        (images, 'ImgChunk', 'IMG_CHUNK'), (images, 'ImgAckBytes', 'IMG_WINDOW'),
                                        (images, 'CacheLimit', 'PANEL_CACHE_BYTES'),
                                        (main_cpp, 'LAYOUT_MAX', 'OFFLINE_LAYOUT_BYTES'),
                                        (main_cpp, 'BIN_PIECE_MAX', 'BIN_PIECE')]:
        try:
            fw, host = c_constant(fw_file, fw_name), py_constant(serial_py, host_name)
            check(fw == host, f'{fw_name} = host {host_name}', f'{fw} / {host}')
        except LookupError as exc:
            report('FAIL', f'{fw_name} = host {host_name}', exc)
    try:
        img_size = int(re.search(r'"imgSize"\s*,\s*(\d+)', main_cpp.read_text()).group(1))
    except AttributeError:
        img_size = None
    host_size = py_constant(ROOT / 'host' / 'deck_assets.py', 'SIZE')
    check(img_size in (None, host_size), 'image size: get_info imgSize = host deck_assets.SIZE', f'{img_size} / {host_size}')

    failed = results.count('FAIL')
    print(f'\n{results.count("PASS")} passed, {results.count("WARN")} warnings, {failed} failed')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
