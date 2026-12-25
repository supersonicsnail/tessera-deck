# Development

[Back to the README](../README.md)

This page is for contributors. It covers the project layout, how the pieces talk, and how to build and test each one. To send a change, read [CONTRIBUTING.md](../CONTRIBUTING.md) as well.

## How the pieces talk

```text
Editor (browser or WebView2) --HTTP, 127.0.0.1--> host --USB serial--> panel (ESP32-P4)
Plugins and AI tools         --control API------> host
```

- The host (`tesserad.py`) is the only owner of the USB port. It sends the active page (layout, live values, images) to the panel and receives key presses.
- For each press the host runs the key's actions on the PC and answers the panel with a green or red flash.
- The editor and the control API listen on `127.0.0.1` only.
- The USB protocol is in [PROTOCOL.md](PROTOCOL.md). The host accepts the protocol numbers in `SUPPORTED_PROTOCOLS` in `host/panel_serial.py`. The firmware reports its own number from `esp/main/protocol_version.h`.

## Project layout

```text
esp/             The panel firmware, an ESP-IDF project
  main/            USB console, button model, LVGL UI, fonts, image decoder, Wi-Fi link
  components/      tessera_ws10: support for the Waveshare ESP32-P4-WIFI6-DB and its 10.1" screen (display, touch, backlight)
host/            The host, for Windows and Linux
  tesserad.py          USB daemon: owns the panel, the job queue and the actions
  daemon_presses.py    Key presses: fast lane, slow lane, double taps
  daemon_display.py    Backlight, dimming, quiet hours, ambient screen
  daemon_ticks.py      Triggers, timers, plugins, sensors, configuration reload
  config_check.py      Validation of profiles.json
  config_store.py      Configuration versions and backups
  panel_serial.py      USB link: handshake, layout and image transfer
  input_common.py      The key names and operation lists every system shares
  platform_support.py  The one place that reads sys.platform; `load('name')` gives the module of this system's package
  platform_windows/    Windows-specific code (input and windows, audio, secrets, sensors, ...); platform_linux/ is its Linux counterpart
  desktop.py, system_audio.py, process_flags.py        What the shared modules import for input, sound and processes
  script_files.py, lhm_reader.py                       Script types and paths; the Libre Hardware Monitor reader
  tessera_app.py       Local editor server and WebView2 window
  tessera_terminal.py  Terminal UI
  tessera_tray.py      Tray app
  deckctl.py           Command line for the control API, adapters and hooks
  control_api.py       Local API with scoped tokens and the event stream
  action_runner.py     Bounded, killable command execution
  cockpit.py           Payloads for the T3 Code, To-do, Discord, mixer and status screens and the rail
  widgets.py           Content of the wide-key widgets
  t3_link.py, t3_service.py, t3_render/                The T3 Code screen
  todo_service.py, spotify_service.py, discord_rpc.py  The to-do, Spotify and Discord screens
  panel_link.py, noise_link.py, daemon_wifi.py         The encrypted link to the panel over Wi-Fi (WIFI.md)
  adapters.py          AI tool adapters
  claude_setup.py      Installs the Claude Code hooks
  plugins.py           Plugin manifests and lifecycle
  firmware_update.py   Firmware packages and the installer
  updates.py           Update check
  import_review.py     Import approval
  action_preview.py    Dry run (Test)
  setup_tool.py        Setup, uninstall, diagnostics, dependency sync
  system_stats.py, gpu_sources.py                      Gauge values (Windows sensor readers: platform_windows/)
  live_state.py, pc_state.py, ambient.py               Counters, timers, PC state, idle screen
  deck_assets.py       Icons and images
  editor/              Editor front end (index.html, core.js, app.js, dialogs.js, CSS)
  editor/bench/        The Workbench's page: JavaScript modules, started by start.js; state.js holds what the bench knows
  workbench.py         The Workbench's own process and window, and trying a key
plugins/         Plugins (example-uptime is the working reference, see PLUGINS.md)
docs/            User guides, features, protocol, plugin guide, release process, roadmap, images
docker/          The T3 bridge for a home server (WIFI.md)
tests/           Host tests, native LVGL tests, virtual panel, editor smoke test, hardware smoke test
tools/           Packaging, screen rendering, icon and sensor tooling
vendor/          Lucide icon pack (ISC)
```

## Host

Use the virtual environment that `Tessera.cmd --setup` creates in `host\.venv`. On Linux, `./Tessera.sh --setup` creates `host/.venv`; use `host/.venv/bin/python` in the commands below. The Linux tests that drive X11 start their own Xvfb server and are skipped without `Xvfb`, `xdotool`, `xterm` and `xclip`.

