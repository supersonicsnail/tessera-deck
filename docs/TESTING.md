# Testing without a board: the virtual panel

The virtual panel is the firmware itself running on a Linux PC. `tests/sim` compiles the unchanged `esp/main` sources
(`app_main`, the console loop, the model, the image cache, the UI) and `esp/components/tessera_ws10` together with
stand-ins for the ESP-IDF pieces they call: FreeRTOS tasks become threads, the UART becomes a pseudo-terminal, LittleFS
and NVS become files, and the I2C bus, the DSI panel, the GT9271 touch controller and the screen's backlight MCU are
small models that check how the firmware drives them. LVGL is configured from the firmware's own `sdkconfig.h`, so the
pixels are the ones the board draws.

The host opens the virtual panel's port exactly like the board's COM port, so the real host code (`PanelSerial`, the
OTA upload, `tests/hardware_smoke.py`) runs against it unchanged.

It complements the other two loops:

| Loop | What it runs | Use it for |
| --- | --- | --- |
| `tests/native` | the UI and model only, driven from C++ | the UI's look and logic, quickly |
| **virtual panel** | the whole firmware, behind a serial port | the protocol, persistence, updates, restarts, bring-up order, touch, timing |
| the board | everything, for real | speed, the display and touch hardware, Wi-Fi, power |

## Quick start

On Linux (the dev container in `.local/devenv` has everything; elsewhere you need CMake, Ninja, GCC and Python with
`host/requirements.txt`):

```sh
cd esp && idf.py -B build/idf6 reconfigure && cd ..        # once: sdkconfig.h and the LVGL sources
cmake -S tests/sim -B build/sim -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build/sim
python -m unittest tests.test_virtual_panel                 # the end-to-end tests
python tools/vp_shots.py                                    # every screen as a PNG, build/vp-shots/index.html
python tools/vp_bench.py                                    # timings, compared with earlier runs
python tools/fw_check.py                                    # sizes, partitions, sdkconfig, host/firmware constants
```

To poke at it by hand:

```sh
python tests/virtual_panel.py run --dir build/vp            # prints its port, e.g. /dev/pts/3; Ctrl+C stops it
python tests/virtual_panel.py ctl --dir build/vp state      # backlight, panel power, tasks and stack use, counters
python tests/virtual_panel.py tap --dir build/vp 210 170    # a finger at x 210, y 170 (landscape pixels)
python tests/virtual_panel.py shot --dir build/vp shot.png
python tests/virtual_panel.py host-script tests/hardware_smoke.py --port /dev/pts/3
```

## What a test can do

`tests/virtual_panel.py` has the `VirtualPanel` class. Everything below is in its docstrings.

- **The link.** `panel.port` is the host's side of the UART, paced at 921600 baud (`baud=0` removes the pacing; `latency_ms`
  adds delay). The firmware's 8 KB receive buffer is modelled: bytes past it are dropped and counted.
- **Touch.** `tap(x, y)`, `swipe(...)` with one or more fingers, `touch(*points)` to hold, all in the UI's landscape
  pixels and turned into the raw portrait points the GT9271 reports. `find('Build')` and `tap_text('Build')` find a key by
  its label in LVGL's live object tree (`ui_tree()`: every object with its type, box, text and state).
- **What the glass shows.** `screenshot()` is the panel's 800 x 1280 RGB565 frame buffer, turned back to landscape.
  `ui_text()` is the firmware's own description of the screen (`ui_debug_visible_text`). `state()['backlight']` is
  the last value written to the backlight register (0x45/0x96).
- **Time.** The firmware's clock (`esp_timer`, FreeRTOS ticks, `time()`) is virtual. `frozen=True` stops it and
  `advance(ms)` moves it, so animations and timeouts become repeatable; `advance(10 * 60 * 1000)` reaches a 10-minute
  timer at once. `speed=4` runs four times faster.
- **Restarts.** `restart()` (esp_restart), `panic()` (a crash), `power_cut()`: the process exits and starts again with
  the same flash and the matching reset reason, which `get_info` reports. The task watchdog is real: a task that stops
  feeding it restarts the panel.
- **Flash.** `/store` (LittleFS) and NVS are files in the panel's directory and survive restarts; a fresh panel has
  empty flash and formats it as the board does on first boot. OTA writes the image into a slot file, checks it like
  the bootloader (magic, chip id, chip revision, checksum, SHA-256) and rolls back an image that is not confirmed.
- **Faults.** `fault("hang:ad_usb_console")` stalls the console until the task watchdog restarts the panel. Other `fault(name, count)` options: `nvs_no_free_pages`, `store_mount_fail`, `store_full`, `power_cut_in_write`
  (half a file reaches flash, then the power goes), `ota_begin_fail`, `ota_write_fail`, `i2c_nack_45` (the backlight
  MCU stops answering), `touch_absent`, `dma2d_late` (a DMA2D copy finishes 250 ms late). `touch_addr=0x14` or `'none'` changes the touch controller at boot.
