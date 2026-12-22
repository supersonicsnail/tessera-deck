"""Firmware packages and installation over USB or Wi-Fi for the Tessera panel.

A package is a zip with the ESP-IDF images and a manifest that names the board, the chip, the
version, the host protocol and the SHA-256 of every image. Installing verifies all of that before a
single byte is written, writes only what is needed (the application image by default, so settings
stored on the panel survive) and reports progress.

A panel that reports "ota":1 in its handshake receives the application over its own USB line protocol
into the idle A/B slot; it verifies the image, boots it and goes back to the previous slot if the new
firmware never confirms itself. A paired panel without a cable gets it the same way over the encrypted Wi-Fi
link (wifi_ota). Everything else uses esptool through the chip's ROM bootloader, which
stays available however the flash ends up, so a failed update can always be retried.
"""
from __future__ import annotations

import contextlib
import hashlib
import json
import re
import subprocess
from process_flags import NO_WINDOW
import time
import sys
import tempfile
import threading
import zipfile
from dataclasses import dataclass
from pathlib import Path
from typing import Callable

FORMAT = 1
BOARD_ID = 'tessera-p4-ws10'  # the one board: Waveshare ESP32-P4-WIFI6-DB + 10.1" screen (docs/WS10.md)
CHIP = 'esp32p4'
CHIP_MAJOR = 3  # its ESP32-P4 is of revision v3.x; a build for it does not start on v1.x
BOARD_CHIPS = {BOARD_ID: CHIP}
BOARD_NAMES = {BOARD_ID: 'Waveshare ESP32-P4-WIFI6-DB + 10.1" screen'}
# "Chip is" before esptool 5; "Unknown ESP32-P4" for a package version esptool has no name for
CHIP_LINE = re.compile(r'Chip (?:type:|is)\s+(?:Unknown )?(ESP32-[A-Z]\d+).*?\(revision v(\d+)\.(\d+)\)')
MANIFEST = 'manifest.json'
APP_OFFSET = 0x10000
OTADATA_NAME = 'ota_data_initial.bin'  # written with the app by esptool so the bootloader starts ota_0 again
MAX_IMAGE_BYTES = 8 * 1024 * 1024
PROGRESS = re.compile(r'(\d+(?:\.\d+)?)\s*%')
OUTPUT_TAIL = 400
ESPTOOL_TIMEOUT = 300  # seconds; a full write takes about one minute


class PackageError(ValueError):
    """The package is damaged, for another board or not supported by this host."""


class InstallError(RuntimeError):
    pass


@dataclass(frozen=True)
class Image:
    offset: int
    name: str
    data: bytes


@dataclass(frozen=True)
class Package:
    path: Path
    version: str
    protocol: int
    flash: dict
    images: tuple[Image, ...]
    needs_full: bool = False  # A/B layout: a panel without it ("ota" missing) must get the full install once
    board: str = BOARD_ID
    chip: str = CHIP

    @property
    def app(self) -> Image:
        return next(image for image in self.images if image.offset == APP_OFFSET)

    @property
    def otadata(self) -> Image | None:
        return next((image for image in self.images if image.name == OTADATA_NAME), None)


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def package_name(board: str, version: str) -> str:
    """tessera-firmware-<version>.zip: there is one board."""
    return f'tessera-firmware-{version}.zip'



def app_slot_size(table: bytes) -> int | None:
    """Size of the application slot (factory or ota_0) in a binary ESP-IDF partition table; None if unreadable."""
    for start in range(0, len(table) - 31, 32):
        entry = table[start:start + 32]
        if entry[:2] != b'\xaa\x50':
            break
        if entry[2] == 0 and entry[3] in (0, 0x10):  # type app, subtype factory or ota_0
            return int.from_bytes(entry[8:12], 'little')
    return None