| Task | Command |
|---|---|
| All host and editor tests, several at once as in CI | `host\.venv\Scripts\python.exe tests\run_parallel.py` |
| All host and editor tests | `host\.venv\Scripts\python.exe -m unittest discover -s tests` |
| One test file | `host\.venv\Scripts\python.exe -m unittest discover -s tests -p test_host_actions.py` |
| Terminal UI self-check | `host\.venv\Scripts\python.exe host\tessera_terminal.py --check` |
| Lint | `host\.venv\Scripts\python.exe -m ruff check host tests tools plugins --select E9,F,B --exclude host/.venv` |
| Coverage | `host\.venv\Scripts\python.exe -m coverage run --source=host --omit="host/.venv/*,host/tessera_terminal.py" -m unittest discover -s tests`, then `-m coverage report --fail-under=73` |
| JavaScript syntax | `foreach ($f in 'core','app','dialogs') { node --check host/editor/$f.js }` in PowerShell (`node --check` reads only its first file) |

Ruff and coverage are not in `requirements.txt`. Install them with `pip install ruff==0.17.2 coverage==7.17.0`. [CONTRIBUTING.md](../CONTRIBUTING.md) has the exact CI commands.

### Platforms

Windows code lives in `host/platform_windows/` and Linux code in `host/platform_linux/`. Shared modules never test
`os.name` or `sys.platform`: they import `IS_WINDOWS` / `IS_LINUX` or call `platform_support.load('name')`, which gives
`platform_<system>.name`. `platform_support` raises `UnsupportedPlatform` on any other system, so the host does not start
on macOS. Both packages have a module of the same name with the same functions (`autostart`, `processes`, `sensors`,
`secrets`, `shortcuts`, `labels` ...). `labels` holds the constants the shared code reads (program-name rule, default port,
the words "Windows" / "the desktop" in messages). On a system other than the one a module is
written for, the unit tests that need real files, processes or system libraries run only on their own system (Windows in CI).

To add a system: add `platform_<name>/` with the same modules, name it in `platform_support.detect`, and run
`tests/test_platform_support.py`. Its parity test lists the functions and constants the shared code uses, and its isolation
test imports every shared module with the other package blocked. [PLATFORM_AUDIT.md](PLATFORM_AUDIT.md) is the audit the split was checked against.

Tests that exercise one system's behaviour carry `@windows_only` / `@linux_only` from `tests/platform_marks.py`; the rest
run everywhere.

The tests use fake serial ports, fake HTTP and a fake esptool. None of them needs the panel. What several test files
need is in `tests/repo.py` (paths, profiles, temporary folders), `tests/host_support.py` (a daemon and an editor to test)
and `tests/fakes.py` (clock, web replies, serial ports).

## Editor smoke test

`tests/editor_smoke/smoke.mjs` starts the editor on a temporary copy of `profiles.default.json` and opens it in Chromium with Playwright. It checks that the deck renders, dialogs open and give the focus back, the tab lists answer the arrow keys, and axe finds no serious accessibility problems.

CI runs it (`editor-smoke.yml`) when `host/**` or the smoke test changes. To run it yourself you need Node 22 and the host's Python packages:

```powershell
cd tests\editor_smoke
npm install
npx playwright install chromium
$env:PYTHON = "..\..\host\.venv\Scripts\python.exe"
node smoke.mjs
```

## Workbench test

`tests/bench_smoke/` uses the Workbench page in Chromium: with the mouse, with only the keyboard, with double clicks and slow answers, and with the default keys. `pretend_pc.js` answers in place of the host, so no Python is needed. The editor smoke test opens the same page from the real host.

CI runs it in four parts at once (`bench-smoke.yml`). To run it yourself you need Node 22:

```powershell
cd tests\bench_smoke
npm install
npx playwright install --only-shell chromium
npx playwright test
```

## Hardware smoke test

```powershell
host\.venv\Scripts\python.exe tests\hardware_smoke.py --port COM4
```

It talks to a connected panel: identity, layout push, 21 synthetic presses, boot id stability, brightness. It sends no hotkeys and runs no actions on the PC. Stop the host first. On Windows only one program can have the port open, so the test cannot open it while the host runs. On Linux it can, but then the test and the host each get only some of the panel's answers: the test fails and the host reconnects. The default port is `COM4`. `--soak-seconds` sets the length of the soak (default 20).

## Firmware

The firmware builds with ESP-IDF 6.1.1 or a later 6.1 release (6.1.0 can hang the PPA when it turns the picture), for one board: the Waveshare ESP32-P4-WIFI6-DB with the 10.1" screen ([the board guide](WS10.md)). In an ESP-IDF 6.1.1 shell, from the `esp` folder:

