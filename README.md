<h1 align="center">
  <img alt="Tessera" src="docs/images/logo.svg" height="72">
</h1>

<p align="center">
  <strong>A DIY Stream&nbsp;Deck: turn a Waveshare ESP32-P4 board and a 10.1-inch touchscreen into an open-source macro deck for Windows and Linux.</strong>
</p>

<p align="center">
  On Linux the host needs an X11 session, or KDE Plasma or GNOME on Wayland: <a href="docs/LINUX.md">Tessera on Linux</a>.
</p>

<p align="center">
  <img alt="Windows" src="https://img.shields.io/badge/host-Windows%2010%2F11-0078D4?logo=windows&logoColor=white">
  <img alt="Linux (X11, Plasma or GNOME on Wayland)" src="https://img.shields.io/badge/host-Linux%20(X11%2C%20Plasma%2FGNOME%20Wayland)-FCC624?logo=linux&logoColor=black">
  <img alt="ESP-IDF 6.1" src="https://img.shields.io/badge/ESP--IDF-6.1-E7352C?logo=espressif&logoColor=white">
  <img alt="LVGL 9.6" src="https://img.shields.io/badge/LVGL-9.6-2C3E50">
  <img alt="Python 3.11+ on Windows, 3.12+ on Linux" src="https://img.shields.io/badge/Python-3.11%2B%20(Linux%203.12%2B)-3776AB?logo=python&logoColor=white">
  <a href="https://github.com/supersonicsnail/tessera-deck/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/supersonicsnail/tessera-deck/actions/workflows/ci.yml/badge.svg"></a>
  <img alt="License: MIT" src="https://img.shields.io/badge/license-MIT-blue">
</p>

This is a fork of [Tessera](https://github.com/catorendal-a11y/tessera-deck), built for one hardware setup only: the Waveshare ESP32-P4-WIFI6-DB board with the Waveshare 10.1-inch DSI touchscreen, in landscape at 1280 × 800. It has 28 touch keys per page (7 × 4) for apps, hotkeys and macros, plus widgets, live PC gauges, a T3 Code screen for your AI coding threads and a sound mixer. You set it up in a drag-and-drop editor, and you can switch the panel to 6 × 3 or 8 × 4 keys there at any time. It needs no soldering.

> [!IMPORTANT]
> You need the [hardware below](#hardware), a USB-C cable that carries data and a PC with Windows 10/11 or Linux (X11, or KDE Plasma or GNOME on Wayland). No other board or screen is supported. Other Wayland desktops are partly supported, macOS not at all.

## Hardware

| Part | What it is |
|---|---|
| [Waveshare ESP32-P4-WIFI6-DB](https://docs.waveshare.com/ESP32-P4-WIFI6-DB) (the unsoldered `-U` variant works) | ESP32-P4 v3.x with 32 MB PSRAM and 32 MB flash. Its USB-C port is a CH343 USB-UART bridge; Tessera talks to the PC through it. The ESP32-C5 on the board gives the panel Wi-Fi, so it can also run without the cable once paired ([Wi-Fi link](docs/WIFI.md)). |
| [Waveshare 10.1-DSI-TOUCH-A](https://www.waveshare.com/wiki/10.1-DSI-TOUCH-A) | 10.1-inch IPS, 800 × 1280 (JD9365, two MIPI-DSI lanes), shown turned to landscape as 1280 × 800. 10-point touch (GT9271). The backlight is set over I2C. |

The screen connects to the board's MIPI-DSI connector with the flat cable that comes with it. [The board guide](docs/WS10.md) has the details and what was checked on the hardware.

## In short

- The T3 Code screen shows your [T3 Code](https://github.com/pingdotgg/t3code) threads: which work, which wait for you, and their questions. You answer, send a quick reply or stop a thread on the panel.
- There is no account, cloud service or subscription. Your profiles stay on your PC, and the host goes online only for features you turn on. [Security](SECURITY.md#what-tessera-contacts) lists every address.
- Firmware, host and editor are open source (MIT), with over 1,400 automated tests, a documented serial protocol and a plugin API.
- You flash the board from the editor without a toolchain.

| The default page on 7 × 4 keys | Answer a T3 Code thread from the panel |
|---|---|
| <img src="docs/images/panel-main.png" alt="The main page on 7 by 4 keys: apps, volume, media and page keys, with free slots to fill"> | <img src="docs/images/panel-t3.png" alt="The T3 Code screen: a thread asks a question, with its options and Stop the thread"> |

| Sound mixer | Live status page |
|---|---|
| <img src="docs/images/panel-mixer.png" alt="The mixer screen: faders for the speakers, three programs and the microphone"> | <img src="docs/images/panel-status.png" alt="Status page with live gauges"> |

<p align="center">
  <img src="docs/images/editor-widgets.png" alt="The editor: the rail, the keys with their page tabs, the selected key's settings and the action list" width="900">
</p>

<sub>The panel images are drawn at 1280 × 800 by the firmware UI itself in a native build. The mixer screen shows sample data; the T3 Code screen comes from the virtual panel (the firmware built for the PC) with a sample thread. The editor image is a screenshot of the real editor.</sub>
## Quick start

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

- Screens: as many pages of keys as you like, your T3 Code threads, a sound mixer and the PC's status. A side bar you arrange yourself switches between them and can hold shortcuts to up to three of your pages. When the panel is idle it shows a clock with the weather.
- Wide keys and widgets: a key can cover two or three slots and show the clock, the date, CPU, GPU, memory, network, volume, your T3 Code threads, your next meeting, the music that plays or a timer.
- Icons: real app icons from the PC, 1,895 Lucide icons or your own images.
- Live gauges: CPU, GPU, VRAM, RAM, disk, network, temperatures, voltages, power, fan and FPS. The status screen shows up to 12 of them.
- Profiles that follow the program in front. Hold Home to stay on the one you are in.
- Over 130 ready-made actions and 10 profile templates for Windows, VS Code, browsers, meetings, media, Codex, Claude Code and ZCode.
- Macros: multi-step actions, long press, double press, hold to confirm, toggle keys, counters and timers.
- Scripts and plugins: run a script from a key, drive the panel from your own scripts with the local API or `deckctl`, and add plugins. Plugins for Home Assistant (through the PC) and OBS Studio are included, as are Claude Code hooks.
- Offline layout, auto-dim, a banner that says why a key failed, and an updater in the editor for the program and the panel's firmware.

See [all features](docs/FEATURES.md).

## How it works

```mermaid
flowchart LR
    subgraph PC["PC: Windows or Linux"]
        Editor["Editor (WebView2 or a browser tab)"] -->|profiles.json| Host
        Tray["Tray app"] --> Host
        CLI["deckctl / hooks"] -->|loopback API| Host
        Sensors["Windows counters, Libre Hardware Monitor<br/>or hwmon on Linux"] --> Host
        Host["tesserad: USB host<br/>actions, profiles, sensors"]
    end
    Host <-->|"USB serial<br/>JSON + line protocol"| Panel["ESP32-P4 panel, 10.1-inch<br/>LVGL UI, touch"]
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
| [Wi-Fi link](docs/WIFI.md) | Plan: the panel over Wi-Fi, pairing, encryption, the Zima T3 bridge |
| [Development](docs/DEVELOPMENT.md) | Project layout, tests and tools |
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