def build_package(build_dir: Path, out_dir: Path, version: str, protocol: int,
                  board: str = BOARD_ID, chip: str = CHIP) -> Path:
    """Zip the images listed in the ESP-IDF build's flasher_args.json together with a manifest."""
    if BOARD_CHIPS.get(board) != chip:
        raise PackageError(f'{board!r} is not a known board for chip {chip!r}')
    build_dir, out_dir = Path(build_dir), Path(out_dir)
    args = json.loads((build_dir / 'flasher_args.json').read_text(encoding='utf-8'))
    files = []
    blobs = {}
    for offset, relative in sorted(args['flash_files'].items(), key=lambda item: int(item[0], 16)):
        data = (build_dir / relative).read_bytes()
        name = Path(relative).name
        blobs[name] = data
        files.append({'offset': offset, 'file': name, 'sha256': sha256(data)})
    # Every image the build flashes goes in, ota_data_initial.bin included. Its presence marks the A/B partition
    # table, which a panel still on the old single-slot table only gets from a full install.
    manifest = {'format': FORMAT, 'board': board, 'chip': chip, 'version': version, 'protocol': protocol,
                'flash': {key: args['flash_settings'][key] for key in ('flash_mode', 'flash_size', 'flash_freq')},
                'files': files, 'needs_full': OTADATA_NAME in blobs}
    out_dir.mkdir(parents=True, exist_ok=True)
    target = out_dir / package_name(board, version)
    with zipfile.ZipFile(target, 'w', zipfile.ZIP_DEFLATED) as archive:
        archive.writestr(MANIFEST, json.dumps(manifest, indent=2) + '\n')
        for name, data in blobs.items():
            archive.writestr(name, data)
    (out_dir / (target.name + '.sha256')).write_text(f'{sha256(target.read_bytes())}  {target.name}\n')
    return target


def load_package(path: Path, supported_protocols: tuple[int, ...]) -> Package:
    """Read and fully verify a package; raises PackageError with a plain explanation."""
    path = Path(path)
    try:
        archive = zipfile.ZipFile(path)
    except (OSError, zipfile.BadZipFile) as exc:
        raise PackageError(f'{path.name} is not a firmware package: {exc}') from exc
    with archive:
        try:
            manifest = json.loads(archive.read(MANIFEST))
        except Exception as exc:  # zipfile raises BadZipFile, zlib.error, NotImplementedError and more
            raise PackageError('The package has no readable manifest.json') from exc
        if not isinstance(manifest, dict) or manifest.get('format') != FORMAT:
            raise PackageError('The package format is not supported by this version of Tessera')
        board, chip = manifest.get('board'), manifest.get('chip')
        if not isinstance(board, str) or BOARD_CHIPS.get(board) != chip:
            raise PackageError(f'The package is for {board!r}, not for a Tessera panel')
        protocol = manifest.get('protocol')
        if type(protocol) is not int or protocol not in supported_protocols:
            raise PackageError(f'The firmware speaks protocol {protocol!r}, this host speaks '
                               f'{supported_protocols[-1]}. Update Tessera first.')
        version = manifest.get('version')
        flash = manifest.get('flash')
        if (not isinstance(version, str) or not version or not isinstance(flash, dict)
                or any(not isinstance(flash.get(key), str) for key in ('flash_mode', 'flash_size', 'flash_freq'))
                or not isinstance(manifest.get('files', []), list)):
            raise PackageError('The manifest is incomplete')
        images = []
        for entry in manifest.get('files', []):
            try:
                offset, name, expected = int(entry['offset'], 16), entry['file'], entry['sha256']
            except (KeyError, TypeError, ValueError) as exc:
                raise PackageError('The manifest lists an unreadable file') from exc
            if not isinstance(name, str) or Path(name).name != name or name == MANIFEST:
                raise PackageError(f'Unsafe file name in the package: {name!r}')
            try:
                info = archive.getinfo(name)
            except KeyError as exc:
                raise PackageError(f'{name} is listed but missing from the package') from exc
            if info.file_size > MAX_IMAGE_BYTES:
                raise PackageError(f'{name} is larger than {MAX_IMAGE_BYTES // 1024 // 1024} MiB')
            try:
                data = archive.read(name)
            except Exception as exc:  # a damaged member: one bad package must not break the whole list
                raise PackageError(f'{name} is damaged: {exc}') from exc
            if sha256(data) != expected:
                raise PackageError(f'{name} is damaged (checksum mismatch)')
            images.append(Image(offset, name, data))
    app = next((image for image in images if image.offset == APP_OFFSET), None)
    if app is None:
        raise PackageError('The package has no application image')
    table = next((image.data for image in images if image.name == 'partition-table.bin'), b'')
    slot = app_slot_size(table)
    if slot is not None and len(app.data) > slot:
        raise PackageError(f'The application ({len(app.data)} bytes) does not fit its {slot // 1024} KiB flash slot')
    if len({image.offset for image in images}) != len(images):
        raise PackageError('Two images share one flash address')
    return Package(path, version, protocol, flash, tuple(sorted(images, key=lambda image: image.offset)),
                   manifest.get('needs_full') is True, board, chip)


