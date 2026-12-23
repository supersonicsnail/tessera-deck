# Roadmap

[Back to the README](../README.md)

Not built yet, in order of value. Anything shipped is in the [changelog](../CHANGELOG.md).

1. **Finish the board checks.** The board and the 10.1" screen run, with touch on all 28 keys, a locked 60 fps for swipes, taps and screen changes, and 5 GHz Wi-Fi verified (−35 dBm, 620/620 frames at 60 fps under traffic). Still to measure ([VERIFICATION.md](../VERIFICATION.md)): the time from a finger on the glass to the pressed look, touch accuracy at the edges, memory use over days, and live board timing for the optimized 6-row T3 list redraw.
2. **Counters and timers on the panel.** They live in the host on the PC today, so with the PC off they do not tick or change.
3. **Press and release actions**, for example push-to-talk. Today a long press runs a second action.
4. **More widgets.** There are nine (clock, date, processor, graphics card, memory, network, volume, T3 Code, next meeting). Weather on a key and smart lights are not built. Keys taller than one row are not built either.
5. **Import of Stream Deck and OpenDeck profiles**, and OpenAction/OpenDeck plugin compatibility. Neither is built, so neither is claimed.
6. **A signed Windows installer.** Releases are not signed, so SmartScreen warns; [Install](INSTALL.md) explains how to check a download.
7. **Wayland beyond KDE Plasma and GNOME.** Plasma works, and GNOME has a Shell extension for the window in front and window actions. On sway and Hyprland keys and typing work, but the window in front and window actions have no reader yet. [Tessera on Linux](LINUX.md#wayland) says where it goes.
8. **Finish Wi-Fi hardware verification.** 5 GHz Wi-Fi, pairing and 60 fps under traffic (620/620 frames, −35 dBm) are verified on the real Waveshare board ([Wi-Fi link](WIFI.md)). Still to test on hardware: a 24-hour SDIO soak (which decides whether to try 40 MHz), real-radio Wi-Fi OTA updates, the C5 watchdog reset path on the board, and Windows firewall/mDNS.
