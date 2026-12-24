<h1 align="center">
  <img alt="Tessera" src="docs/images/logo.svg" height="72">
</h1>

<p align="center">
  <strong>A DIY Stream&nbsp;Deck on a 10.1-inch touchscreen.</strong><br>
  28 touch keys, live widgets, T3 Code threads, a to-do list and Discord voice controls, on a Waveshare ESP32-P4 board, at 60&nbsp;fps.
</p>

<p align="center">
  <a href="https://github.com/supersonicsnail/tessera-deck/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/supersonicsnail/tessera-deck/actions/workflows/ci.yml/badge.svg"></a>
  <img alt="Runs on the real board" src="https://img.shields.io/badge/board-running-35D07F">
  <img alt="60 fps on the board" src="https://img.shields.io/badge/display-60%20fps%20on%20the%20board-35D07F">
  <img alt="1280 x 800, 7 x 4 keys" src="https://img.shields.io/badge/screen-1280%C3%97800%20%C2%B7%207%C3%974%20keys-5AA9FF">
  <img alt="Windows 10/11" src="https://img.shields.io/badge/host-Windows%2010%2F11-0078D4?logo=windows&logoColor=white">
  <img alt="Linux" src="https://img.shields.io/badge/host-Linux-FCC624?logo=linux&logoColor=black">
  <img alt="ESP-IDF 6.1" src="https://img.shields.io/badge/ESP--IDF-6.1-E7352C?logo=espressif&logoColor=white">
  <img alt="LVGL 9.6" src="https://img.shields.io/badge/LVGL-9.6-2C3E50">
  <img alt="License: MIT" src="https://img.shields.io/badge/license-MIT-blue">
</p>

<p align="center">
  <img src="docs/images/hero.png" alt="The panel's main page: a clock, CPU and T3 Code widgets across the top, then 21 keys for apps, media, the microphone, lights and builds, with the side rail for Keys, T3, To-do, Mixer and PC" width="860">
</p>

