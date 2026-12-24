# Wi-Fi: the panel without a data cable

The encrypted link, pairing and T3 bridge are implemented and tested on the virtual panel
(`tests/sim`). On the real Waveshare ESP32-P4-WIFI6-DB board, 5 GHz Wi-Fi connected at −35 dBm
and kept 620/620 frames at 60 fps under traffic. Pairing, key presses, updates over Wi-Fi, recovery of a hung C5 and
a 6¼-hour run were checked on the board on 24 December 2026 with a Linux computer in place of the laptop. A 24-hour
run, SDIO at 40 MHz for longer than a minute and Windows (firewall, finding the panel) are still to be checked.

## Goal

The panel is plugged into power only. The laptop's Tessera app talks to it over Wi-Fi, encrypted, with the same line
protocol it uses over USB today. A USB cable still works whenever one is plugged in, and it's how the panel is set up
the first time. A second paired device, the Zima server, runs the T3 bridge so the T3 screen works without the laptop.

## Hardware and stack (*board*)

- The ESP32-C5 is the Wi-Fi radio. It talks to the P4 over 4-bit SDIO with ESP-Hosted: CLK 18, CMD 19, D0–D3 14–17,
  C5 reset GPIO54 (Espressif's defaults, used by Waveshare's examples). SDIO runs at 20 MHz. 40 MHz is tried only
  after a 24-hour soak test passes.
- Components: `espressif/esp_hosted`, `espressif/esp_wifi_remote` and `espressif/mdns`.
- The C5 keeps the factory firmware (ESP-Hosted 2.12.9). The P4's 3.x host side supports it. Updating the C5 from
  the P4 (co-processor OTA) is added only if the link proves unreliable.
- Wi-Fi is **off** until credentials are stored. Without them the SDIO bus and the C5 reset pin are never touched,
  so a broken C5 can't stop the panel.
- Power save: none while a device is connected (modem sleep adds up to ~100 ms to a key press), maximum modem sleep
  while nobody is connected.
- Band: 5 GHz first. Before joining, the panel looks at every channel of both bands for the stored name and picks the
  access point itself: the strongest one, where a 5 GHz one wins unless it is more than 15 dB weaker. Left to itself the
  C5's factory firmware (2.12.9) took the 2.4 GHz one in 2 of 5 restarts, although 5 GHz was 6 dB stronger; now it is
  5 GHz in 8 of 8 (measured on the board, 23 December 2026). When a look finds nothing, for example a hidden name, the C5 looks
  for itself. A router with 2.4 GHz only still works. `AD_WIFI_STATUS` reports the channel, and the editor shows the band.
- Cores: LVGL's task runs on core 0 with one drawing thread per core. The USB console sits above LVGL on core 0
  (key presses go out at once). The Wi-Fi link task and lwIP's TCP/IP task run on **core 1**, at the console's
  priority, so network work never waits behind a frame, and a long upload can't stall the UI task. The board's speed
  test (FQ_BENCH) checks this.

