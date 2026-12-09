# Roadmap

[Back to the README](../README.md)

Not built yet, in order of value. Anything shipped is in the [changelog](../CHANGELOG.md).

1. **Bring up the board.** Nothing has run on the Waveshare ESP32-P4-WIFI6-DB with the 10.1" screen yet. [The board guide](WS10.md#check-on-the-hardware) lists what to check first, and [VERIFICATION.md](../VERIFICATION.md) what has no numbers yet: swipe back, the time from a finger on the glass to the pressed look, touch accuracy and memory use over days.
2. **Counters and timers on the panel.** They live in the host on the PC today, so with the PC off they do not tick or change.
3. **Press and release actions**, for example push-to-talk. Today a long press runs a second action.
4. **More widgets.** There are nine (clock, date, processor, graphics card, memory, network, volume, AI agents, next meeting). Weather on a key and smart lights are not built. Keys taller than one row are not built either.
5. **Import of Stream Deck and OpenDeck profiles**, and OpenAction/OpenDeck plugin compatibility. Neither is built, so neither is claimed.
6. **A signed Windows installer.** Releases are not signed, so SmartScreen warns; [Install](INSTALL.md) explains how to check a download.
7. **Wayland beyond KDE Plasma and GNOME.** Plasma works, and GNOME has a Shell extension for the window in front and window actions. On sway and Hyprland keys and typing work, but the window in front and window actions have no reader yet. [Tessera on Linux](LINUX.md#wayland) says where it goes.
8. **Wi-Fi.** The board's ESP32-C5 could give the panel Wi-Fi (over ESP-Hosted), for Home Assistant or a link to the PC beside USB. Nothing of that is built here; the original project's Home Assistant beta is written for its own board.