This is a fork of [Tessera](https://github.com/catorendal-a11y/tessera-deck), rebuilt for one hardware setup: the **Waveshare ESP32-P4-WIFI6-DB** board with the **Waveshare 10.1-inch DSI touchscreen**, turned to landscape at 1280 × 800. Instead of scaling up the original 6 × 3 layout, every screen is laid out for the bigger glass: 28 keys per page (7 × 4), wide widget keys, and screens for your [T3 Code](https://github.com/pingdotgg/t3code) threads, a to-do list, Discord voice controls, a sound mixer and the PC's readings. You set it up in a drag-and-drop editor on Windows or Linux. No soldering, no account, no cloud.

## Where it stands

*December 2026.* The panel runs on the real board and screen, and the 60 fps test on the board passes on every screen.

| | |
|---|---|
| ✅ **Running on the hardware** | Picture, rotation, colours, backlight and touch on all 28 keys checked on the board. Flashing works over the board's USB-C port with no BOOT button. |
| ✅ **60 fps** | On 23 December 2026 a scripted run over every screen with test content (swipes, scrolling, faders, opening each screen, lists and messages that change) had no late frame in seven restarts, 5,785 frames in all, three of them with heavy Wi-Fi traffic. A refresh is 16.7 ms. [VERIFICATION.md](VERIFICATION.md) says what it covers. |
| ✅ **T3 Code screen** | Your coding threads at a glance. Read rich rendered messages from the host/Zima bridge, answer questions (bound to the displayed request), send live suggested prompts, settle or snooze threads (persisted across restarts), browse and restore settled history, or stop a thread. |
| ✅ **To-do screen** | Synced both ways with Google Tasks and kept on the panel, so ticks made while the PC is off reach Google later. |
| ✅ **Discord screen** | Local RPC voice controls (mute, deafen, leave, quick-join channels, speaking indicators) and Mixer-style per-user volume faders. |
| ✅ **Swipes and the away clock** | One finger swipes pages, two fingers swipe profiles. Without its PC the panel shows a network clock, then goes dark. |
| 🧪 **Wi-Fi** | 5 GHz Wi-Fi verified on the real Waveshare board (−35 dBm, 620/620 frames at 60 fps under traffic), with 5 GHz preference, 30 s C5 watchdog, network picker (*Find networks*) and editor Wi-Fi OTA. Pairing, updates over Wi-Fi and a 6¼-hour run worked on the board from a Linux computer ([measurements](docs/WIFI.md#to-check-on-the-board)). Still to verify: a 24 h run, SDIO 40 MHz and Windows firewall/mDNS. |
| ⏳ **First release** | No release of this fork is published yet. Until then, build from source ([Install](docs/INSTALL.md#flash-from-source)). |

The [roadmap](docs/ROADMAP.md) lists what is not done yet.

## The screens

| T3 Code: a thread asks you | Your T3 Code threads |
|---|---|
| <img src="docs/images/panel-t3.png" alt="An open T3 Code thread: the agent's message on the left, its question with four options and Stop the thread on the right"> | <img src="docs/images/panel-t3-list.png" alt="The T3 Code list: one thread waiting for you, two working, one done and one failed, each with settle and snooze buttons"> |

| To-do, synced with Google Tasks | Sound mixer |
|---|---|
| <img src="docs/images/panel-todo.png" alt="The to-do screen: five open tasks, two starred, two with a due day, and two done ones struck through"> | <img src="docs/images/panel-mixer.png" alt="The mixer: faders for the speakers, Spotify, Firefox (muted), Discord and the microphone"> |

| This PC | Away clock |
|---|---|
| <img src="docs/images/panel-status.png" alt="Twelve live readings from the PC: CPU and GPU load and temperature, memory, disk, network, uptime, clock speed and power"> | <img src="docs/images/panel-ambient.png" alt="The ambient clock in large coloured block digits, with the date below"> |

<p align="center">
  <img src="docs/images/editor-widgets.png" alt="The editor: the rail, the keys with their page tabs, the selected key's settings and the action list" width="900">
  <br><sub>The editor, where you build pages by dragging actions onto keys.</sub>
</p>

<sub>Every panel picture is drawn pixel for pixel by the real firmware, built for the PC as the <a href="docs/TESTING.md">virtual panel</a>, with sample data (`tools/readme_shots.py` redraws them). The editor picture is a screenshot of the real editor.</sub>

## Hardware

| Part | What it is |
|---|---|
| [Waveshare ESP32-P4-WIFI6-DB](https://docs.waveshare.com/ESP32-P4-WIFI6-DB) (the unsoldered `-U` variant works) | ESP32-P4 v3.x with 32 MB PSRAM and 32 MB flash. Its USB-C port is a CH343 USB-UART bridge; Tessera talks to the PC through it. The ESP32-C5 on the board is the Wi-Fi radio ([Wi-Fi link](docs/WIFI.md)). |
| [Waveshare 10.1-DSI-TOUCH-A](https://www.waveshare.com/wiki/10.1-DSI-TOUCH-A) | 10.1-inch IPS, 800 × 1280 (JD9365, two MIPI-DSI lanes), shown turned to landscape as 1280 × 800. 10-point touch (GT9271). The backlight is set over I2C. |

The screen connects to the board's MIPI-DSI connector with the flat cable that comes with it. You also need a USB-C cable that carries data, and a PC with Windows 10/11 or Linux (X11, or KDE Plasma or GNOME on Wayland). [The board guide](docs/WS10.md) has the pins and what was checked on the hardware.

> [!NOTE]
> No other board or screen is supported in this fork. For the original 7-inch boards, use [upstream Tessera](https://github.com/catorendal-a11y/tessera-deck). macOS is not supported, and Wayland desktops other than Plasma and GNOME only partly ([Tessera on Linux](docs/LINUX.md)).

## Quick start

> [!NOTE]
> These steps use a release zip. This fork has no release yet, so for now flash the panel and run the host from source: [Install → Flash from source](docs/INSTALL.md#flash-from-source).

### Quick start on Windows

1. Unpack `tessera-host-<version>.zip` from the [latest release](https://github.com/supersonicsnail/tessera-deck/releases/latest) and double-click `Tessera.cmd`. The first start sets everything up and opens the editor. You need no build tools.
2. Connect the panel with USB.
3. Open **Panel → Panel firmware and updates …**. The dialog checks the board's chip and chooses the firmware. Press *Install*. Windows may ask for the CH343 driver the first time; Windows Update installs it.
4. Click an action in the list on the right. It becomes a new key, and changes are saved automatically.
5. Press the key on the panel. Keys run only there, never in the editor.

Windows SmartScreen may warn about the download because Tessera is not code-signed; [Install](docs/INSTALL.md#download-and-verify) shows how to check it against `SHA256SUMS`. Tessera needs 64-bit (x64) Python 3.11 or newer, and the first start installs Python 3.12 with winget if none is found. If Tessera picks the wrong USB port, choose the panel's port in **⚙ Program settings**.

From a terminal (cmd or PowerShell):

```
curl.exe -L -o tessera-host.zip https://github.com/supersonicsnail/tessera-deck/releases/latest/download/tessera-host.zip
mkdir Tessera
tar -xf tessera-host.zip -C Tessera --strip-components=1
Tessera\Tessera.cmd
```

### Quick start on Linux

The host runs in an X11 session, or in a Wayland session on KDE Plasma or GNOME.

Unpack the release zip and run `./Tessera.sh`. It needs Python 3.12 or newer with `venv`, `xdotool` and `xclip`. Click the tray icon to open the editor.

  ```
  curl -L -o tessera-host.zip https://github.com/supersonicsnail/tessera-deck/releases/latest/download/tessera-host.zip
  unzip -q tessera-host.zip && mv tessera-v* Tessera
  ./Tessera/Tessera.sh
  ```

Add your user to the group `uucp` (Arch) or `dialout` (Debian, Ubuntu) and log in again, so it may open serial ports. Then continue with step 2 above.

A Wayland session needs other tools than `xdotool` and `xclip`. On GNOME, window actions and smart profiles also need Tessera's extension for GNOME Shell (marked for GNOME 51 only), which `./Tessera.sh --gnome-extension` or `tessera --gnome-extension` installs. [Tessera on Linux](docs/LINUX.md#wayland) has the full list, the tray menu and what differs from Windows.

### Updating

Open **Panel → Panel firmware and updates …** and press *Check for updates*. The editor updates Tessera, starts it again and then offers the panel's firmware. [Install](docs/INSTALL.md#update-the-windows-program) has the details.

## What it does

- **Screens:** as many pages of keys as you like, your T3 Code threads, a to-do list, Discord voice controls, a sound mixer and the PC's readings. A side rail you arrange yourself switches between them and can hold shortcuts to up to three of your pages. Swipe with one finger for the next page, with two for the next profile.
- **Wide keys and widgets:** a key can cover two or three slots and show the clock, the date, CPU, GPU, memory, network, volume, your T3 Code threads, your next meeting, the music that plays or a timer.
- **T3 Code:** see which threads work, which wait for you and which failed. Read rich rendered messages, answer a question, send a live suggested prompt, settle or snooze a thread (persisted across restarts), browse and restore settled history, or stop it. A home server can feed this screen too, so it works without the PC.
- **To-do:** your Google Tasks list, both ways. Star = important, due days shown, ticks are kept on the panel until Google has them.
- **Discord:** local RPC voice controls (mute, deafen, leave, quick-join channels, speaking indicators) and Mixer-style per-user volume faders.
- **Icons:** real app icons from the PC, 1,895 Lucide icons or your own images.
- **Live gauges:** CPU, GPU, VRAM, RAM, disk, network, temperatures, voltages, power, fan and FPS. The status screen shows up to 12 of them.
- **Profiles that follow the program in front.** Hold Home to stay on the one you are in.
- **Over 130 ready-made actions** and 10 profile templates for Windows, VS Code, browsers, meetings, media, Codex, Claude Code and ZCode.
- **Macros:** multi-step actions, long press, double press, hold to confirm, toggle keys, counters and timers.
- **Scripts and plugins:** run a script from a key, drive the panel from your own scripts with the local API or `deckctl`, and add plugins. Plugins for Home Assistant (through the PC) and OBS Studio are included, as are Claude Code hooks.
- **When the PC is away:** a network clock, night hours, then a dark screen. The layout is kept on the panel, so it starts with your keys.
- An editor that flashes the panel without a toolchain, a banner that says why a key failed, auto-dim, and over 1,600 automated tests, including the whole firmware running on the PC as a virtual panel.

See [all features](docs/FEATURES.md).

## How it works

```mermaid
flowchart LR
    subgraph PC["PC: Windows or Linux"]
        Editor["Editor (WebView2 or a browser tab)"] -->|profiles.json| Host
        Tray["Tray app"] --> Host
        CLI["deckctl / hooks"] -->|loopback API| Host
        Sensors["Windows counters, Libre Hardware Monitor<br/>or hwmon on Linux"] --> Host
        Host["tesserad: the host<br/>actions, profiles, sensors"]
    end
    Host <-->|"USB serial, or Wi-Fi<br/>(encrypted, paired)"| Panel["ESP32-P4 panel, 10.1-inch<br/>LVGL UI, touch, 60 fps"]
    T3["T3 Code"] -.->|threads| Host
    Tasks["Google Tasks"] <-.->|to-do| Host
    Bridge["Home server:<br/>T3 bridge (Docker)"] -.->|"Wi-Fi, T3 screen only"| Panel
```

The host is the only owner of the USB port. It sends the page to the panel, receives key presses and runs the actions on the PC. The editor and the control API listen on `127.0.0.1` only.

## Documentation

| | |
|---|---|
| [Features](docs/FEATURES.md) | Everything Tessera does |
| [Install](docs/INSTALL.md) | Start options, flashing from source |
| [Tessera on Linux](docs/LINUX.md) | The tools the Linux host needs and what differs from Windows |
| [Using Tessera](docs/USING.md) | Actions, gauges, sensors, scripts, troubleshooting |
| [Plugins](docs/PLUGINS.md) | Write your own integration |
| [Serial protocol](docs/PROTOCOL.md) | What the host and the panel say to each other |
| [Wi-Fi link](docs/WIFI.md) | The panel over Wi-Fi: pairing, encryption, the T3 bridge for a home server |
| [Development](docs/DEVELOPMENT.md) | Project layout, tests and tools |
| [Testing](docs/TESTING.md) | The virtual panel: the real firmware on the PC |
| [Contributing](CONTRIBUTING.md) | Reporting bugs and sending changes |
| [Security](SECURITY.md) | Imported profiles, tokens and network use |
| [Verification](VERIFICATION.md) | What the tests cover and what was checked on a real panel |
| [The board](docs/WS10.md) | The Waveshare ESP32-P4-WIFI6-DB and the 10.1-inch screen: pins, building, what to check on the hardware |
| [Roadmap](docs/ROADMAP.md) | What is not done yet |

## Credits and license

Tessera was written by [catorendal-a11y](https://github.com/catorendal-a11y/tessera-deck); this fork ports it to the Waveshare hardware.
Built with [ESP-IDF](https://github.com/espressif/esp-idf), [LVGL](https://lvgl.io), Waveshare's JD9365 display driver, [cJSON](https://github.com/DaveGamble/cJSON) (MIT), [Lucide](https://lucide.dev) icons (ISC), DejaVu fonts and the Montserrat font (OFL) that comes with LVGL.
Optional sensors come from [Libre Hardware Monitor](https://github.com/LibreHardwareMonitor/LibreHardwareMonitor)
(MPL-2.0). Tessera is inspired by Stream Deck and [OpenDeck](https://github.com/nekename/OpenDeck) and is not
affiliated with Elgato or Corsair; Stream Deck is a trademark of its owner.

Tessera is released under the [MIT License](LICENSE). Third-party components keep their own licenses (see
`vendor/lucide/LICENSE` and the component directories).