- Memory (internal RAM is the scarce kind; with three pages of keys about 62 KB of it is free for DMA before Wi-Fi
  starts and 40 KB after, measured 23 December 2026). Nothing small lands there by itself (`heap_caps_malloc_extmem_enable(0)`:
  the keys' own few-byte allocations took 20 KB, and the driver ran out of packet buffers):
  - A received packet is copied out of its SDIO buffer at once (`LWIP_L2_TO_L3_COPY`), so unread data waits in PSRAM.
  - The TCP receive window is 17,280 bytes: one whole 16 KB upload piece. The host waits for the answer to each piece,
    so a larger window would never fill. The send buffer stays at 5,760 bytes: the panel sends short lines.
  - ESP-Hosted's packet pool (`SDIO_USE_MEMPOOL`) stays off. It takes 47 KB of internal RAM in one piece, and the
    driver aborts, which restarts the panel, when it cannot get it.

## When the Wi-Fi chip hangs

A C5 can stop passing data while everything still says "connected". `link/link_watchdog.c` decides, `wifi_service.c` acts:

1. Nothing from any paired device for **30 seconds**: the panel asks the router for its address (ARP, up to 3 s). A
   laptop that sleeps looks exactly like a dead link, and the router's answer tells them apart. With an answer nothing
   happens, and the panel asks again after another 30 quiet seconds.
2. No answer, a failed SDIO link or a chip that does not reply to a command: the hosted stack is taken down, the C5 is
   reset through GPIO54, and Wi-Fi starts again.
3. **Three resets within 10 minutes** without a working link in between: the panel restarts. It does not while a computer
   uses it over USB, nor when Wi-Fi never worked since it started (a restart would not help a broken chip). Then it
   leaves Wi-Fi alone for 10 minutes and tries again.

USB, the keys and the screen keep working during 1 and 2: all of it runs on the Wi-Fi task. A driver call that hangs for
a minute counts as step 3.

## Pairing (once per device, over USB)

The laptop's editor does this in **Panel → Wi-Fi and devices**:

1. The network name and password go to the panel: `AD_WIFI_SET {"ssid":"…","password":"…"}`.
2. The host makes a random 8-byte device id and a random 32-byte key, keeps them in its own settings (sealed by the
   system's secret store, like the T3 token), and sends `AD_LINK_PAIR {"id":"<16 hex>","name":"Laptop","role":"pc","key":"<64 hex>"}`.
3. The panel stores both in NVS. From then on the cable can go.

*Find networks* asks the panel what it can see (`AD_WIFI_SCAN`, then `AD_WIFI_NETWORKS` until its state is `done` or
`failed`): at most 20 names, strongest first. When no network is stored yet, this starts the C5 and stops it again.

The Zima server is paired from the laptop: *Add device → Zima server* makes a second id and key, sends them to the
panel the same way (over USB or over the laptop's encrypted link), and shows a one-time setup string to paste into the
server container's settings. The key never travels in clear text over the network.

| Line (host → panel) | Answer | Who may send it |
|---|---|---|
| `AD_WIFI_SET {"ssid","password"}` | `AD_WIFI_SET OK` / `INVALID` / `STORAGE` | USB, or a `pc` device |
| `AD_WIFI_CLEAR` | `AD_WIFI_CLEAR OK` | USB, or a `pc` device |
| `AD_WIFI_STATUS` | `{"type":"wifi","state","reason","ssid","ip","rssi","channel","cp"}` | anyone |
| `AD_WIFI_SCAN` | `AD_WIFI_SCAN OK` / `FAILED`, at once. Looking takes about 5 s | USB, or a `pc` device |
| `AD_WIFI_NETWORKS` | `{"type":"wifi_networks","state","networks":[{"ssid","rssi","locked","ghz5"}]}` | USB, or a `pc` device |
| `AD_LINK_PAIR {"id","name","role","key"}` | `AD_LINK_PAIR OK` / `FULL` / `INVALID` / `STORAGE` | USB, or a `pc` device |
| `AD_LINK_FORGET <id>` | `AD_LINK_FORGET OK` / `UNKNOWN` / `STORAGE` (still paired) | USB, or a `pc` device |
| `AD_LINK_LIST` | `{"type":"devices","devices":[{"id","name","role","online"}]}` | anyone |

A line that a device isn't allowed to send is answered with `<COMMAND> DENIED` and changes nothing. A layout, image or firmware upload belongs to the connection that began it: other connections cannot continue it, and it is dropped when that connection ends. An authorized connection can still start a replacement upload or abort a firmware update. Keys are never read back.

Up to **4 devices**. Roles:

| Role | Who | Can |
|---|---|---|
| `pc` | the laptop | everything it can do over USB |
| `server` | the Zima server | the T3 screen (`AD_T3*`), notifications, `get_info`, `AD_PING`. No layouts, firmware, Wi-Fi or pairing |

## Sessions

- The panel listens on **TCP port 5747** and announces `_tessera._tcp` over mDNS, with its host name `tessera.local`.
  The TXT record holds the board id and protocol, nothing secret.
- A connection starts with a cleartext hello, then a Noise handshake:

  ```
  client → panel   "TSL1" | device id (8 bytes) | u16 length | Noise message 1   (-> psk, e)
  panel → client   u16 length | Noise message 2                                  (<- e, ee)
  ```

  - Pattern: **`Noise_NNpsk0_25519_ChaChaPoly_SHA512`**, with the prologue `"tessera-link 1"` followed by the device id.
  - The crypto is Monocypher 4 (X25519, ChaCha20-Poly1305 per RFC 8439, SHA-512), vendored in
    `esp/main/link`. The firmware and the virtual panel share the same code. On the host it's the
    `cryptography` package.
  - An unknown id, or a handshake that doesn't verify, closes the connection with no answer.
- After the handshake, every message is `u16 length | ciphertext` (Noise transport messages, 64-bit nonce counters,
  at most 4096 bytes of plain text each). Inside them runs exactly the USB line protocol, byte for byte. Lines may be
  split across messages.
- `TCP_NODELAY` is set on both sides. A key press is one small message, sent at once.
- A device that sends nothing for **6 seconds** is gone. The host already sends `AD_PING` every second. The panel
  closes the connection, and the host reconnects. A connection from a device that is already connected replaces the
  old one.
- One connection per device, so at most four sessions at once. A fifth connection is closed.

## Which link carries what

The console reads lines from USB and from every Wi-Fi session. It switches source only between whole lines.

- **Answers** (`AD_… OK`, `get_info`, image acknowledgements, OTA replies) go back to the source of the line.
- **Key presses, wake, brightness and screen events** go to the *controlling* link: USB if a host spoke on USB in
  the last 6 seconds, otherwise the `pc` session that spoke last.
- **T3 screen touches** go to the link that last sent `AD_T3`, which is the T3 bridge (laptop or Zima).
- `get_info` reports `"link":"usb"` or `"link":"wifi"` (the controlling link), `"wifi":{state, ssid, ip, rssi}`,
  `"devices":<paired count>` and `"linkPort":5747`.

## The laptop side

- `host/panel_link.py`: `PanelLink`, a transport with the same methods as `PanelSerial` (`send_line`, `read_line`,
  `close`, …) over the Noise session. Everything above it (daemon, editor, CLI, terminal) works unchanged.
- Choosing a link: USB first, when a Tessera panel is plugged in. Otherwise Wi-Fi: the last address that worked, then
  `tessera.local` (a one-shot mDNS query, no extra dependency), then the address typed in the editor. Switching
  needs no restart: the session is new, and the panel keeps its pages.
- The device id and key live in `link.local.json` next to `profiles.json`. The key is sealed and never goes into
  `profiles.json`, so exporting a profile can't leak it.

- **Firmware updates** (*Panel → Panel firmware and updates…*) take the USB cable when it is in and the Wi-Fi link
  otherwise. They start only on a click. The host stops, the editor sends the image over its own encrypted session
  into the idle slot, waits up to 90 s for the panel to come back on the network, and checks which version runs. Its
  first answer makes the panel keep the new firmware. A firmware that crashes before that goes back by itself, as over USB.
  A full install needs the cable.
- **Windows Firewall:** the panel listens and the laptop connects, so nothing has to be opened on a normal PC. On one that
  blocks outgoing connections, `Tessera.cmd --wifi-firewall` allows TCP 5747 to the local network, on private networks only
  (`tools/allow_wifi_link.ps1`; `-Show` prints the rule, `--wifi-firewall-off` removes it).

## Presence

| Event | Panel |
|---|---|
| A `pc` device connects (or USB) | keys, saved brightness |
| PC locks or sleeps | the host dims the panel (as today over USB) |
| No line from a computer for 6 s | the away clock with "Laptop not connected", at 15 % (or the night level, if lower, inside the night hours the computer sent with `AD_NIGHT`) |
| Away for 10 minutes | dark: backlight 0. A touch lights the clock again for 30 s, then it goes dark again |

**The clock while away.** `AD_TIME` carries the computer's offset from UTC (`AD_TIME 2026-12-11T15:00:00 24h +330`).
With it the panel runs on real UTC in that zone and keeps the offset in NVS. Once it is on Wi-Fi it also asks
`pool.ntp.org` (SNTP), so the away clock stays right without a computer. A daylight-saving change reaches the panel
with the next `AD_TIME` after the computer's own clock changes.

**Cable plugged in while on Wi-Fi.** The host lists the USB ports every 2 seconds while it is on Wi-Fi. When a
panel's USB port appears, it lets go of the Wi-Fi link and connects again, USB first. A port that was already there
when it chose Wi-Fi, or that failed before, doesn't move it.

This applies only to a panel paired with at least one `pc` device. A panel used only over USB keeps showing its keys
with *NO PC*, as before. The T3 bridge on a server doesn't count as a computer here. The firmware side is
`presence_tick` in `esp/main/main.cpp`.

## The Zima server

`docker/t3-bridge/` holds the image: the host's T3 bridge (`t3_link`, `t3_service`) and `PanelLink`, without
the tray, editor or key actions. CI builds it for amd64 and arm64 and publishes `ghcr.io/supersonicsnail/tessera-t3-bridge`
when `main` changes. Its settings (panel address, device id and key, T3 address and token) come from a mounted folder
at run time. None of it is ever in the image. How to set it up: [docker/t3-bridge/README.md](../docker/t3-bridge/README.md).

## Tests

- **Unit tests:** the Noise handshake and framing in Python and in C (`tests/sim`), against each other and against
  RFC 8439's ChaCha20-Poly1305 test vector. Plus pairing storage, routing rules and the 6-second timeout.
- **Virtual panel:** the real firmware with a stand-in Wi-Fi that's "connected" once credentials are set, listening
  on a local port. The host connects over TCP exactly as it would to the board: pairing over the pty (USB), then
  Wi-Fi only, reconnect, USB↔Wi-Fi switch, wrong key, role limits, looking for networks, the link watchdog
  and a firmware update from the editor. The C5 driver calls themselves (`wifi_service.c`) only run on the board.
- **CI:** runs all of this on Linux, and the host side on Windows, with no board.

## To check on the board

- **Done:** ESP32-C5 SDIO link, joining 5 GHz Wi-Fi (−35 dBm), and 60 fps display stability under traffic (620/620 frames on time).
- **Done on 23-24 December 2026**, from a Linux computer on the same network, 5 GHz, about −32 dBm:

  | What | Result |
  |---|---|
  | Key press, asked for by the computer and back | median 6 ms, 95 % within 11 ms, longest 60 ms (300 presses, 50 ms apart) |
  | One session for 6¼ hours, a new connection every half hour | 11,283 key presses, none lost; no restart, no lost link, free memory unchanged. A few presses took 0.2-0.9 s |
  | The real host program | connected in 1.3 s, and again 1.4 s after each of two cuts; 42 of 42 presses arrived |
  | Update over Wi-Fi | 83-88 s for 5.6 MB. Cut off at 5, 40 and 80 %, a damaged image and a restart at 30 %: the old firmware stays. An image that crashes at start: the panel goes back by itself |
  | C5 held in reset for good while connected | noticed at once, back on Wi-Fi after 13 s, keys over USB working all the time (the driver's reset lets the C5 go) |
  | *Find networks* while connected | 12 names in 5 s, the link stays |
  | `tessera.local` | found 5 of 5 times, 0.2-0.4 s |
- **Still open:**
  1. Windows firewall (`--wifi-firewall`) and mDNS (`tessera.local`) on a real Windows laptop.
  2. A 24-hour SDIO soak, then SDIO at 40 MHz.
  3. The watchdog's other way in: a C5 that stays silent while the SDIO link still answers.
  4. A wrong password, a hidden network and a router with 2.4 GHz only.

## Room for pictures (measured, nothing built)

For a second screen: JPEG pictures sent to an experimental firmware and decoded by the P4's own decoder, not shown.
The Wi-Fi settings as they are carry 24-27 Mbit/s. A simple app window (whole screen, 89 KB) arrived and was decoded in 36 ms,
a quarter of the screen (33 KB) in 14 ms and at a steady 30 fps, a full page of small text (496 KB) in 153 ms. Decoding a
whole screen takes 9-11 ms.

With a 34,560-byte window, SACK, no limit on out-of-order packets and SDIO at 40 MHz it was 34-39 Mbit/s and the page of text 110 ms.
A 64,800-byte window with the limit of 4 out-of-order packets stalled for seconds. Streaming while the panel's own
screens moved made some pictures 0.2-0.5 s late and some frames late too, so the two need to be scheduled together.
