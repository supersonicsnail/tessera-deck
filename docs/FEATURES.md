# Features

[Back to the README](../README.md)

Tessera turns the **Waveshare ESP32-P4-WIFI6-DB** with the **Waveshare 10.1-inch** touchscreen, in landscape at 1280 × 800, into a Stream Deck-style panel with pages of 28 keys (7 × 4; 6 × 3 or 8 × 4 if you choose), a T3 Code screen for your AI coding threads, a to-do list, Discord voice controls, a mixer, the PC's status, and an idle clock. A small host on the PC, for Windows or Linux, owns the USB or encrypted Wi-Fi connection and runs the actions. It also serves the editor, which shows the same keys as the panel.

This page lists what the latest release does, as it works on Windows. [Tessera on Linux](LINUX.md) says what differs there, and the [changelog](../CHANGELOG.md) lists what changed. For how to use each part, see [Using Tessera](USING.md).

| Editor: a page of widgets | Editor: status page with live gauges |
|---|---|
| <img src="images/editor-widgets.png" alt="A page of widgets in the editor, with the key settings in tabs"> | <img src="images/editor-status.png" alt="Status page with live gauges in the editor"> |

| Panel: main page | Panel: status page |
|---|---|
| <img src="images/panel-main.png" alt="Main page on 7 by 4 keys, drawn by the panel firmware UI"> | <img src="images/panel-status.png" alt="Status page with live gauges, drawn by the panel firmware UI"> |

| Panel: T3 Code screen | Panel: mixer screen |
|---|---|
| <img src="images/panel-t3.png" alt="A T3 Code thread asks a question; its options, and Stop the thread, on the right"> | <img src="images/panel-mixer.png" alt="Faders for the speakers, four programs and the microphone"> |

| Panel: to-do screen | Panel: T3 Code list |
|---|---|
| <img src="images/panel-todo.png" alt="To-do screen synced with Google Tasks, drawn by the panel firmware UI"> | <img src="images/panel-t3-list.png" alt="T3 Code thread list with settle and snooze buttons, drawn by the panel firmware UI"> |

<sub>The editor images show the real editor with this PC's sensor values. The panel images are rendered by the real firmware UI (LVGL) in a native build, not photographed: the key pages with `tools/render_screens.py`, the mixer screen by the native UI test with sample data, the T3 Code screen by the virtual panel (the firmware built for the PC) with a sample thread.</sub>

## On the panel