```powershell
cd esp
idf.py -B build/idf6 build
python ../tools/package_firmware.py build/idf6 ../dist    # writes dist/tessera-firmware-<version>.zip
```

The first build downloads LVGL and the other components into `esp/managed_components/` (not in git). `dependencies.lock` pins their versions. `VERSION` sets the firmware version, and a change to it reconfigures the build. The flash layout is in `partitions.csv` (32 MB flash: two 8 MB app slots, 2 MB `c5fw` for a future C5 image, 12 MB `images` LittleFS for persistent key images, and ~2 MB `storage` mounted as LittleFS for the offline layout and to-do list). The screen is drawn by one thread (`CONFIG_LV_DRAW_SW_DRAW_UNIT_CNT=1` in `sdkconfig.defaults`); two threads garbled text and icons, see [the original project's measurements](https://github.com/catorendal-a11y/tessera-deck/blob/main/VERIFICATION.md#screen-speed). Install a package with *Panel firmware and updates …* in the editor, or by hand as [INSTALL.md](INSTALL.md) describes.

## Native LVGL tests and render tools

The native build compiles the real firmware UI (`esp/main/ui/ui.cpp`) and model (`esp/main/deck_model.c`) for the PC, so you can test and look at the panel without a board. It needs CMake, a C/C++ compiler and the LVGL sources in `esp/managed_components/`, so run the firmware build or `idf.py reconfigure` in `esp` once first. Run the commands below from the repository root. On Windows, `scoop install cmake ninja mingw` covers the tools.

```powershell
cmake -S tests/native -B build/native -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/native
build\native\test_ui.exe build\previews
```

`test_ui` asserts on the model and the UI: image cache limits, key colors, the ambient screen, hold events, the rail, the T3 Code, to-do, Discord, mixer and status screens, wide keys and text contrast. It writes 1280 x 800 frames as `.ppm` files to the folder you give. `TESSERA_ROTATION=90` or `270` creates the screen as the 800 x 1280 portrait panel turned to landscape, as on the board, and sends every tap as the raw point the touch controller would report; CI runs both.

The UI is laid out in units of the original 1024 x 600 design, and `sc()` scales every length by 1.25 to 1280 x 800. Text outside the keys is one size up (DejaVu 30 and 34, bold 30, 34 and 50, Montserrat 60 for the status values, all in `esp/main/ui/fonts`). Inside a key, lengths and type follow the key's own size: 7 x 4 keys are about 145 x 159 px and are drawn like the 138 x 160 keys of the original design; the larger 6 x 3 keys get the larger type, the smaller 8 x 4 keys the smaller.

One Python tool builds on the native build:

| Tool | What it does | Command |
|---|---|---|
| `tools/render_screens.py` | Draws every page of every profile with the real UI as PNG files, plus `all-screens.png`. It only reads the profile file and sends nothing to the panel. The pages are drawn on 7 x 4 keys, converted as the host converts them; `TESSERA_GRID=6x3` or `8x4` draws another key grid. | `host\.venv\Scripts\python.exe tools\render_screens.py host\profiles.json build\screens build\native\render_screens.exe` |

It uses the folders in the command above when you leave the arguments out (`host/profiles.json` is the profile default).

The brand assets have their own generators, which need no native build: `tools/make_logo.py` writes `logo-mark.svg`, `logo.svg` and `logo.png` in `docs/images`, and `tools/make_icon.py` writes `host/tessera.ico` from the tray mark. Run them with `host\.venv\Scripts\python.exe` after a change to the logo.

### The virtual panel

The whole firmware also runs on a Linux PC behind a pseudo-terminal, so the host, the OTA upload and
`tests/hardware_smoke.py` can be tested end to end without a board. See [TESTING.md](TESTING.md).

### Image cache benchmark

`tests/cache_bench.py` measures what the image cache costs when you switch between pages that share almost no icons while live keys change. The real host (`Daemon` and `PanelSerial`) talks to `cache_bench`, a native target that runs the panel's image cache, model and UI on the PC and answers the host as the firmware does. Taps go through the LVGL touch path, so each press reaches the host as it would from the panel.

By default there are 4 pages of 18 keys, sent to a panel on 7 x 4 keys as the host converts them (`--grid 6x3` or `8x4` for another grid). Every page shows the same 2 icons and 15 of its own, key 18 goes to the next page, and keys 15 to 17 follow a variable (two labels, and a gauge without an image). The icons are gradient pictures about the size of an imported program icon. One scenario uses still icons, the other 12-frame animations of the same pictures. A first lap through the pages fills the cache and is not timed. After it the next tap comes 1.5 s after the host sent the last page, and a live value changes every 0.5 s. A change that comes during a switch waits until the switch is done.

USB time is virtual: the bytes the host writes divided by `--link-rate` (92 kB/s by default: the board's CH343 bridge runs the UART at 921600 baud), plus `--ack-ms` for every answer the host waits for (2 ms by default, a guess). `cache_bench` reports `"imgAck":1` as the firmware does, so the host sends images in lines of 512 bytes and waits for the panel's answer every 2 KB. Paint time is measured on the PC, so it shows how much work the UI does and says nothing about how long the P4 takes. Tap-to-paint is the USB time from the tap until the panel accepts the new layout, the wait for the panel's next 40 ms UI tick, and the paint time. It leaves out the 0-20 ms the panel takes to send a press. A tap that waits behind earlier work keeps its time stamp, so the host drops it after 5 s as it would with a real panel.

```powershell
cmake --build build/native --target cache_bench
host\.venv\Scripts\python.exe tests\cache_bench.py --exe build\native\cache_bench.exe
```

`--json` prints the numbers of every switch and live update. `--check` exits with 1 when a key is still blank after a switch, the host's record of the panel's images differs from the panel's cache, the host reports an error, or no switch was measured because every tap was dropped. CI runs it that way on 7 x 4, 6 x 3 and 8 x 4 keys. `--help` lists the options for pages, shared icons, live keys, frames, timing and link rate.

A run in the dev container (Release build, 7 x 4 keys) gave:

| | Still icons | 12 frames |
|---|---|---|
| Image size (ADI1) | 11 kB | 133 kB |
| Hit rate | 100 % | 12 % |
| Evictions per switch, host and panel | 0 and 0 | 15 and 15 |
| USB per switch | 1.7 kB, 10 lines | 4.1 MB, 3,951 lines |
| Tap-to-paint, median | 57 ms | 47 s |
| Taps dropped, of 12 | 0 | 0 |
| Blank keys, re-requests, disagreements | 0 | 0 |

Still icons fit easily in the 16 MiB PSRAM cache on all four pages, and key images persist across restarts in the 12 MB LittleFS `images` partition (`AD_IMG_HAS`). The link rate in the benchmark is the UART's default 921600 baud, not measured on the board, and the panel's paint time on a switch was not measured.

## CI

GitHub Actions runs these on every pull request and every push to main:

| Workflow, job | What it checks |
|---|---|
| `ci.yml`, host | Lint, tests with the 73 % coverage floor, terminal check and dependency audit, on Windows with Python 3.11, 3.12 and 3.14 |
| `ci.yml`, host-linux | The tests that are not Windows-only, on Linux under Xvfb (Python 3.11 and 3.14) |
| `ci.yml`, host-lock | The tests in a clean venv installed from `host/requirements.lock`, on Windows with Python 3.11 and 3.14 |
| `ci.yml`, host-lock-linux | A clean venv installed from `host/requirements.lock` on Linux (Python 3.12), then an import of every package the first start checks for, under Xvfb |
| `ci.yml`, firmware-analysis | `cppcheck` on the firmware sources |
| `ci.yml`, firmware | Firmware build in the ESP-IDF 6.1.1 container, its checks (`tools/fw_check.py`), packaging, native LVGL tests at 1280 x 800 (as drawn, and turned 90° and 270° as on the panel), and the image cache benchmark with `--check` on 7 x 4, 6 x 3 and 8 x 4 keys |
| `ci.yml`, virtual-panel | The whole firmware on Linux under AddressSanitizer and UndefinedBehaviorSanitizer: the virtual panel, Wi-Fi link and T3 bridge tests ([TESTING.md](TESTING.md)) |
| `t3-bridge.yml` | The T3 bridge image for amd64 and arm64, when the bridge or the host files in it change; main publishes it |
| `editor-smoke.yml` | The editor smoke test, when `host/**` or the smoke test changes |
| `audit.yml` | `pip-audit` on the versions in `host/requirements.lock`, once on Windows and once on Linux, because each skips the packages marked for the other system. It runs when `host/requirements*` changes and every Monday |

A pull request runs the steps of the three firmware jobs (firmware-analysis, firmware and virtual-panel) only when it changes something they build or test: `esp/`, `vendor/`, `VERSION`, a workflow, the T3 bridge, the host's side of the link, or the native and virtual panel tests. The `changes` job at the top of `ci.yml` has the list. A pull request for the host or the docs skips them. The jobs still report, and the host jobs always run in full. Pushes to main and releases build everything.

[VERIFICATION.md](../VERIFICATION.md) says what the checks cover and what nobody has tried on the panel. [RELEASING.md](RELEASING.md) describes the release process. For design background, see [SMARTDECK_COMPARISON.md](SMARTDECK_COMPARISON.md) and [ELGATO_RESEARCH.md](ELGATO_RESEARCH.md).
