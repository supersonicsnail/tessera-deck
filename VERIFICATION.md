# Verification

This page says what is tested automatically and what has not been tried or measured on the board yet.

## Tested automatically

CI and `python -m unittest discover -s tests` run over 1,600 tests (1,693 on Linux, skipping platform-specific tests on each OS) on Windows and on Linux. None needs hardware.

| Area | What the tests cover |
|---|---|
| Configuration | Validation, migration and versioning, rotating backups and restore, import review, secret redaction |
| Host engine | Every bundled button, every action type, folders, toggle states, pinned keys, recursion guard |
| Reliability | Bounded queue and back-pressure, slow lane and duplicate presses, stale presses, reconnect policy, killable commands, profile lock, long-running behavior |
| USB protocol | Handshake with a scripted serial port (accepted, other board, wrong protocol, silence, garbage), port selection |
| Security | Shell and URL substitution, credentials from the environment, scoped plugin tokens, event filtering, import approval |
| Features | Counters and timers (including restarts), key colors, ambient screen and weather (fake HTTP), PC state binding, long press, hold to confirm and panel lock as the host sends them, AI adapters, plugins (with one real example process), dry run, online icons (fake HTTP) |
| Distribution | Firmware packages (checksums, board, tampering, path traversal), installer with a fake esptool, update check and verified download, diagnostics bundle, setup and uninstall |
| Cockpit | T3 Code, to-do, Discord, mixer and status payloads, the rail and its shortcuts, wide keys and every widget, T3 question binding, snooze persistence, rich message tiles and settled history, Discord local IPC, Claude Code hooks |
| Editor | Local server security, persistence, conflicts and the static front end |

Other automatic checks:

- The native LVGL tests (`tests/native`) build the real firmware UI and model for the PC. They render 1280 x 800 frames, also with the screen created as the 800 x 1280 portrait panel turned 90° and 270° and every tap sent as the raw point the touch controller reports, drive touch input and check the image cache limit, key colors, the ambient screen, hold events, the rail, the T3 Code, to-do, Discord, mixer and status screens, wide keys and text contrast. The firmware's own touch handling for hold, lock and swipe runs there only against simulated touches.
- CI compiles the firmware with ESP-IDF 6.1.1 and runs `cppcheck` on the sources.
- `tests/cache_bench.py` runs the real host against the firmware's image cache, model and UI on 7 x 4, 6 x 3 and 8 x 4 keys.
- The editor smoke test opens the editor in a real browser and checks the deck, dialogs, focus, axe accessibility rules and Google Tasks setup, cancellation, sign-out and rail capacity with simulated Google responses (see [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md)).
- `ruff` finds syntax errors, undefined names, unused imports and bug-prone patterns. `pip-audit` checks the host's packages.
- `python host/tessera_terminal.py --check` checks the terminal UI.

## On the board

On 12 December 2026 the Waveshare ESP32-P4-WIFI6-DB and 10.1" display showed the correct picture,
rotation and colours. Backlight control and touch on all 28 keys worked. Flashing over the USB-C UART
port worked without pressing BOOT.

On 23 December 2026 a scripted run with test content had no late frame in seven runs, each after a restart: 5,785 frames,
each on the glass at the first refresh after it was due. It covers page flicks and drags, taps, opening every screen,
the T3 list and an open thread (scrolling, a long message arriving, also while scrolling), to-do pages and ticks, fader
drags, changing PC readings, Discord voice activity, notices, quick settings and the clock. A finger was played back by
the firmware. Wi-Fi was connected, and in three of the runs a server made 4,646 connections to the panel and sent
broadcasts meanwhile. It does not cover key images that animate, the 6 x 3 and 8 x 4 grids or content larger than the
test's. Before this work, opening a full To-do, Mixer, Discord or T3 screen skipped a frame, and
a long T3 message stopped a scroll for about a third of a second.

5 GHz Wi-Fi through the ESP32-C5 was verified on the real Waveshare board (−35 dBm signal,
620/620 frames at 60 fps under traffic). On 24 December 2026 pairing, key presses, updates and recovery over Wi-Fi were
measured from a Linux computer: [results](docs/WIFI.md#to-check-on-the-board).

See the [board guide](docs/WS10.md#check-on-the-hardware) for repeat checks. The hardware smoke
script checks identity, layout upload, synthetic presses, boot stability, brightness and UTF-8.
The virtual panel tests cover encrypted Wi-Fi pairing, network scanning, the C5 watchdog, Wi-Fi OTA
and the T3 bridge.

## Not tried or not measured

| What | What is unknown |
|---|---|
| Installation, Wi-Fi OTA and recovery | Firmware installation from the editor window with a published package (no fork release published yet). The update itself over Wi-Fi, and recovery after an interruption, worked on the board |
| Wi-Fi hardware | 24-hour SDIO soak (6¼ hours passed), SDIO 40 MHz, and real Windows firewall (`--wifi-firewall`) / mDNS (`tessera.local`) |
| Windows quick-settings audio switching | Real Windows default output/input device switching from the quick-settings shade |
| Live third-party OAuth / RPC | Live Discord desktop local RPC, Google Tasks OAuth and the Spotify Web API against real accounts |
| Swipe right to go back | Whether a real finger can trigger a key accidentally during the gesture |
| Tap to screen | The time from a finger on the glass to the pressed look, filmed at a high frame rate |
| Touch accuracy | Missed or wrong keys when every key is tapped many times, edges included |
| Long sessions | Long-press timing, USB unplug, panel reset, Windows sleep and resume, panel memory use over days |

After flashing a new version, go through the hand-tried list first. [CHANGELOG.md](CHANGELOG.md) lists what changed.