- **Hardware checks.** `trace()` lists what the firmware did to the hardware in order: the I2C bus, the LDO for the
  DSI PHY (channel 3 at 2500 mV), the DSI bus, the JD9365 timing, each register write to the screen MCU, the touch
  probe, task creation with stack sizes and cores. The DSI model computes the refresh rate and lane load from the
  timing the firmware sets.
- **Measurements.** `stats()`: frames, CPU time per frame, pixels per frame, gaps between frames and touch-to-frame
  latency. `state()['tasks']`: each task's stack, requested and used. `state()['counters']`: I2C transfers, flash bytes
  written, NVS writes, UART bytes dropped.

## The tools

| Tool | What it does |
| --- | --- |
| `tests/test_virtual_panel.py` | End-to-end tests: bring-up order and registers, `get_info`, the host handshake, `hardware_smoke.py`, taps and wake, both touch addresses, brightness and its flash wear, every screen, layout persistence through restarts and power cuts, crash reports, OTA update, confirm and rollback, a damaged image, a UART flood, a protocol fuzz, touch target sizes, labels that fit, an idle screen that stays still. Skipped when the binary is missing. |
| `tools/vp_shots.py` | Photographs every screen and state (pressed, pending, notices, lock, the T3 screen and its threads, mixer, status, Discord, Spotify, to-do, quick settings, ambient, the three grids, host lost) into `index.html`. The pictures are the same to the pixel in every run. CI compares them with `tests/goldens/panel` (`--golden DIR --threshold 0`) and, when one differs, uploads them with `-diff.png` images as `panel-screenshots`. After a change you want, look at the new pictures and save them: `python tools/vp_shots.py build/vp-shots --save-golden tests/goldens/panel`. A missing or extra picture fails too. |
| `tools/vp_bench.py` | Boot time, `get_info` round trip, CPU per full redraw, touch-to-frame, release-to-event, a 28-key layout push, idle redraws, OTA speed (`--ota`), stack use. Each run goes into a history file with its commit; the table shows the previous and the best run and marks changes beyond 15 %. |
| `tools/vp_perf.py` | The instructions one redraw of every screen takes, and of a page change, a key press and a swipe, with a check that no pixel changed (`DEV_PERF=1 .local/devenv/dev python tools/vp_perf.py`). The counts barely move between runs, so a change of a few percent is real. |
| `tools/vp_t3_redraw.py` | Times redraws of six long T3 rows. |
| `tools/fw_check.py` | Needs only a firmware build: the app against its OTA slot, the bootloader against its room, the partition table against the flash, sdkconfig settings the design depends on (rollback, the watchdog, PSRAM, rotation), and the constants the host and the firmware must share (chunk sizes, windows, cache size, layout size, baud rate, image size). |
| `-DSIM_SANITIZE=ON` | Builds `build/sim-asan` with AddressSanitizer and UndefinedBehaviorSanitizer; run any of the above with `TESSERA_SIM_EXE=build/sim-asan/virtual_panel`. |
| `-DSIM_ROTATION=270` | The panel mounted the other way up. |

A crash prints `PANIC: signal ... in task '...'` and a backtrace in the panel's `stderr.log`; `addr2line -e
build/sim/virtual_panel <address>` gives the source line. A failed test keeps the panel's directory (it prints where):
`stderr.log` has the firmware's log, `trace.jsonl` the hardware trace, `link.log` every byte on the UART with a time.

## What it cannot tell you

- **Speed on the P4.** CPU times are this PC's. The bench multiplies them by a factor to estimate the P4, and that
  factor is a guess until it is measured (see below). The UART timing is close to the board's; drawing time is not.
- **Stack sizes.** A 64-bit PC with glibc uses more stack than the RISC-V P4, so threads get `SIM_STACK_FACTOR` (2) times
  the requested size and report what they used. A growing number is worth a look; the number itself is not the P4's.
- **Real hardware behaviour.** The models follow the datasheets and the vendor drivers' call order, not the silicon:
  DSI signal integrity, touch noise, the CH343's own buffering, PSRAM bandwidth, flash write times, heat and power.
- **Wi-Fi and the ESP32-C5.** `sim_wifi.cpp` stands in for them: a saved network connects at once, and with `SIM_LINK_PORT` the firmware's own link server listens on that TCP port, so `tests/test_wifi_link.py` pairs, handshakes and talks to it. Radio, range, power save and the C5 itself are not modelled.

## Calibrating against the board

When the board is here, run the same scenario on both and record the ratio:

1. Flash the firmware, connect, and run `tests/hardware_smoke.py` on the board; it must pass as it does here.
2. Measure a full redraw on the board (switch `AD_SCREEN ambient` and `deck` a few times with the firmware's frame time
   logging on) and compare it with `full_redraw_cpu_us_p50` from `tools/vp_bench.py`. Put the ratio in
   `.local/scoreboard/calibration.json` as `cpu_factor` and set `uncalibrated` to false.
3. Compare the boot trace (`idf.py monitor`) with `trace.jsonl`: the bring-up order and the register writes must match.
   Where they differ, the model is wrong: fix it in `tests/sim` so the next change is tested against the truth.