| Part | What it does |
|---|---|
| Keys | A 7 × 4 grid drawn by LVGL; the editor can switch the panel to 6 × 3 or 8 × 4. Values and labels update in place, so a key is not rebuilt under your finger. The grid is rebuilt only when the page changes. |
| Rail | The buttons down the left edge: the Keys, T3 Code, To-do, Discord, Mixer and Status screens, then up to three shortcuts to your own pages (up to 7 places total). You choose the screens, their order and the shortcuts under **Panel → Sidebar …**. |
| T3 Code screen | Your [T3 Code](https://github.com/pingdotgg/t3code) threads: which work, which wait for you and which finished lately, waiting ones first. Open one to read its latest message (rich rendered tiles when available from the host/Zima bridge, with plain-text fallback; scrolls under your finger), answer its question (bound to the displayed request), send a live suggested prompt, or stop it. Each row can be settled or snoozed (1 hour, 3 hours or tomorrow at 9:00, persisted across restarts), and you can browse and restore settled-thread history. A waiting thread lights a dot on the rail; the panel never jumps to it. Sign in once on the editor's T3 Code page. |
| To-do screen | Your Google Tasks *My Tasks* list, synced both ways. Ticks made while the PC is off are saved on the panel and reach Google when the PC reconnects. |
| Discord screen | Local RPC voice controls for Discord desktop: mute, deafen, leave, quick-join voice channels, speaking indicators, and Mixer-style per-user volume faders (up to 6 users per page). |
| Spotify screen | Playlists, albums, liked and recent songs, search, device choice and playback over the official Web API, with your own Client ID and Premium. |
| Mixer screen | Faders for the speakers, up to five programs and the microphone, and the volume of devices paired with KDE Connect. |
| Status screen | Live gauges for the PC. |
| Clock screen | An idle clock made of brand-colored tiles, with optional weather from Open-Meteo for a city you choose and an icon for sun, cloud, fog, drizzle, rain, snow or thunder. The clock is 24-hour or 12-hour with AM/PM; *Clock format* in Panel → Display follows Windows by default. |
| Offline layout | The panel keeps the last layout (up to 16 KB `layoutMax`, with the previous one as a backup) in LittleFS and shows it when the PC is off or the host is not running. |
| Boot screen | At power-on the logo builds itself tile by tile and the wordmark switches on, then the keys appear, 1.4 s in all. |
| Banner | A short message across the top of whatever screen is open: why a key failed, or a line from `deckctl say` or a plugin. A tap closes it. |
| About sheet | A long press on the logo shows the firmware version, whether the PC is connected and a brightness slider. Tap outside to close. |

### Touch

| Gesture | Result |
|---|---|
| Tap a key | Runs its actions. |
| Hold a key for about 0.4 seconds | Runs the key's *Held* actions, if it has any. |
| Hold **Home** | Locks the profile: the panel stops following the program in front, and Home turns orange. Hold it again to unlock. |
| Two quick taps | Run the *Double-press* actions. A key with a double press waits about a third of a second before its normal action runs. |
| Hold a key marked *Hold to confirm* | Runs only after a 0.6 s hold while a ring fills. Lifting or sliding off earlier does nothing. |
| Swipe left or right on the keys, one finger | Next or previous page of the profile. Pages a folder key opens are left out: inside a folder a swipe right is Back. The dots under the keys show which page you are on, and at the first or last page they give a short shake. A swipe never presses the key it starts on. |
| Swipe left or right with two fingers | Next or previous profile, in the order of the profile list (no wrap). The new profile's name shows over the keys for a second. |
| Touch a dark screen | Wakes the panel without pressing a key. |
| *Lock panel* step | The panel ignores taps on keys and the rail. The logo becomes a lock badge. Hold it for 2 s to unlock. |

### Keys and widgets

- A key can cover two or three slots (wide keys).
- Widgets on wide keys: clock, date, processor, graphics card, memory, network speed, volume, T3 Code and next meeting. A wide key can also show the music that plays, the music of a device paired with KDE Connect, or a timer's countdown.
- Real app icons come from the Windows shell at 256 px (Store apps, shortcuts and aliases included). You can also use 1,895 bundled [Lucide](https://lucide.dev) icons and your own PNG, JPEG, GIF and WebP images.
- The panel's 16 MiB PSRAM image cache stores native per-grid key images (`160` px on 6 × 3, `112` px on 7 × 4, `104` px on 8 × 4) as RGB565A8 (3 bytes per pixel), backed by the 12 MB LittleFS `images` partition so key images persist across restarts without re-uploading (`AD_IMG_HAS`). Still icons load fastest; use still icons for most keys.
- Live gauges cover CPU, GPU, VRAM, RAM, disk, network, uptime, temperatures, power, fan speed and FPS. The panel shows the value in the gauge's color, amber and red at the thresholds.
- Microphone, speaker and media keys show the real Windows state (muted, live, playing) and flip on their own. Labels can show the current track and volume.
- Secondary text meets WCAG 4.5:1 contrast, checked by a native test.

### Brightness and reliability

- The panel dims after inactivity or when the PC locks. Quiet hours lower the brightness at night.
- A watchdog restarts the panel when the screen or the USB loop hangs. The host logs the restart and why, and shows a notice after a crash, hang or power dip.
- Firmware updates go over USB, or over Wi-Fi to a paired panel without a cable from the editor. The flash has two 8 MB app slots, and the bootloader returns to the previous firmware if a new one crashes or hangs before it confirms itself (at the first handshake with the host, or after 60 s).
- Over Wi-Fi, the panel prefers 5 GHz, lets you pick a network from a scan list (*Find networks*, `AD_WIFI_SCAN`), watches for a stalled ESP32-C5 after 30 s of silence, and keeps Wi-Fi buffers in PSRAM to preserve internal RAM headroom.
- The display, backlight, touch on all 28 keys, USB-C flashing, and 5 GHz Wi-Fi (−35 dBm, 620/620 frames at 60 fps under traffic) work on the board. [VERIFICATION.md](../VERIFICATION.md) says what is tested and what has not been tried or measured.
- The screen is drawn by one thread with turned stripes (`turned_draw.c`) and DMA2D stripe flushes at 60 fps; a page change draws the screen once, a picture that arrives late redraws only its key, and T3 thread rows draw in one pass per tile with reused fitted glyphs.

## In the editor

<p align="center">
  <img src="images/editor-main.png" alt="The Tessera editor: the keys of the panel, the settings of the selected key and the action list" width="900">
</p>

### Layout

| Area | What it holds |
|---|---|
| App bar | The **Profile**, **Page**, **Panel** and **More** menus, *Program settings* and *Keyboard shortcuts*. |
| Rail and deck | The panel's rail on the left and the keys in the middle, with a tab for each page. |
| Key settings | The selected key's settings. From 1280 px wide they sit in their own column beside the deck. |
| Action list | On the right, with the tabs Basics, Widgets, Ready-made and Apps. It folds into a narrow strip, and `/` opens it and searches. |
| Status bar | Stays while something blocks you and has the button that fixes it. |

Text is at least 14 px, dim text has more contrast, and Windows' high-contrast setting raises lines and text further. The editor opens at the size and place you left it.

### Menus

| Menu | Contents |
|---|---|
| Profile | New profile, a profile from a template, duplicate, *Profile settings …*, *Delete this profile*. |
| Page | New page, a page from a template (Meetings, Coding, Media, Browser, OBS, Farming Simulator), duplicate, *Page settings …*, *Delete this page*. |
| Panel | *Display …* (brightness, dimming, quiet hours, idle clock, clock format), *Panel firmware and updates …*, *Wi-Fi and devices …*, *Sidebar …*, *Key colors …*. |
| More | *Getting started*, *T3 Code …*, *Discord …*, *To-do …*, *Plugins …*, *Automatic actions …*, export, import, *Restore a backup …*, *Host log …*, *Save diagnostics*. |

Deleting a page or a profile asks no question. A toast offers Undo.

### Setting up keys

- A click on an action in the list makes a new key on the selected slot if it is empty, otherwise on the first free slot. Drop an action on a key to add a step to it. A toast says which key got it.
- A new key opens on the **Look** tab with the cursor in Title.
- The key settings have three tabs. **Look** holds the title, icon, colors, text position and an **Action** row with the field the key needs most. **Actions** holds the steps, the Pressed, Held and Double-press triggers and *Hold to confirm*. **Live** holds gauges and widgets. **Test**, **Copy**, **Paste**, **Clear** and **Move to slot** sit under the tabs.
- Drag a key to move or swap it, or onto a page tab to move it to that page. **Alt+arrow** moves the selected key to the next slot. Copy, paste, duplicate, undo and redo work, and a key can be pinned to all pages. Pasting over a key in use says "Replaced key N" with Undo.
- *Open folder (with Back key)* creates a subpage and its Back key. *Go to page (no Back key)* only jumps. Keys can also toggle between 2 and 8 states and run multi-step actions. A step's action type is a menu in the step title.
- A key set to *Hide text* may have an empty name.
- An unfinished key gets a yellow dot. The other keys keep saving, and the panel gets the unfinished key without the unfinished part.
- The sync line says whether the page is on the panel, offers *Show this page on the panel* and says "✓ On the panel" after a save. *Panel follows the page I edit* keeps the panel on the page you edit.

### Looks

- Background, label and outline colors per key, and default colors under **Panel → Key colors …**.
- An icon library that stays open while you try icons, an image cropper and optional online icon search (Iconify) next to the 1,895 offline icons.
- A widget key shows *Widget: Clock · Change …* and the same text as the panel.

### Actions

- Over 130 ready-made actions and 10 profile templates for Windows, windows and desktops, PowerToys, GitHub Desktop, VS Code, browsers, meetings (Teams, Zoom, Discord), media, Codex, Claude Code and ZCode.
- The ready-made keys include Shut down, Restart, Sleep and Sign out, which use *Hold to confirm*. Sleep calls `SetSuspendState` with hibernation turned off, so the PC sleeps even when hibernation is enabled (`rundll32 powrprof.dll,SetSuspendState` would hibernate). Private window is Ctrl+Shift+N for Chrome and Edge, and a separate key sends Ctrl+Shift+P for Firefox.
- Shuffle and repeat keys work with players that offer them in the Windows media controls. `$(pc:shuffle)`, `$(pc:repeat)` and the `media_shuffle` and `media_repeat` bindings follow the player.
- The Discord, Telegram and ntfy message keys read their address or token from the environment variables `DISCORD_WEBHOOK_URL`, `TELEGRAM_BOT_TOKEN` with `TELEGRAM_CHAT_ID`, and `NTFY_URL`, so nothing secret is saved in the profile. Set them in Windows and restart Tessera. Edit the message text in the key's HTTP step.
- More step types: *Copy to clipboard*, *Window* (minimize, maximize, restore, close, always on top, next monitor, bring a program to the front), *Toggle variable* and *Lock panel*.
- *Run script* runs a `.py`, `.pyw`, `.ps1`, `.bat`, `.cmd`, `.ahk` or `.js` file without a window. The editor has a file picker, an Edit button and a dry run check for it.
- *Plugin command* sends a command, with its arguments as JSON, to an installed plugin.
- Ready-made keys that show state: *Mic mute* and *Speaker mute* follow the PC and change their look, and *Pomodoro 25 min* counts down on the key.
- Counters and timers with labels (`$(counter:laps)`, `$(timer:tea)`), a countdown on the key, notifications and end actions. They are saved, and a running timer keeps counting while Tessera is closed.
- An HTTP action fails with the status code when the answer is 4xx or 5xx. It refuses a redirect from https to http, and a redirect to another host goes there without the step's headers.
- An *Open* step with an address does not fill in `%NAME%` from the PC's environment. Paths still do.

### Testing

- **Test** explains what a key would do and checks paths, hotkeys and web addresses. It runs nothing.
- *Run now on this PC* shows the page on the panel and presses the key there. It asks first when the key runs a command, sends a web request or types text.
- Nothing else runs in the editor. Keys run only when you press them on the panel.

### First run and problems

- *Getting started* is a live checklist: Host running, Panel connected, Firmware up to date, Put an action on a key, Press it on the panel. It ticks itself off, and closing it is remembered. **More → Getting started** opens it again.
- The first key press that reaches the PC says "It works" and lights up that key.
- New installs start with a small home page and the Status, Desktop, Audio and Tools folders.
- When no panel connects, the status bar names the cause (another program holds the USB port, firmware too old, not a Tessera panel, or no answer), shows the host's error and has a *Show the host log* button.
- A panel with older firmware gets a notice with *Update firmware …*. The LED and connection text open a *Panel status* window.
- *Panel firmware and updates …* offers *Update (keeps settings)* and *Full install (new or blank panel)*, with verified packages and an update check.

### Keyboard and accessibility

- The action tabs, key-settings tabs and page chips are one Tab stop each. Arrow keys, Home and End move along them.
- Dialogs return the focus to what opened them, and every control shows its focus.
- CI opens the editor in a real browser and checks the deck, two dialogs, the focus and axe accessibility rules.

## Actions and automation

- Smart profiles switch by the foreground program, process or window title and return to the earlier profile when the program loses focus. A *Lock profile* step keeps the current profile. Home has it as its held action: hold Home to lock, and hold it again to unlock.
- A local control API and the `deckctl` command line let hooks and scripts set variables, colors, button states and pages, for example a Claude Code status light. Each token is limited to 20 calls a second.
- Plugins get their own limited API tokens ([PLUGINS.md](PLUGINS.md)), and plugins for Home Assistant and OBS Studio are included. Adapters turn Claude Code hooks and Codex notifications into key states. The editor asks before a plugin first runs and lists what it may do.

## Sensors, safety and upkeep

- The sensors come from free sources. Windows performance counters work out of the box. The graphics driver adds GPU temperature, power and clock without administrator rights (AMD through ADL, NVIDIA through `nvidia-smi`), and the fan speed on AMD. [Libre Hardware Monitor](https://github.com/LibreHardwareMonitor/LibreHardwareMonitor) adds CPU temperature and power. `Tessera.cmd --sensors` starts it at every sign-in (one Windows prompt) and `--sensors-off` undoes it. On Linux the readings come from the kernel's sensors and `nvidia-smi`.
- Windows notifications (panel connected or gone, a T3 Code thread waiting for you, a timer that ends) can be switched off in Program settings or the tray menu.
- By default Tessera verifies the device identity, keeps the action queue bounded, runs long commands without blocking other keys and shows a review before an import, which marks a web request that sends `$(env:NAME)` as high risk. An export leaves out the calendar address, plugin passwords and web request credentials. Plugin secrets are stored encrypted for your Windows account, or in the system keyring on Linux.
- Tessera keeps rotating backups that you can restore. A broken `profiles.json` is never backed up, and the newest good backup is restored at start.
- From the tray app you can start Tessera with Windows and control the host. A host that dies starts again by itself.
- For upkeep there are `Tessera.cmd --setup`, `--uninstall` and `--diagnostics`. The host log is kept under 5 MB with three older logs.

Missing features are listed in the [roadmap](ROADMAP.md).
