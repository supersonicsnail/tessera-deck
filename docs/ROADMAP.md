# Roadmap

[Back to the README](../README.md)

Not built yet, in order of value. Anything shipped is in the [changelog](../CHANGELOG.md).

1. **Finish the board checks.** The board and the 10.1" screen run, with touch on all 28 keys and a locked 60 fps for swipes, taps and screen changes. Still to measure ([VERIFICATION.md](../VERIFICATION.md)): the time from a finger on the glass to the pressed look, touch accuracy at the edges, memory use over days, and a full redraw of the T3 list with six long rows inside one refresh.
2. **Counters and timers on the panel.** They live in the host on the PC today, so with the PC off they do not tick or change.
3. **Press and release actions**, for example push-to-talk. Today a long press runs a second action.
4. **More widgets.** There are nine (clock, date, processor, graphics card, memory, network, volume, T3 Code, next meeting). Weather on a key and smart lights are not built. Keys taller than one row are not built either.
5. **Import of Stream Deck and OpenDeck profiles**, and OpenAction/OpenDeck plugin compatibility. Neither is built, so neither is claimed.
6. **A signed Windows installer.** Releases are not signed, so SmartScreen warns; [Install](INSTALL.md) explains how to check a download.
7. **Wayland beyond KDE Plasma and GNOME.** Plasma works, and GNOME has a Shell extension for the window in front and window actions. On sway and Hyprland keys and typing work, but the window in front and window actions have no reader yet. [Tessera on Linux](LINUX.md#wayland) says where it goes.
8. **Wi-Fi on the board.** The encrypted Wi-Fi link through the ESP32-C5, pairing and the T3 bridge for a home server are built and tested on the virtual panel ([Wi-Fi link](WIFI.md)). They have not run on the board yet; a long soak test decides the SDIO speed.
