# Serial protocol

[Back to the README](../README.md)

The host and the panel talk over UART0 of the ESP32-P4 at 921600 baud, through the board's CH343 USB-UART bridge. This page lists every line they exchange. The source is `esp/main/main.cpp` and `esp/main/deck_model.c` on the panel, `host/panel_serial.py` and `host/tesserad.py` on the host. The current protocol is version 6, which adds the Wi-Fi link ([Wi-Fi link](WIFI.md)): the same lines also travel inside an encrypted TCP session, and `get_info` reports the Wi-Fi state. Version 5 added the key grid ([Key grids](GRID.md)). The host speaks versions 5 and 6. [Releasing](RELEASING.md) lists what each version added.

## Framing

- Each message is one UTF-8 line ending in `\n`.
- The panel reads lines of up to 1,099 bytes and ignores a longer one without an answer. The host therefore sends a layout in chunks of 380 characters, an image in chunks of 160 bytes (512 to a panel with `"imgAck":1`) and a firmware image in chunks of 512 bytes (both hex-encoded).
- The host sends commands as `AD_…` text lines (the prefix is historical and stays for compatibility) or as one JSON object, `{"cmd":"get_info"}`.
- The panel answers every command except the ones marked *no answer* below. A layout, an image and a firmware update are answered at their `…_END` line. A firmware update, and an image begun with `ack`, are also answered every 2 KB of data.
- The panel sends its own events as JSON lines. The host ignores any line it does not know.
- Any complete line from the host counts as a sign of life. `AD_PING` has no other job.

## Host to panel