def command_line(package: Package, port: str, folder: Path, mode: str = 'app', baud: int = 460800) -> list[str]:
    """The esptool command for `mode`: 'app' (application only, keeps settings) or 'full' (all images).

    'app' also resets the OTA data, or the bootloader would keep starting a slot left by an over-USB update.
    """
    if mode not in ('app', 'full'):
        raise ValueError("mode must be 'app' or 'full'")
    chosen = [image for image in (package.otadata, package.app) if image] if mode == 'app' else list(package.images)
    arguments = [sys.executable, '-m', 'esptool', '--chip', package.chip, '-p', port, '-b', str(baud),
                 '--before', 'default-reset', '--after', 'hard-reset', 'write-flash',
                 '--flash-mode', package.flash['flash_mode'], '--flash-size', package.flash['flash_size'],
                 '--flash-freq', package.flash['flash_freq']]
    for image in chosen:
        arguments += [hex(image.offset), str(folder / image.name)]
    return arguments


def run_esptool(arguments: list[str], progress: Callable[[float], None], keep: int = OUTPUT_TAIL) -> tuple[int, str]:
    """Run esptool, forwarding its percentage output; returns (exit code, the last `keep` characters of the output)."""
    process = subprocess.Popen(arguments, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                               encoding='utf-8', errors='replace', bufsize=1,
                               creationflags=NO_WINDOW)
    tail = ''
    assert process.stdout is not None
    watchdog = threading.Timer(ESPTOOL_TIMEOUT, process.kill)
    watchdog.daemon = True
    watchdog.start()
    try:
        for chunk in iter(process.stdout.readline, ''):
            tail = (tail + chunk)[-keep:]
            found = PROGRESS.findall(chunk)
            if found:
                progress(min(100.0, float(found[-1])))
        code = process.wait()
    finally:  # also when reading fails: a timer left running would kill a later process
        watchdog.cancel()
    return code, tail.strip()


def detect_chip(port: str, runner: Callable | None = None) -> dict:
    """Ask the ROM bootloader on `port` which chip it is, when no Tessera firmware answers there.

    Reads only (esptool read-mac) and restarts the chip afterwards. Returns the chip, its revision and the boards
    it can be; raises InstallError when nothing answers or the chip is not the board's ESP32-P4 v3.x.
    """
    code, output = (runner or run_esptool)([sys.executable, '-m', 'esptool', '-p', port, '--before', 'default-reset',
                                            '--after', 'hard-reset', 'read-mac'], lambda percent: None, 4000)
    found = CHIP_LINE.search(output)
    if code or not found:
        raise InstallError(f'{port} has no ESP32 that answers. Check the cable (it must carry data), or hold the '
                           f"board's BOOT button while you plug it in, and look again. {output[-OUTPUT_TAIL:].strip()}")
    name, major, minor = found.group(1), int(found.group(2)), found.group(3)
    chip = name.lower().replace('-', '')
    if chip != CHIP or major < CHIP_MAJOR:
        raise InstallError(f'{port} has an {name} revision v{major}.{minor}. Tessera runs only on the Waveshare '
                           'ESP32-P4-WIFI6-DB (ESP32-P4 v3.x), so nothing was written.')
    return {'chip': chip, 'revision': f'{major}.{minor}', 'boards': [BOARD_ID]}


