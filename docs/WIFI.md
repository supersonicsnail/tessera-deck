# Wi-Fi: the panel without a data cable

The encrypted link, pairing and T3 bridge are implemented and tested on the virtual panel
(`tests/sim`). The display and touch checks on the real board did not verify the ESP32-C5 radio.
Items marked *board* still need physical Wi-Fi checks, including the 24-hour SDIO soak.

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
- Band: whatever the router offers. The router is in the same room, so 5 GHz is expected.
- Cores: LVGL's task runs on core 0 with one drawing thread per core. The USB console sits above LVGL on core 0
  (key presses go out at once). The Wi-Fi link task and lwIP's TCP/IP task run on **core 1**, at the console's
  priority, so network work never waits behind a frame, and a long upload can't stall the UI task. The board's speed
  test (FQ_BENCH) checks this.

## Pairing (once per device, over USB)

The laptop's editor does this in **Panel → Wi-Fi and devices**:

1. The network name and password go to the panel: `AD_WIFI_SET {"ssid":"…","password":"…"}`.
2. The host makes a random 8-byte device id and a random 32-byte key, keeps them in its own settings (sealed by the
   system's secret store, like the T3 token), and sends `AD_LINK_PAIR {"id":"<16 hex>","name":"Laptop","role":"pc","key":"<64 hex>"}`.
3. The panel stores both in NVS. From then on the cable can go.

The Zima server is paired from the laptop: *Add device → Zima server* makes a second id and key, sends them to the
panel the same way (over USB or over the laptop's encrypted link), and shows a one-time setup string to paste into the
server container's settings. The key never travels in clear text over the network.

| Line (host → panel) | Answer | Who may send it |
|---|---|---|
| `AD_WIFI_SET {"ssid","password"}` | `AD_WIFI_SET OK` / `INVALID` / `STORAGE` | USB, or a `pc` device |
| `AD_WIFI_CLEAR` | `AD_WIFI_CLEAR OK` | USB, or a `pc` device |
| `AD_WIFI_STATUS` | `{"type":"wifi","state","reason","ssid","ip","rssi","cp"}` | anyone |
| `AD_LINK_PAIR {"id","name","role","key"}` | `AD_LINK_PAIR OK` / `FULL` / `INVALID` / `STORAGE` | USB, or a `pc` device |
| `AD_LINK_FORGET <id>` | `AD_LINK_FORGET OK` / `UNKNOWN` | USB, or a `pc` device |
| `AD_LINK_LIST` | `{"type":"devices","devices":[{"id","name","role","online"}]}` | anyone |

A line that a device isn't allowed to send is answered with `<COMMAND> DENIED`. Keys are never read back.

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
  - The crypto is Monocypher 4 (X25519, ChaCha20-Poly1305 per RFC 8439, SHA-512), vendored under
    `esp/components/tessera_link`. The firmware and the virtual panel share the same code. On the host it's the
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
  Wi-Fi only, reconnect, USB↔Wi-Fi switch, wrong key, role limits.
- **CI:** runs all of this on Linux, and the host side on Windows, with no board.

## To check on the board

1. The SDIO pins and GPIO54 match the schematic, and the C5 answers and reports its version.
2. Joining the router, the signal at the desk, and a key press under 30 ms median over Wi-Fi.
3. No dropped frames during an upload over Wi-Fi.
4. Windows firewall and mDNS on the laptop.
5. A 24-hour soak, then SDIO at 40 MHz.