| Message | Answer | What it does |
|---|---|---|
| `{"cmd":"get_info"}` | `{"type":"info",…}` (table below) | The handshake. The host refuses another board or a protocol it does not support. |
| `AD_WIFI_SET {"ssid","password"}`, `AD_WIFI_CLEAR`, `AD_WIFI_STATUS` | `AD_WIFI_SET OK`/`INVALID`, `AD_WIFI_CLEAR OK`, `{"type":"wifi",…}` | Protocol 6: the Wi-Fi network the panel joins. Only over USB or from a paired `pc`. See [Wi-Fi link](WIFI.md). |
| `AD_LINK_PAIR {"id","name","role","key"}`, `AD_LINK_FORGET <id>`, `AD_LINK_LIST` | `AD_LINK_PAIR OK`/`FULL`/`STORAGE`/`INVALID`, `AD_LINK_FORGET OK`/`UNKNOWN`/`STORAGE`, `{"type":"devices",…}` | Protocol 6: the devices that may connect over Wi-Fi (at most 4). The list never holds keys. |
| `AD_PING` | none | Heartbeat every second. The rail shows *NO PC* after 3.5 s without any line from the host. |
| `AD_TIME YYYY-MM-DDTHH:MM:SS [12h\|24h [±minutes]]` | `AD_TIME OK` or `INVALID` | The PC's local time, sent every 10 minutes and when the clock format or the offset changes. The optional format sets 12- or 24-hour clocks. The offset is the PC's from UTC in minutes (`+330`): the panel then keeps real UTC in that zone, remembers it, and keeps its clock right over Wi-Fi with SNTP (see [Wi-Fi link](WIFI.md#presence)). Without it the time is kept as it came. |
| `AD_NIGHT HH:MM HH:MM <level>` or `AD_NIGHT off` | `AD_NIGHT OK` or `INVALID` | The night hours (from, to, level 1–100), sent on connect and when they change. The panel keeps them and uses them by itself for the away clock. |
| `AD_CFG_BEGIN`, `AD_CFG_DATA <chunk>`, `AD_CFG_END` | `AD_CFG_BEGIN OK`, none, then `AD_CFG_END OK <keys>`, `INVALID`, `TOO_BIG <layoutMax>` or (protocol 5) `GRID <cols>x<rows>` | Pushes the key layout (JSON, chunked). See [Layout](#layout). |
| `AD_GRID <cols>x<rows>` | `AD_GRID OK <cols>x<rows>` or `AD_GRID INVALID` | Switches to one of the panel's `grids` and keeps the choice (protocol 5). The keys on show are rearranged by the rules in [Key grids](GRID.md). The host takes the grid from the answer and pushes the page for the new grid. |
| `AD_IMG_BEGIN <id> <bytes> <crc32> [ack]`, `AD_IMG_DATA <offset> <hex>`, `AD_IMG_END` | `AD_IMG_END OK <id>`, `INVALID` or `FULL`; with `ack` also `AD_IMG_DATA OK <bytes received>` or `AD_IMG_DATA INVALID` | Uploads a key image. `FULL` means the image cache (16 MiB) cannot hold it. See [Image upload](#image-upload). |
| `AD_CONTEXT {"profile":"…","page":"…","canBack":true}` | `AD_CONTEXT OK` or `INVALID` | Profile, page and back state for the header. It may also carry `pageNo` and `pages` (the page's place among the pages a swipe moves between, from 1; left out inside a folder) and `profileNo` and `profiles`: the panel draws the page dots from them and asks for no step past either end. |
| `AD_FEEDBACK ok <id>` or `AD_FEEDBACK alert <id>` | `AD_FEEDBACK OK` or `INVALID` | Ends the pressed highlight with a green or red flash. |
| `AD_BRIGHTNESS <1-100>` | `AD_BRIGHTNESS OK <level>`, `FAILED <level>` or `INVALID` | Fades the backlight (~300 ms, gamma 2.2 curve) and stores the level on the panel. |
| `AD_ROTATION 90\|270` | `AD_ROTATION OK <deg>`, `FAILED <deg>` or `INVALID` | Switches the landscape display rotation live (90° or 270°, updating touch coordinates and redrawing both frame buffers) and stores it in NVS. Defaults to `CONFIG_TESSERA_DISPLAY_ROTATION`. |
| `AD_DISPLAY_DIM <0-100>` | `AD_DISPLAY_DIM OK <level>`, `FAILED <level>` or `INVALID` | Immediately dims the backlight (gamma 2.2 curve; `0` is instant off) without changing the stored level. |
| `AD_DISPLAY_WAKE` | `AD_DISPLAY_WAKE <esp error name> QUEUED` or `NO_REDRAW` | Restores the stored backlight. Redraws the screen only when the panel was dimmed (`QUEUED`). |
| `AD_PANEL_LOCK 1` or `AD_PANEL_LOCK 0` | `AD_PANEL_LOCK OK <1 or 0>` | Locks or unlocks the touch screen. See [Panel lock](#panel-lock). |
| `AD_SCREEN deck` or `AD_SCREEN ambient` | `{"type":"screen","queued":true}` | Shows the keys or the ambient clock (protocol 3). |
| `AD_AMBIENT <text>` | `AD_AMBIENT OK` | The line under the ambient clock, for example the weather (protocol 3). |
| `AD_NOTIFY <info\|ok\|warn\|error> <1-30> <text>` | `AD_NOTIFY OK` or `INVALID` | A short message in a banner over whatever screen is open, for that many seconds. A tap on the banner closes it, a new message replaces it, and one that arrives during the boot screen waits for it to end. The text is shortened to two lines. Sent only to a panel with `"notify":1`; without it the host shows a Windows notification. |
| `AD_T3 {"t3":[…]}` | `AD_T3 OK` or `INVALID` | The T3 screen: your T3 Code threads, up to `t3Max` (6) lanes. Sent only to a panel with `t3Max`. See [T3 screen](#t3-screen). |
| `AD_T3_DETAIL {…}` | `AD_T3_DETAIL OK` or `INVALID` | The thread the panel has open: its questions and an optional suggested next message from T3. |
| `AD_T3_TEXT {"id":"…","i":N,"n":N,"t":"…"}` | `AD_T3_TEXT OK` or `INVALID` | Piece `i` of `n` of the open thread's latest message. |
| `AD_T3_TILE {"id":"…","w":N,"h":N,"i":N,"n":N,"d":"…"}` | `AD_T3_TILE INVALID` on error (silent on OK) | Chunk of a base64-encoded RGB565 run-length picture (`3` bytes per run: count `1..255`, big-endian RGB565) for the open thread's rendered message (`w` in `256..1024`, `h` in `1..4800`, total base64 chars `n` ≤ `1,048,576`, chunk `d` ≤ `960` chars, multiples of `4`). Sent after `AD_T3_TEXT`; the panel keeps plain text if no tiles arrive or memory is short. |
| `AD_MIXER {"faders":[…]}` | `AD_MIXER OK` or `INVALID` | The mixer screen, up to `fadersMax` (7) faders: speaker, up to 5 programs and microphone (protocol 4). |
| `AD_STATS {"stats":[…]}` | `AD_STATS OK` or `INVALID` | The status screen, up to `statsMax` readings, 8 when the panel does not send it (protocol 4). |
| `AD_RAIL {"rail":[…]}` | `AD_RAIL OK` or `INVALID` | The rail's buttons, at most 7 (protocol 4). |
| `AD_TODO {"i":N,"n":N,"ack":N,"items":[…]}` | `AD_TODO OK` or `INVALID` | Piece `i` of `n` of the to-do list, up to `todoMax` (40) tasks. Sent only to a panel with `todoMax`. See [To-do screen](#to-do-screen). |
| `AD_DISCORD {"title":…,"users":[…]}` | `AD_DISCORD OK` or `INVALID` | The Discord voice screen, up to `discordMax` (6) users per page. Sent only to a panel with `discordMax`. |
| `AD_SPOTIFY_NOW {"t":…}`, `AD_SPOTIFY_LIST {"rows":[…]}` | the same word and `OK` or `INVALID` | The [Spotify screen](#spotify-screen): what plays, and up to `spotifyRows` (6) rows. Sent only to a panel with `spotifyRows`. |
| `AD_VIEW keys`, `t3`, `mixer`, `status`, `todo`, `discord`, `spotify` or `couch` | `AD_VIEW OK` or `INVALID` | Brings one screen forward (protocol 4; `todo` with `todoMax`, `discord` with `discordMax`, `spotify` with `spotifyRows`). |
| `AD_WIFI_SCAN`, `AD_WIFI_NETWORKS` | `AD_WIFI_SCAN OK`/`FAILED`, `{"type":"wifi_networks",…}` | Needs `"wifiScan":1`. Looks for Wi-Fi networks, and reads what was found (docs/WIFI.md). Not for a server device. |
| `AD_OTA_BEGIN <bytes> <sha256>`, `AD_OTA_DATA <offset> <hex>`, `AD_OTA_END`, `AD_OTA_ABORT` | see [Firmware update](#firmware-update) | Updates the firmware over USB, or over Wi-Fi from a paired computer. |
| `AD_PRESS <id>` | `AD_PRESS OK` or `UNKNOWN` | A synthetic key press. Only `tests/hardware_smoke.py` uses it. |
| `FQ_UI_STATUS` | `FQ_UI_STATUS {"screen":N,"labels":"…"}` | A debug dump of the visible text. The host never sends it. |
| `FQ_BENCH` | `FQ_BENCH {"budgetMs":16.7,"refreshHz":60.0,"turned":true,"screens":[…],"memory":{…}}` | A speed test, never sent by the host. `budgetMs` is one scan of the panel (`refreshHz`). For each screen: a whole redraw as shown (`frame`) and LVGL's drawing alone (`draw`), in ms, and the same with stripes drawn upright and turned by the PPA (`uprightFrame`, `uprightDraw`). `memory`: on the board, how long the PPA, DMA and CPU take to move one full frame. Takes a few seconds and ends on the keys screen. |

### Layout

`AD_CFG_END` takes one JSON object, `{"buttons":[…]}`, of up to one key per slot (28 on 7 × 4, 32 on 8 × 4) and `layoutMax` bytes: 16,384. A bigger layout is answered `TOO_BIG <layoutMax>`. The host sends the layout once more if the panel does not answer within 4 s.

On protocol 5 the object also names its grid, `{"grid":[7,4],"buttons":[…]}`. A layout without `grid` is 6 × 3. A layout for another grid than the panel's is answered `GRID <cols>x<rows>` with the panel's grid, and the host takes the grid from that answer and pushes the page again, placed for it.

Each key needs `id` (1 to cols × rows, no duplicates) and a non-empty `label`. The other fields are optional:

| Field | Meaning |
|---|---|
| `icon`, `color` | Icon name (`ok` when missing) and accent color as hex. |
| `bg`, `text_color`, `border` | Color overrides as hex. |
| `title` | `{"size":16\|20\|24\|28,"position":"top"\|"middle"\|"bottom"\|"hidden","bold":true}`. |
| `gauge` | `{"p":0-100,"t":"text","b":"badge icon"}`, a percentage on the key. |
| `hold`, `double` | `true` when the key has a long-press or double-press action. |
| `cf` | `1` for a confirm key. See [Confirm keys](#confirm-keys). |
| `span` | 1 to 3: a wide key covering that many slots to the right (protocol 4). The panel cuts it at the end of its row. |
| `live` | `true` on music, a timer or a widget. A panel that rearranges its saved layout for another grid keeps such a key at least 2 slots wide (protocol 5). |
| `sub`, `progress`, `ring` | A second line, a progress bar from 0 to 100, and `true` to draw the progress as a ring (protocol 4). The host fills these for music, timers and every widget, so a new widget needs no new firmware. |

An invalid key makes the whole layout `INVALID`. A valid layout is saved on the panel after a short delay, so the panel shows its keys without the PC. The panel keeps the previous layout as a backup (`/store/layout.json` and `layout.bak`). A saved layout for another grid than the panel's is rearranged by the rules in [Key grids](GRID.md) before the panel shows it. Firmware from before the A/B layout kept only 3,800 bytes.

#### Pages kept ahead

A panel whose `get_info` has `"ahead":1` keeps the pages a sideways swipe goes to, so the page follows the finger and lands without waiting for the host. The host then names every page it pushes, `{"grid":…,"buttons":[…],"page":"two"}` (the same name as `page` in `AD_CONTEXT`), and after each page change sends the pages either side the same way, opened with `AD_CFG_BEGIN -1` (the page before) or `AD_CFG_BEGIN +1` (the page after). Each also names the shown page it is beside, `"of":"two"`; the panel drops one beside a page it no longer shows (a swipe crossed it on the link). `{"none":true,"of":"two"}` says there is no page that way (the first or last page, a folder, or a page too large to send). A page kept ahead is answered `AD_CFG_END OK <keys>` and changes nothing on the glass.

When a swipe lands on a page kept ahead the panel shows it, takes its name and page number as its context, keeps the page it left as the one the other way, and sends the usual `{"type":"nav","do":"page","step":±1}`. Until the host pushes the new page or its `AD_CONTEXT` (it has caught up), and for at most 2 s, a push or `AD_CONTEXT` of the page it left is answered `OK` and dropped: it was sent before the host heard of the swipe. A named page other than the one shown, or `AD_CONTEXT` of another profile, drops the pages kept ahead until the host sends new ones; a swipe with none kept waits for the host as before.

### Screens

Each list is a JSON object with one array. Text fields are shortened to fit; ids are limited to 39 safe characters.

| Message | Array entries |
|---|---|
| `AD_T3` | `id` (a short handle of the thread), `n` (title), `p` (project), `s` (`w` waiting for you, `r` working, `d` done, `f` failed, `s` stopped, `i` idle), `x` (its latest line of work), `at` (`HH:MM`). Beside the array, `e` is a problem to show instead (for example *Sign in to T3 Code*) and `auth` is `1` when signing in in the editor fixes it. When `history` is `true`, the list is a page of settled threads rather than active lanes, with optional `prev` and `more` booleans for paging. |
| `AD_MIXER` | `id` (the host's audio target: `speaker`, `mic`, `app:NAME` or, for a device paired with KDE Connect, `remote:` and ten characters of the hash of its id), `name`, `level` (0-100), `muted`, `mic`, `color`. |
| `AD_STATS` | `name`, `value`, `unit`, `p` (0-100), `color`, `warn`. A missing `p` is 0 and a missing `warn` is false, so the host sends `warn` only when it is true. |
| `AD_RAIL` | `k` is `keys`, `t3`, `mixer`, `status`, `todo` (with `todoMax`), `discord` (with `discordMax`), `spotify` (with `spotifyRows`), `couch` (with `couch: 1`), `page` or `act` (an older host's `agents` means `t3`). A `page` entry also needs `p` (profile) and `g` (page) and may carry `i` (icon). An `act` entry (firmware 0.6.3) carries only `i`. |
| `AD_DISCORD` | `users` entries have `id` (Discord user snowflake, 1–20 digits), `name`, `level` (integer 0–200) and `speaking` (bool). Top-level fields: `title`, `ready`, `mute`, `deaf`, `selfSpeaking`, `page`, `pages` (≥ 1) and `channels` (up to 3 quick-join channel names). |

A color is a hex string. A wrong color, an unknown `k` or a missing name makes the whole message `INVALID`.

## Panel to host

| Message | When | What the host does |
|---|---|---|
| `{"type":"info","boardId":"tessera-p4-ws10","firmwareVersion":"…","bootId":N,"protocol":6,"cols":7,"rows":4,"grids":[[6,3],[7,4],[8,4]],"uptime":N,"heap":N,"psramFree":N,"w":1280,"h":800,"imgCache":16777216,"reset":"…","ota":1,"imgAck":1,"bin":16384,"quick":1,"notify":1,"statsMax":12,"layoutMax":16384,"imgSize":112,"imgHas":1,"imgBpp":3,"railMax":7,"couch":1,"fadersMax":7,"t3Max":6,"discordMax":6,"spotifyRows":6,"todoMax":40,"ahead":1,"wifi":{"state":"…","ssid":"…","ip":"…","rssi":N},"link":"usb","devices":N,"linkPort":5747,"wifiScan":1,"layoutSaved":N,"draws":N,"drawMaxMs":N}` | The answer to `get_info` | Accepts a board id from `BOARD_IDS` in `host/panel_serial.py` and a supported protocol. See [Handshake fields](#handshake-fields). |
| `{"type":"deck_event","id":N,"button":N,"label":"…","hold":true}` | A key was pressed. `hold` is present for a long press. `button` is the key's slot in the panel's grid. | Runs the key's actions. |
| `{"type":"wake"}` | A touch woke the dimmed panel. | Resets the idle timer. No key is pressed. |
| `{"type":"brightness","level":N}` | The brightness slider was released. | Stores the level (1 to 100). |
| `{"type":"screen","name":"deck","by":"touch"}` | A touch left the ambient screen (protocol 3). | Stops showing the ambient clock. |
| `{"type":"view","v":N}` | The rail opened a screen: 0 keys, 1 T3, 2 mixer, 3 status, 4 to-do, 5 Discord, 6 Spotify, 7 Couch. | Counts the tap as activity, reads the sound devices when the mixer opens, and pushes voice state when Discord opens. |
| `{"type":"couch","do":"move","x":4,"y":-2}` | Relative `move` or `drag` with signed deltas, `up` ends the drag, `left` or `right` clicks, `scroll` takes signed notches in `v`. | Only the connected PC with Couch enabled accepts these. Drag renews while held and expires after 750 ms of silence. |
| `{"type":"couch","do":"char","v":99,"mod":"ctrl"}` | `char` takes a printable ASCII code, `key` takes a named shortcut. Optional `mod` is empty, `ctrl`, `alt` or `shift`. | Windows sends the character or hotkey to the foreground app. |
| `{"type":"rail","i":N}` | Rail button N was touched. | Switches to the page shortcut or runs the steps of an `act` shortcut. |
| `{"type":"nav","do":"page"\|"profile"\|"back","step":1\|-1}` | A sideways swipe on the keys (two fingers for `profile`), or the header's Back button (`back`). | Moves one page or profile that way, never past the ends; `back` leaves the folder, or returns to where a rail shortcut came from. |
| `{"type":"t3","do":"open\|close\|answer\|reply\|stop\|settle\|snooze\|settled\|newer\|older\|restore","id":"…"}` | `open` may carry `w` (the panel's message pane width in pixels, so the host can render rich tiles). `answer` carries `a` (one option per question, a list for multi-select). `reply` carries `r: 0` for the displayed suggestion. `snooze` carries `for` (`1h`, `3h` or `morning`). `settled`, `newer` and `older` browse settled-thread history (`id` empty); `restore` unsettles a thread from the shown history page. | Opens or closes a thread, answers a question, sends the full suggestion, stops, settles, snoozes, browses settled history, or restores a settled thread. |
| `{"type":"todo","do":"done\|undo\|clear","id":"…","n":N}` | A task was ticked or unticked, or *Clear done* touched (no `id`). `n` numbers the panel's changes; the panel sends each again until a list acknowledges it. | Ticks the task in Google Tasks, or clears the done ones, in order, then acknowledges up to `n`. |
| `{"type":"discord","do":"mute\|deaf\|leave\|next\|join\|volume",…}` | A Discord voice control was touched. `join` carries `level` (channel index 0–2); `volume` carries `id` (user snowflake) and `level` (0–200). | Counts as activity and forwards the voice action to Discord desktop over local IPC. |
| `{"type":"spotify","do":"tab\|row\|play\|page\|back\|all\|search\|toggle\|next\|previous\|shuffle\|like\|volume",…}` | A Spotify control was touched. `i` is the tab (0–5), the row, the page step (±1) or the volume. `row` and `play` carry `rev`, the number of the list that was on show. `search` carries `q`. | Counts as activity. A row with an old `rev` is ignored. |
| `{"type":"fader","id":"…","level":0-100}` | A fader was dragged. | Sets that audio target's volume. |
| `{"type":"mute","id":"…"}` | A mute button was touched. | Toggles mute. |
| `{"type":"image","id":"im:…"}` | The panel needs an image it no longer has. | Sends the image again. |
| `{"type":"unlocked"}` | The lock badge was held for 2 s. | Marks the panel as unlocked. |

### Handshake fields

| Field | Meaning |
|---|---|
| `boardId`, `firmwareVersion`, `protocol` | Identify the panel. The protocol number is the panel's own. |
| `bootId`, `uptime` | A new `bootId` tells the host the panel restarted. `uptime` is in seconds. |
| `heap`, `psramFree` | Free internal and external memory in bytes. |
| `w`, `h`, `imgCache` | The screen size in pixels and the size of the image cache in bytes. 1280 × 800 and 16 MiB. |
| `rotation` | Current landscape rotation in degrees (`90` or `270`), persisted in NVS and changeable at runtime with `AD_ROTATION`. Missing on older firmware. |
| `reset` | Why the panel last started: `poweron`, `sw`, `panic`, `int_wdt`, `task_wdt`, `wdt`, `brownout`, `deepsleep`, `ext` or `unknown`. The host warns about `panic`, `int_wdt`, `task_wdt`, `wdt` and `brownout`. |
| `ota` | `1` when the panel accepts `AD_OTA_*`. Missing on older firmware. |
| `wifiScan` | `1` when the panel accepts `AD_WIFI_SCAN`. |
| `bin` | The most bytes one binary piece (`AD_IMG_BIN`, `AD_OTA_BIN`) may carry: 16384. The host uses binary pieces only over Wi-Fi. |
| `imgAck` | `1` when `AD_IMG_BEGIN` takes `ack` and the panel then acknowledges image data. Missing on older firmware: the host sends 160-byte lines and pauses 10 ms after every 4. |
| `layoutSaved` | Unix time of the saved offline layout, 0 when unknown. Missing on older firmware. |
| `quick` | `1` enables quick settings. The panel emits `{"type":"quick","do":"read"}` for both default device names, `output` or `input` to advance one default, or `reconnect` to reopen the link. The host sends `AD_OUTPUT <name>` and `AD_INPUT <name>` as single lines without acknowledgement. |
| `notify` | `1` when the panel shows `AD_NOTIFY` banners. Missing on older firmware. |
| `statsMax` | How many readings one `AD_STATS` list may hold (12). The panel refuses a longer list as a whole. Missing on older firmware, which shows 8; the host then sends at most 8. |
| `cols`, `rows`, `grids` | Protocol 5 only: the panel's key grid, and every grid `AD_GRID` can switch to, as `[[6,3],[7,4],[8,4]]`. A panel without them is 6 × 3. See [Key grids](GRID.md). |
| `ahead` | `1` when the panel keeps the pages either side of the shown one. See [Pages kept ahead](#pages-kept-ahead). Missing on older firmware. |
| `layoutMax` | The largest layout in bytes `AD_CFG` takes. Missing on older firmware, which takes 8,192. |
| `imgSize`, `imgBpp`, `imgHas` | The key image size in pixels (`160` for 6×3, `112` for 7×4, `104` for 8×4, `72` on older panels), decoded bytes per pixel (`3` for RGB565A8; `4` on older panels), and `1` when the panel supports `AD_IMG_HAS` lookup against RAM and LittleFS. |
| `railMax`, `fadersMax` | How many rail buttons (7) and mixer faders (7: speaker, up to 5 programs and microphone) the panel shows. |
| `t3Max` | How many threads the T3 screen shows (6). Only a panel that sends it gets `AD_T3`. |
| `todoMax` | How many tasks the to-do screen keeps (40). Only a panel that sends it gets `AD_TODO` and a `todo` rail button. |
| `discordMax` | How many users per page the Discord voice screen shows (6). Only a panel that sends it gets `AD_DISCORD` and a `discord` rail button. |
| `spotifyRows` | How many rows the Spotify screen shows (6). Only a panel that sends it gets `AD_SPOTIFY_NOW`, `AD_SPOTIFY_LIST` and a `spotify` rail button. |
| `wifi`, `link`, `devices`, `linkPort` | Protocol 6 only: `{"state","ssid","ip","rssi"}` (`off`, `connecting`, `connected` or `failed`; never the password), which link asked (`usb` or `wifi`), how many devices are paired, and the TCP port of the link (5747). See [Wi-Fi link](WIFI.md). |
| `draws`, `drawMaxMs` | Screen updates since the previous `get_info`, and how long the slowest took to draw and send to the panel, in ms. Reading them starts a new count. Missing on older firmware. |
| `screen` | `0` when no screen answered at start (ribbon out or loose): the panel runs without one, so the link, flash and updates still work, but the backlight commands answer `FAILED`. Missing when the screen is there, and on older firmware. |

A pressed key stays highlighted until the host answers with `AD_FEEDBACK`. Without a host it flashes red at once.

## To-do screen

The to-do screen shows the user's Google Tasks list *My Tasks* (`host/todo_service.py`, `host/google_tasks.py`). The host reads it every 30 seconds and sends it as `AD_TODO` pieces that each fit a panel line: `{"i":0,"n":2,"ack":7,"at":"14:32","items":[…]}`. An item is `id` (eight hex digits, the host's handle for the Google task), `t` (title, up to 100 characters), `d` (the day it is due as `yyyymmdd`; Google keeps no time), `s` (`1`: important, the title started with `!` or a star) and `x` (`1`: done). Beside the items, `e` is a problem to show (Google unreachable, not signed in) and `auth` is `1` when signing in in the editor fixes it. `{"i":0,"n":1,"keep":1,"ack":N,"e":…,"auth":1}` changes everything but the list: the host has none from Google, and the panel keeps showing its own.

The panel sorts the list itself (important, then by day due, then Google's order; done ones last) and saves it in `/store/todo.json`, so the screen works with the PC away. A tap ticks a task at once and becomes a change numbered `n` (`{"type":"todo",…}` above). The panel keeps its changes, saved with the list, until an `AD_TODO` carries an `ack` of at least their number; when a list arrives with a lower `ack`, the panel sends the rest again, one line at a time behind its other lines. The host applies them to Google in order and ignores a number it already took. The numbers start over with each connection: on a new link the host's `ack` is 0, and the panel sends everything it still holds.

## Spotify screen

The host (`host/spotify_service.py`) reads Spotify's Web API while the panel shows this screen and sends two lines when they change.

`AD_SPOTIFY_NOW`: `t` title, `a` artists, `d` device, `on` playing, `sh` shuffle, `lk` liked (`-1`: unknown), `vol` volume (`-1`: the device has none), `pos` and `len` in seconds, `ok` signed in, `e` a message for the bar. The panel runs the time on by itself between lines.

`AD_SPOTIFY_LIST`: `tab` (0 playlists, 1 albums, 2 liked, 3 recent, 4 search, 5 devices), `open` with `head` for the songs of one playlist or album, `page` of `pages`, `rev` (the list's number, 1–9999), `busy`, `q` (the search), `note` (words instead of rows) and `rows`. A row has `t` title, `s` second line, `r` right side, `p` when its end plays it, and `on` when it plays now.

## T3 screen

The T3 screen shows your [T3 Code](https://github.com/pingdotgg/t3code) threads. The host reads them over T3 Code's MCP endpoint (`/mcp`) with a token it gets once, when you sign in on the editor's T3 Code page: your browser opens T3 Code's approval page (OAuth with PKCE), and you paste the address it lands on into the editor. The token is sealed (Windows DPAPI) in `host/t3.local.json`, which never goes into a profile or an export. The host shows the working and waiting threads and those finished in the last three hours, waiting ones first; a thread's delegates are left out.

The host includes an eight-character key `k` in `AD_T3_DETAIL` for a question or suggestion. The panel echoes it on `answer` and suggested `reply` taps. Update firmware and host together. The host rejects missing or stale keys.

The panel can show one suggested next message from the `r` list in `AD_T3_DETAIL`. The host or bridge subscribes to the open thread through the [optional T3 app WebSocket](../docker/t3-bridge/README.md#optional-t3-prompt-suggestions). Without an app session the list stays empty.

## Image upload

With `imgHas: 1`, the host sends `AD_IMG_HAS <id>` before sending an unknown image. The panel replies `AD_IMG_HAS OK` if the image is in RAM or was restored from LittleFS, otherwise `AD_IMG_HAS MISS`. The host uploads only on a miss. The panel restores the saved layout's images at boot. Flash storage is best effort.

ADI1 carries up to four frames, each at most 160 × 160. The run format stays BGRA. With `imgBpp: 3`, cache accounting uses three decoded bytes per pixel (RGB565 followed by a separate alpha plane). Older panels use four.

`AD_IMG_BEGIN <id> <bytes> <crc32>` starts an upload of an ADI1 image of at most 512,031 bytes. `AD_IMG_DATA <offset> <hex>` lines follow in order, and `AD_IMG_END` stores the image and is the only line answered.

**Binary pieces (Wi-Fi).** Over the encrypted Wi-Fi link the host sends the data of an upload begun with `ack`, or of a firmware update, as raw bytes instead of hex: a line `AD_IMG_BIN <offset> <length>` (or `AD_OTA_BIN <offset> <length>`) followed at once by exactly `<length>` bytes, at most `bin` (16384). The panel takes those bytes before reading lines again and answers each piece as it answers data lines: `AD_IMG_DATA OK <bytes received>` or `AD_IMG_DATA INVALID`, `AD_OTA_DATA OK <bytes received>` or `AD_OTA_DATA FAIL <reason>`. A piece whose bytes stop for 2 seconds is given up and refused. A device that may not upload (a server) gets `AD_IMG_BIN DENIED` and its bytes are dropped, never read as lines. Over USB the hex lines stay: the binary pieces halve the bytes, which matters on Wi-Fi with its larger messages.

A panel with `"imgAck":1` also takes `AD_IMG_BEGIN <id> <bytes> <crc32> ack`. Data lines may then carry 512 bytes, and the panel answers `AD_IMG_DATA OK <bytes received>` every 2 KB and when all bytes are in, as for a firmware update. The host waits for each answer before it sends more, so it never fills the panel's 8 KB receive buffer. The first line the panel refuses (a wrong offset, too much data or a bad hex digit) is answered `AD_IMG_DATA INVALID`, the rest stay silent and `AD_IMG_END` answers `INVALID`. Without `ack` a data line carries at most 380 bytes and the panel answers nothing before `AD_IMG_END`. Any other fourth word is refused.

## Firmware update

The update writes the new image into the idle A/B slot (needs `"ota":1`). Every step is answered `<command> OK` or `<command> FAIL <reason>`.

1. `AD_OTA_BEGIN <bytes> <sha256>` opens the slot. Failures: `usage`, `no_slot`, `too_big`, `begin`, `hash`.
2. `AD_OTA_DATA <offset> <hex>` sends at most 512 bytes a line, in order. The panel answers `AD_OTA_DATA OK <bytes received>` every 2 KB and at the end. Failures: `not_started`, `usage`, `offset`, `data`, `too_long`, `write`. Any failure ends the update.
3. `AD_OTA_END` checks the whole image. It answers `OK` or fails with `incomplete`, `checksum`, `invalid_image` or `boot_slot`.
4. After `AD_OTA_END OK` the panel restarts into the new slot. It keeps that slot once the host completes a handshake, or after 60 s. Otherwise the bootloader goes back to the previous slot.

`AD_OTA_ABORT` cancels an update and answers `AD_OTA_ABORT OK`. The slots and the install options are in [Releasing](RELEASING.md).

## Panel lock

`AD_PANEL_LOCK 1` makes the panel ignore touches on keys and rail and shows a lock badge in the header. A 2 s hold on the badge unlocks it and sends `{"type":"unlocked"}`. A panel that restarts boots unlocked, so the host sends `AD_PANEL_LOCK 1` again after a reconnect when the lock was on.

## Confirm keys

A key with `"cf":1` sends its press only after the finger stays down for 600 ms. A ring fills meanwhile, so a brush does nothing. The editor sets this with *Hold to confirm* on the Actions tab.