NEW_FIRMWARE_SECONDS = 30  # the new image checks itself and boots in a few seconds
KEPT_SECONDS = 70  # a new image keeps itself once it has run for a minute (app_confirm in esp/main/main.cpp)
LOOK_AGAIN = ('Once the host has found the panel again, Panel firmware and updates shows which firmware it runs. '
              'If it is still the old one, install again.')


def await_new_firmware(panel, boot, version: str | None) -> None:
    """Wait on the open port until the restarted panel answers get_info, which makes it keep the new image.

    On Linux opening the port resets the panel. The new image is on probation until it has answered once, and a
    reset before that boots the old one again, so the host must not open the port before this returns.
    """
    from panel_serial import DeviceRejected
    deadline = time.monotonic() + NEW_FIRMWARE_SECONDS
    info = None
    while info is None and time.monotonic() < deadline:
        try:
            panel.verify()
        except DeviceRejected as exc:
            if exc.kind != 'silent':
                raise
            continue  # still booting
        except OSError:
            # The USB port can go away while the chip restarts, and the open port with it. Close it at once, or Linux gives the returning device another name. Opening the port
            # again resets the panel, so that waits until the new image has run long enough to keep itself.
            panel.close()
            time.sleep(KEPT_SECONDS)
            info = reopen(panel.ser.port)
            break
        if panel.info.get('bootId') != boot:  # otherwise the answer of the old firmware before it restarted
            info = panel.info
    if info is None:
        raise InstallError(f'The panel took the new firmware and restarted, but it did not answer. {LOOK_AGAIN}')
    if version and info.get('firmwareVersion') != version:
        raise InstallError(f'The panel took firmware {version}, but started {info.get("firmwareVersion")} again after '
                           'the restart, so the new firmware did not stay. Install it once more. If it goes back again, '
                           'choose "Full install".')


def reopen(port: str) -> dict | None:
    """get_info of the panel on `port` once it is back on USB after a restart; None when it stays silent."""
    from panel_serial import DeviceRejected, PanelSerial
    deadline = time.monotonic() + NEW_FIRMWARE_SECONDS
    while True:
        try:
            with contextlib.closing(PanelSerial(port, lambda *_: None)) as panel:
                return panel.info
        except DeviceRejected as exc:
            if exc.kind != 'silent':
                raise
            return None
        except OSError as exc:  # not back on USB yet
            if time.monotonic() >= deadline:
                raise InstallError(f'The panel took the new firmware and restarted, but {port} did not come back. '
                                   f'Check the USB cable. {LOOK_AGAIN}') from exc
        time.sleep(1)


def serial_ota(port: str, data: bytes, progress: Callable[[float], None], version: str | None = None) -> None:
    """Send the application over the panel's own USB connection (the host is stopped, so the port is free)."""
    from panel_serial import PanelSerial
    boot, sent_all = None, False
    for attempt in (1, 2):
        panel = PanelSerial(port, lambda *_: None)
        try:
            # The answer to AD_OTA_END can get lost like any other (see ota_upload). A panel that has restarted since
            # and runs the version that was sent took the image: sending it again would only install it twice.
            if sent_all and panel.info.get('bootId') != boot and version and panel.info.get('firmwareVersion') == version:
                progress(100)
                return
            boot = panel.info.get('bootId')
            panel.ota_upload(data, progress)
            if panel.resets_on_open():
                await_new_firmware(panel, boot, version)
            return
        except TimeoutError as exc:
            # The panel keeps its running firmware until it has checked a whole image, so one fresh start is safe.
            if attempt == 2:
                raise
            sent_all = 'AD_OTA_END' in str(exc)
            try:
                panel.send_line('AD_OTA_ABORT')
            except OSError:
                pass
        finally:
            panel.close()
        time.sleep(2)


