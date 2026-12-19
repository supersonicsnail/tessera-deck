# Verification

This page says what is tested automatically and what has not been tried or measured on the board yet.

## Tested automatically

CI and `python -m unittest discover -s tests` run over 1,400 tests on Windows and on Linux. Each system skips the tests written only for the other. None needs hardware.

| Area | What the tests cover |
|---|---|
| Configuration | Validation, migration and versioning, rotating backups and restore, import review, secret redaction |
| Host engine | Every bundled button, every action type, folders, toggle states, pinned keys, recursion guard |
| Reliability | Bounded queue and back-pressure, slow lane and duplicate presses, stale presses, reconnect policy, killable commands, profile lock, long-running behavior |
| USB protocol | Handshake with a scripted serial port (accepted, other board, wrong protocol, silence, garbage), port selection |
| Security | Shell and URL substitution, credentials from the environment, scoped plugin tokens, event filtering, import approval |
| Features | Counters and timers (including restarts), key colors, ambient screen and weather (fake HTTP), PC state binding, long press, hold to confirm and panel lock as the host sends them, AI adapters, plugins (with one real example process), dry run, online icons (fake HTTP) |
| Distribution | Firmware packages (checksums, board, tampering, path traversal), installer with a fake esptool, update check and verified download, diagnostics bundle, setup and uninstall |
| Cockpit | Agents, mixer and status payloads, the rail and its shortcuts, wide keys and every widget, Claude Code permission questions (answers, time-outs, fall back to Claude's own dialog), the hook installer |
| Editor | Local server security, persistence, conflicts and the static front end |

Other automatic checks:

- The native LVGL tests (`tests/native`) build the real firmware UI and model for the PC. They render 1280 x 800 frames, also with the screen created as the 800 x 1280 portrait panel turned 90° and 270° and every tap sent as the raw point the touch controller reports, drive touch input and check the image cache limit, key colors, the ambient screen, hold events, the rail, the agents, mixer and status screens, wide keys and text contrast. The firmware's own touch handling for hold, lock and swipe runs there only against simulated touches.
- CI compiles the firmware with ESP-IDF 6.1.1 and runs `cppcheck` on the sources.
- `tests/cache_bench.py` runs the real host against the firmware's image cache, model and UI on 7 x 4, 6 x 3 and 8 x 4 keys.
- The editor smoke test opens the editor in a real browser and checks the deck, dialogs, focus, axe accessibility rules and Google Tasks setup, cancellation, sign-out and rail capacity with simulated Google responses (see [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md)).
- `ruff` finds syntax errors, undefined names, unused imports and bug-prone patterns. `pip-audit` checks the host's packages.
- `python host/tessera_terminal.py --check` checks the terminal UI.

## On the board

On 12 December 2026 the Waveshare ESP32-P4-WIFI6-DB and 10.1" display showed the correct picture,
rotation and colours. Backlight control and touch on all 28 keys worked. Flashing over the USB-C UART
port worked without pressing BOOT.

In the board benchmarks, all 286 swipe and drag frames met the 60 Hz deadline (about 9.4 ms per frame).
Screen switches and full redraws of Keys, Mixer, PC and Clock fit within 16.7 ms. Drawing a tap took
about 1 ms. That measures drawing time only. A full redraw of six long T3 rows took a 32 ms frame.

See the [board guide](docs/WS10.md#check-on-the-hardware) for repeat checks. The hardware smoke
script checks identity, layout upload, synthetic presses, boot stability, brightness and UTF-8.
The virtual panel tests cover encrypted Wi-Fi pairing and the T3 bridge.

## Not tried or not measured

| What | What is unknown |
|---|---|
| Installation and recovery | End-to-end firmware installation from the editor and recovery after an interruption |
| Wi-Fi hardware | ESP32-C5 pairing, reconnects and a 24-hour SDIO soak on the physical board |
| Swipe right to go back | Whether a real finger can trigger a key accidentally during the gesture |
| Tap to screen | The time from a finger on the glass to the pressed look, filmed at a high frame rate |
| Touch accuracy | Missed or wrong keys when every key is tapped many times, edges included |
| Long sessions | Long-press timing, USB unplug, panel reset, Windows sleep and resume, panel memory use over days |

After flashing a new version, go through the hand-tried list first. [CHANGELOG.md](CHANGELOG.md) lists what changed.
