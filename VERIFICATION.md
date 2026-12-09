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
- The editor smoke test opens the editor in a real browser and checks the deck, dialogs, focus and axe accessibility rules (CI only, see [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md)).
- `ruff` finds syntax errors, undefined names, unused imports and bug-prone patterns. `pip-audit` checks the host's packages.
- `python host/tessera_terminal.py --check` checks the terminal UI.

## On the board

Nothing in this fork has run on the Waveshare ESP32-P4-WIFI6-DB with the 10.1" screen yet: the parts are on their way.
[The board guide](docs/WS10.md#check-on-the-hardware) lists what to check first. `python tests/hardware_smoke.py` talks
to a connected panel (identity, layout push, 21 synthetic presses, boot id stability, brightness and UTF-8) and is the
first thing to run on it.

The host, the editor, the protocol, the firmware installer and the firmware's model and UI code are the original
project's, and were checked on its own 7-inch board; [its verification page](https://github.com/catorendal-a11y/tessera-deck/blob/main/VERIFICATION.md)
has those results. What is new here is the board code (display, touch, backlight, the UART link), the 1280 x 800
layout and the key grids.

## Not tried or not measured

| What | What is unknown |
|---|---|
| The board itself | Display, rotation direction, touch orientation, backlight, the CH343 link at 921600 baud and an install from the editor ([docs/WS10.md](docs/WS10.md#check-on-the-hardware)) |
| Screen speed | How long a full 1280 x 800 update takes with the PPA rotating it |
| Swipe right to go back | Whether the gesture works with a finger and never presses the key it starts on. It has run only against simulated touches in the native tests |
| Tap to screen | The time from a finger on the glass to the pressed look, filmed at a high frame rate |
| Touch accuracy | Missed or wrong keys when every key is tapped many times, edges included |
| Long sessions | Long-press timing, USB unplug, panel reset, Windows sleep and resume, panel memory use over days |

After flashing a new version, go through the hand-tried list first. [CHANGELOG.md](CHANGELOG.md) lists what changed.