WIFI_BACK_SECONDS = 90  # restart, join the network again (every channel of both bands) and answer


def wifi_ota(open_panel: Callable, data: bytes, progress: Callable[[float], None], version: str | None = None) -> None:
    """Send the application over the encrypted Wi-Fi link, then wait until the panel is back and runs it.

    `open_panel()` returns a connected PanelLink. The panel keeps its running firmware until it has checked a whole
    image, so a connection that drops on the way costs nothing and the upload starts afresh once.
    """
    for attempt in (1, 2):
        with contextlib.closing(open_panel()) as panel:
            boot, sent = panel.info.get('bootId'), 0.0

            def note(percent):
                nonlocal sent
                sent = percent
                progress(percent)
            try:
                panel.ota_upload(data, note)
            except OSError as exc:
                if str(exc).startswith('AD_OTA_') or (attempt == 2 and sent < 100):
                    raise  # the panel refused the image, or the link is too poor
                if sent < 100:
                    time.sleep(2)
                    continue
                # Everything arrived; only the answer to AD_OTA_END is missing. What the panel runs next tells.
        info = await_wifi_panel(open_panel, boot)
        if info is None:
            raise InstallError('The panel took the new firmware and restarted, but it did not come back on Wi-Fi within '
                               f'{WIFI_BACK_SECONDS} seconds. Connect the USB cable to see what it runs.')
        if info.get('bootId') != boot and (not version or info.get('firmwareVersion') == version):
            return
        if info.get('bootId') != boot:
            raise InstallError(f'The panel took firmware {version}, but runs {info.get("firmwareVersion")} after the '
                               'restart: the new firmware did not start properly, and the panel went back by itself.')
        if attempt == 2:
            raise InstallError('The panel did not restart into the new firmware. It keeps the one it has.')


def await_wifi_panel(open_panel: Callable, boot) -> dict | None:
    """get_info of the panel once it has restarted. The old answer when it still runs since `boot` at the end of the
    wait; None when it was not there at all."""
    deadline, info = time.monotonic() + WIFI_BACK_SECONDS, None
    while time.monotonic() < deadline:
        time.sleep(1)
        try:
            with contextlib.closing(open_panel()) as panel:
                info = panel.info
        except (OSError, ValueError):  # restarting, or joining the network
            info = None
            continue
        if info.get('bootId') != boot:
            return info
    return info


def install(package: Package, port: str, identify: Callable[[str], dict | None], mode: str = 'app',
            force: bool = False, progress: Callable[[str, float], None] = lambda stage, percent: None,
            runner: Callable | None = None, ota: Callable | None = None) -> dict:
    """Verify the target and flash it. Never touches a port that identifies as a different board.

    `identify(port)` returns the panel's get_info answer, None when it stays silent (blank or broken
    firmware: allowed only with force=True after the chip check done by esptool) and raises
    PackageError for a device that is clearly not a Tessera panel. In 'app' mode a panel that reports
    "ota":1 is updated over its USB connection with `ota` (serial_ota by default) instead of esptool.
    A `port` that starts with "wifi:" is the panel on the network: only 'app' works there, with `ota` given.
    A Tessera panel whose protocol this host does not speak comes back as {"protocolUnknown": True}
    and can only get the full install.
    """
    wifi = port.startswith('wifi:')
    if wifi and mode != 'app':
        raise InstallError('A full install needs the USB cable: it rewrites the bootloader too. Connect the panel by USB, '
                           'or choose "Update".')
    progress('checking', 0)
    info = identify(port)
    if wifi and info is None:
        raise InstallError('The panel did not answer on Wi-Fi. Try again, or connect the USB cable.')
    if info is None and not force:
        raise InstallError(f'{port} did not answer as a Tessera panel. If it is new, blank or its firmware is broken, '
                           'choose "Full install" and install again. '
                           'The chip type is still verified before writing.')
    if info and info.get('boardId') not in (None, package.board):
        raise InstallError(f'This package is for {package.board}, but the connected panel is {info["boardId"]}. '
                           'Choose the package that matches the panel.')
    previous = (info or {}).get('firmwareVersion')
    has_slots = (info or {}).get('ota') == 1
    if mode == 'app' and (info or {}).get('protocolUnknown'):
        raise InstallError('The panel runs firmware this version of Tessera cannot talk to, such as the Wi-Fi beta '
                           'or a newer release. To install this one, choose "Full install".')
    if mode == 'app' and package.needs_full and not has_slots:
        raise InstallError("This firmware changes how the panel's flash is divided (A/B slots for updates over USB). "
                           'Install it once with "Full install"; later updates can use "Update" again.')
    if mode == 'app' and has_slots and not package.needs_full:
        # An older single-slot firmware would never confirm itself, so the bootloader would roll it back.
        raise InstallError('This firmware is older than the A/B flash layout the panel has now. '
                           'Install it with "Full install".')
    if mode == 'app' and has_slots:
        progress('writing', 0)
        try:
            send = ota or (lambda *arguments: serial_ota(*arguments, version=package.version))
            send(port, package.app.data, lambda percent: progress('writing', percent))
        except (OSError, ValueError) as exc:  # TimeoutError is an OSError
            if wifi:
                raise InstallError(f'The update over Wi-Fi failed ({exc}). The panel keeps its current firmware. Try '
                                   'again closer to the router, or connect the USB cable.') from exc
            raise InstallError(f'The update over USB failed ({exc}). The panel keeps its current firmware; '
                               'unplug and plug in the cable and try again.') from exc
        progress('done', 100)
        return {'previous': previous, 'installed': package.version, 'mode': mode, 'link': 'wifi' if wifi else 'usb'}
    with tempfile.TemporaryDirectory(prefix='tessera-firmware-') as folder:
        for image in package.images:
            (Path(folder) / image.name).write_bytes(image.data)
        progress('writing', 0)
        code, tail = (runner or run_esptool)(command_line(package, port, Path(folder), mode),
                            lambda percent: progress('writing', percent))
    if code and 'requires chip revision' in tail:
        raise InstallError('This package does not fit the chip revision of the board, and nothing was written. '
                           f'Tessera needs the ESP32-P4 v3.x of the Waveshare ESP32-P4-WIFI6-DB. {tail}')
    if code:
        raise InstallError('Flashing failed and the panel may be in download mode. Unplug the cable, plug it in '
                           f'again and retry; the ROM bootloader always allows another attempt. {tail}')
    progress('done', 100)
    return {'previous': previous, 'installed': package.version, 'mode': mode}


def find_packages(folders: list[Path], supported_protocols: tuple[int, ...]) -> list[dict]:
    """Verified packages found in `folders`, newest first; damaged ones are listed with their error."""
    found = []
    for folder in folders:
        for path in sorted(Path(folder).glob('tessera-firmware-*.zip')):
            with contextlib.suppress(OSError):
                try:
                    package = load_package(path, supported_protocols)
                    found.append({'path': str(path), 'version': package.version, 'protocol': package.protocol,
                                  'bytes': len(package.app.data), 'needs_full': package.needs_full, 'board': package.board, 'error': None})
                except PackageError as exc:
                    found.append({'path': str(path), 'version': None, 'protocol': None, 'bytes': 0, 'board': None, 'error': str(exc)})
    return sorted(found, key=lambda item: ([int(n) for n in re.findall(r'\d+', item['version'] or '')], item['path']),
                  reverse=True)
