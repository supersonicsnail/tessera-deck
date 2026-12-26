# Using Tessera

[Back to the README](../README.md)

This guide covers daily use of the editor and the panel. [Install](INSTALL.md) covers setup and flashing.

## The editor at a glance

The editor is laid out like the panel.

| Area | What it does |
|---|---|
| Rail (left) | Switches between **Keys** and the T3 Code, to-do, Discord, mixer and status screens. The **+** at its foot opens *Sidebar …*. |
| Action list (right) | Four tabs: **Basics**, **Widgets**, **Ready-made** (Windows, browser, meetings, media) and **Apps** (your installed programs and app packs). The search looks in all of them. A button folds the list into a narrow strip; `/` opens it again. |
| Deck (middle) | The **Profile** selector, the **Profile**, **Page**, **Panel** and **More** menus, the keys, and the page tabs with **＋** for a new page. |
| Key settings | A click on a key opens its settings: beside the deck from 1280 px wide, below it on a narrower window. |
| Status bar (bottom) | Appears only when something blocks you, names the cause and has the fix button. |

Key settings have three tabs, with **Test**, **Copy**, **Paste**, **Clear** and **Move to slot** underneath:

| Tab | What it holds |
|---|---|
| **Look** | Title, icon, icon color, text size and position, the key's size (Normal, Wide, Extra wide) and the **Action** row with the field a key needs most |
| **Actions** | *Key type* (Normal key or Toggle key), the steps for **Pressed**, **Held** and **Double-press**, **＋ Step …** and *Hold to confirm* |
| **Live** | *Live gauge* and *Follow PC state* |

To change keys on the workbench, choose **Open the workbench** in the tray menu. Click a part in the tray and it goes straight on the panel. Click a key to turn it over and change it; **Move…** and a click on another place moves it, and so does dragging. The editor and the workbench change the same keys. Both can be open: changes to different keys are kept, and when both changed the same key the workbench shows the other one's and says so. **Try it** runs a key at once. In a browser tab it cannot run keys that type, click or press shortcuts, because they would work on the workbench itself; press those on the panel. The same goes everywhere for keys that press or change another key, keys that do something else each time you press them, timers that type when they end, and keys that take very long.

Nothing runs in the editor: keys run only when you press them on the panel, or when you choose **Test** on a key and then *Run now on this PC*.

| Menu | What it holds |
|---|---|
| **Profile** | New profile, *Profile from a template …*, Duplicate, *Profile settings …*, *Delete this profile* |
| **Page** | New page, *Page from a template …*, Duplicate, *Page settings …*, *Delete this page* |
| **Panel** | *Display …*, *Panel firmware and updates …*, *Wi-Fi and devices …*, *Sidebar …*, *Key colors …* |
| **More** | *Getting started*, *T3 Code …*, *Discord …*, *To-do …*, *Plugins …*, *Automatic actions …*, *Export to a file*, *Import from a file …*, *Restore a backup …*, *Host log …*, *Save diagnostics* |

**Program settings** in the top bar holds only what the PC does: starting the host at sign-in, Windows notifications, switching profiles by program, and the calendar for the Next meeting widget.

A profile holds pages. A page holds as many keys as the panel's grid has: 28 on 7 × 4, 18 on 6 × 3, 32 on 8 × 4. The default profile pins **Home** in the last slot of its 6 × 3 layout, which is row 3, column 6 on 7 × 4. Changes save by themselves as you make them; the line under the deck says when the panel has them. Undo (Ctrl+Z) takes back the last change, including a deleted page or profile.

## Tasks

### Add an app

1. Open the **Apps** tab in the action list, then *Installed programs …*.
2. Drag a program onto a key. A click puts it on the selected key.
3. Or choose *Choose program file …* to pick an `.exe` by hand.

Tessera fetches the program's icon. The key gets an *Open program / file* step. To bring a running program to the front instead of starting another copy, tick *Focus open window* in that step.

### Add a hotkey

1. Click **Hotkey** in the action list. A new key appears on the selected empty slot or the first free one, and the toast says which.
2. On the **Look** tab, type the name in *Title*.
3. In the **Action** row, press **⌨ Record**, then press the combination. **Esc** cancels.

A media key works the same way.

### Add a folder

1. Click **Open folder (with Back key)** in the action list.
2. *Create a subpage* opens with the key's name filled in. Press *Save*.
3. The editor opens the new page. Back is on slot 17.

**Go to page (no Back key)** switches to a page without adding Back.

### Add a widget

A widget is a wide key that shows something live. Open the **Widgets** tab and drag one onto a key with free slots to its right (two or three, depending on the widget).

| Widget | Shows |
|---|---|
| Clock | The time, the weekday and date, and how far the day is |
| Date | The date, the weekday and the week number |
| Processor, Graphics card | Load with a bar, temperature, clock speed or frames per second |
| Memory | How much memory is in use |
| Network | Download and upload speed |
| Volume | Speaker level, muted or not, and the microphone |
| T3 Code | How many T3 Code threads work and wait for you |
| Next meeting | Its name, and when it starts or *Now · until 10:30* |
| Music (under *Shows*) | The track, the artist and how far it is |
| Timer (under *Shows*) | The time left of a named timer, as a ring |

To change a widget, open the key's **Look** tab and press *Widget: … · Change …*. To make an ordinary key wide, choose **Wide** or **Extra wide** under *Size* and pick a widget under *Shows*. The slots to its right must be free, and a wide key cannot run past the end of the row.

A widget does nothing when pressed until you give it steps on the **Actions** tab.

**Next meeting** needs your calendar's secret iCal address in **Program settings** (*Calendar for the Next meeting widget*). Google Calendar: the calendar's settings, *Secret address in iCal format*. Outlook: *Settings → Calendar → Shared calendars → Publish a calendar*, the ICS link. iCloud: share the calendar publicly. Tessera reads it every five minutes, follows repeating, cancelled and moved meetings, and leaves the address out of exports. Times in UTC are converted to the PC's time; times with a time zone name are read as the PC's local time.

### Make a macro with several steps

A key runs its steps in order.

1. Select the key and open the **Actions** tab.
2. Pick **Pressed**, **Held** or **Double-press** for when the steps run. A held key runs after about 0.4 seconds.
3. Add steps with **＋ Step …**, or drop an action from the list on the key.
4. Drag a step to reorder it, or use its ↑ and ↓ buttons. A step's type is a menu in its title.
5. Put **Wait** steps between steps that need time.

*Hold to confirm* on the same tab makes the panel run the key only after a 0.6 s hold, with a ring that fills. It cannot be combined with Held or Double-press steps.

For a toggle, set *Key type* to **Toggle key**. Each press runs the current state's steps and shows the next state. *Edit state* picks the state to edit. On the **Live** tab, *Follow PC state* makes the key follow the microphone, the speakers, media playback or a timer instead of the presses.

### Move, copy and replace keys

| Do this | Result |
|---|---|
| Drag a key to a slot | Moves it; a key there changes places with it |
| Drag a key onto a page tab | Moves it to that page |
| Alt+arrow, or *Move to slot* | Moves it to the next slot |
| *Move to page …* in the key menu (Shift+F10) | Moves it to another page of the profile |
| Ctrl+C, Ctrl+V | Copies and pastes; pasting onto a used slot says "Replaced key N" with Undo |
| Ctrl+D | Duplicates the key to a free slot |
| Pin (Look tab) | Shows the key on every page |

A key with a yellow dot is unfinished. The other keys keep saving, and the panel gets the unfinished key without its unfinished part.

### Profiles that follow the app

A profile can switch in by itself when a program is in front.

1. Open **Profile → Profile settings …**.
2. Under *Add a running program*, choose the program. Or type rules in *Automatic profile switching rules*, separated by commas.
3. Tick *Use as default profile* for the profile to show when no rule matches.

Rules look like `chrome.exe`, `process:claude.exe` or `title:codex`. Turn the whole feature off with *Switch profile automatically by active program* in **Program settings**. The *Lock profile* action locks or unlocks automatic switching from a key. **Profile → Profile from a template …** gives you ready-made profiles for browsers, Windows and AI tools.

To keep the panel on the profile it shows, hold **Home** for about half a second. Home turns orange, and the panel stays on that profile while you switch programs. Hold Home again to unlock. A tap still goes home, and the lock ends when the host restarts. New installs have this on Home. In a setup made with 1.2.2 or earlier, select Home, open the **Actions** tab, pick **Held** and add a *Lock profile* step. Any other key can carry the step too.

### Discord

Tessera supports Discord in two ways:

1. **The Discord rail screen (local RPC voice controls):** configure your Discord application under **More → Discord …** (and enable **Discord** under **Panel → Sidebar …**). Once it is connected, pick up to three voice channels there from your own servers, give each a short name and press *Save*. The panel then shows a dedicated voice screen connected to Discord desktop over local IPC: mute, deafen, leave call, quick-join up to three voice channels, live speaking indicators, and Mixer-style per-user volume faders (0–200 %, up to 6 users per page with paging).
2. **Focus-following Discord key profile:** bring the Discord desktop app to the front to show its key page. New installs include the profile. To add it to an existing setup, choose **Profile → Profile from a template … → Discord**, add the profile and save. If another profile already matches `discord.exe`, remove that rule from the older profile.

On the key profile, **Mute** and **Deafen** send Ctrl+Shift+M and Ctrl+Shift+D to the active window. Keep Discord in front and check the call state there. The three pairs of **−** and **+** keys adjust levels in five-point steps.

- **Discord** changes only Discord playback in the system mixer. Join a call or play audio if no session appears.
- **Mic** changes the default microphone input level for all apps. Its mute indicator reflects the system microphone.
- **PC** changes the default speaker volume for all apps.

### The rail and the panel's screens

The rail on the left of the panel switches between your keys, your **T3 Code** threads, your **to-do** list, **Discord** voice controls, a sound **mixer** and the PC's **status**.

- To choose the screens and shortcuts, open **Panel → Sidebar …** (or **+** in the editor's sidebar). *Hide* the T3 Code, to-do, Discord, mixer and status screens you do not use, *Show* them again later, put them in order and add up to three shortcuts. The panel has room for seven places; the preview shows which are free. Press *Apply*.
- To hide one screen quickly, point at its button in the editor's sidebar and press the small **✕**. Its settings stay.
- A shortcut opens a page of any profile, or runs steps like a key without leaving the screen you are on (copy the steps from one of your keys and give it a name). It can use any icon from the library. After a page shortcut, a tap on Keys takes you back. Step shortcuts need panel firmware 0.6.3 or later.
- To set what a screen shows, click that screen in the editor's rail.

### Couch mode

In Workbench, type **show couch** or move the **Couch** tile onto the panel. In the classic editor, open **Panel → Sidebar**, show **Couch** and press **Apply**. If all seven places are taken, hide another screen first. Update both the Windows app and panel firmware to a version with Couch support.

Open **Couch** on the panel. Input goes directly to the active Windows window over the existing USB or paired Wi-Fi connection.

- Slide one finger to move the pointer. Tap briefly to click. Tap the speed setting to cycle through Slow, Normal and Fast.
- Swipe vertically in the **Scroll** strip. For a drag, point at the item, tap **Drag**, then slide one finger on the pad. Lift to drop. Tap **Drag** again to cancel before starting.
- Tap **Keyboard** for typing. **Shift**, **Ctrl** and **Alt** apply to the next key, one modifier at a time. **#+=** switches to symbols. Hold Backspace, Delete, arrows or volume buttons to repeat.
- **Alt+Tab** switches windows. **Desktop** toggles the desktop. **Play** toggles playback. The top row stays available when typing.

The panel ignores multi-finger strokes. A lost connection releases a drag. While a macro is typing, Couch input is discarded so it cannot redirect the macro. Some games and elevated apps may ignore simulated Windows input.

### Fixed keys and quick settings

On the 7 × 4 grid, swipe left or right over the top three rows. The bottom seven slots stay in place across the profile.
The editor marks those slots in blue. Move a key up to make it local to a page. If old pages have different keys in
the same bottom slot, the editor marks the conflict in amber and keeps both until you move one.
The companion remembers your profile, page and folder path. The panel remembers its screen and position after a short pause.

Swipe down from the top edge to open **Quick settings**. Adjust brightness, cycle the PC's active outputs and microphones
with **Next**, or choose **Reconnect** to restart a responsive companion link. A disconnected companion retries automatically.
**Game mode** silences panel banners until you turn it off. The clock badge counts unseen notifications, and the T3 badge
counts completed or failed threads. Opening the list clears the counts. The panel keeps the latest 16 events until restart.
Tap a T3 event to return to the thread while it is still available.

### The mixer

Click **Mixer** in the editor's rail. *Programs* takes up to five names that end in `.exe`, for example `spotify.exe, chrome.exe`. Leave it empty to use the programs that play sound. *Microphone* adds a microphone fader. The faders show the PC's levels right now. *Remote devices* adds the volume of a device paired with KDE Connect, such as a phone or a second laptop, as one more fader (see [Remote devices](#remote-devices-kde-connect)). Choose *The first one that is connected*, *Every connected device* or one device by name. The panel shows seven faders, so the programs make room: the speaker, the remote devices and the microphone stay. With more connected devices than places (seven minus the speaker and the microphone), the devices that come last are left out.

The **Status** screen has a *Show* box for each reading: CPU load, CPU temperature, RAM, disk, GPU load, GPU temperature, video memory and download speed, and also upload speed, uptime, CPU clock, CPU power, GPU power, GPU clock, GPU fan, FPS, the busiest CPU core, CPU voltage, GPU voltage and GPU hot spot. Voltages are in millivolts, and a CPU that reports no core voltage shows `--`. The panel shows twelve, or eight on older firmware, so with that many ticked you untick one to choose another.

### Remote devices (KDE Connect)

A device paired with [KDE Connect](https://kdeconnect.kde.org) (a phone, a second laptop) can show its volume as a fader on the
mixer and be controlled from keys. The host talks to KDE Connect itself, so there is nothing to install besides KDE Connect.

- **What you need:** KDE Connect running on this PC (from the Microsoft Store or kdeconnect.kde.org), the device paired and connected, and the
  multimedia control plugin on (on the phone: *Multimedia control*; in KDE Connect on this PC: *Multimedia control receiver*).
  A device that does not offer it is not listed.
- **The mixer:** open **Mixer** in the editor and choose *Remote devices*: *Not used* (the default), *The first one that is
  connected*, *Every connected device* or one device by name. The fader moves the volume of the player the device has selected in
  KDE Connect. A device has no mute, so the round button on its fader sets the volume to 0 and, the second time, back to
  what it was. The panel shows five faders: the programs make room for the remote devices.
- **Keys:** the action *Remote media* (in the editor's action list under *Other devices*; play/pause, play, pause, next, previous, stop) with a device choice (the first connected one, or one device by name), and the
  ready-made keys (listed under *Media* and under *Other devices*) *Remote play / pause (shows state)* (the icon follows the device: *Play* while it is paused, *Pause* while it plays),
  *Remote next track*, *Remote previous track*, *Remote volume +* and *Remote volume -* (the volume keys move the device's volume by 5 percent; the *Step* of the action changes that). Any key can follow the device with the *Remote device playing* state (`"bind": "remote_playing"`). `$(remote:track)` and
  `$(remote:artist)` are the title and artist of the first connected device. A wide key can show that device's music with its progress
  (*Shows → The music of a paired device*; a key with a Remote media action gets it when you make it wide), as *The music that
  plays* does for this PC.
- **When it is asked:** KDE Connect is asked every second only while the mixer shows a remote fader or a key uses the device
  (`$(remote:…)`, *Remote device playing*, *The music of a paired device*); otherwise the host looks at most every few seconds, and
  only every minute while KDE Connect is not running.
- **Limits:** the volume is that of the device's current player, as KDE Connect reports it, and a player another app has taken over
  can show an old value for a moment. A phone sets its volume in steps (about fifteen), so the fader can settle a few percent away
  from where it was put. On Windows, Tessera joins the D-Bus that KDE Connect starts for itself; it does not start KDE Connect,
  so a device appears a few seconds after KDE Connect starts, or up to a minute when Tessera had just found KDE Connect not running.

### The T3 Code screen

The T3 Code screen shows your [T3 Code](https://github.com/pingdotgg/t3code) threads: the ones that work or wait for you, and the ones that finished in the last three hours, waiting ones first. A thread that starts waiting lights a dot on the T3 button of the rail and gives a Windows notification; the panel never jumps to it.

Touch a thread to open it. Its latest message scrolls under your finger—rendered as rich message tiles when the host or Zima bridge supplies them, with plain text as fallback. Answer a question using its options (*Next* and *Send answer* for several answers; each tap is bound to the displayed request so a late update cannot answer the wrong prompt), send a live suggested prompt when the T3 app session provides one, or stop the thread. On the list, settle a thread or snooze it for one hour, three hours or until 9 am tomorrow (snoozes persist across restarts), or browse settled-thread history and restore a settled thread. A locked panel shows the threads but ignores the buttons.

To connect Tessera to T3 Code, once:

1. In the editor, open **More → T3 Code …** (or the T3 Code button on the rail).
2. Enter the address T3 Code runs at, for example `http://zima:3773`, and press *Save*.
3. Press *Sign in …*. Your browser opens T3 Code's approval page. Approve Tessera there.
4. The browser then shows a Tessera page with an address that starts with `http://127.0.0.1`. Copy it, paste it into the editor and press *Finish*.

The editor then lists the threads the panel shows. The sign-in is stored sealed for your Windows account in `host/t3.local.json`, never in a profile or an export. *Sign out* removes it; another address signs you out too. When T3 Code no longer accepts the sign-in, the panel and the editor say so: sign in again.

### The to-do screen

The to-do screen shows your [Google Tasks](https://tasks.google.com) list *My Tasks*. Tap a task to tick it off: it is crossed out, moves to the foot of the list a moment later, and is ticked in Google Tasks too. Tap it again to untick it. *Clear done* removes the ticked tasks, as Clear does in Google's app. A tick you make in Google's app shows on the panel within half a minute.

- **Important tasks** come first. Google's API does not show the star from Google's app, so start a task's name with `!` or `⭐` (or `★`) to mark it; the panel shows a star instead.
- **Due days** come next, the earliest first: *Today* in amber, *Yesterday* and older ones in red, then *Tomorrow*, the weekday for the coming week, or the date. Google Tasks keeps the day a task is due, not the time.
- **Eight tasks** fit on the screen. With more, the arrows at the top (or a swipe up or down) turn the page. The panel shows up to 40.
- **The panel keeps the list.** With the PC off or Tessera not running, the panel still shows its last list and takes your ticks. The header says how many wait for the PC; they reach Google when the PC is back. They also survive a restart of the panel.

To connect Tessera to Google Tasks, once. Google lets an app like Tessera in only with a client of its own, so you make one in Google Cloud (free, about ten minutes):

1. Open [console.cloud.google.com](https://console.cloud.google.com), sign in with the Google account that has your tasks, and create a project, for example *Tessera*.
2. Open **APIs & Services → Library**, search for **Google Tasks API** and press *Enable*.
3. Open **APIs & Services → OAuth consent screen** (on newer consoles *Google Auth Platform*). Choose **External**, give it a name such as *Tessera* and your e-mail address, and save. Under **Audience**, press **Publish app** so it is *In production*. An app left in *Testing* signs you out every seven days. You don't need Google's verification for your own account; the sign-in only warns that Google has not checked the app, and you continue past it.
4. Open **APIs & Services → Credentials → Create credentials → OAuth client ID**, choose **Desktop app**, and press *Create*. Keep the window with the *Client ID* and *Client secret* open.
5. In the editor, open **More → To-do …**. Paste the client ID and the client secret and press *Save*.
6. Press *Sign in with Google …*. Your browser opens Google's sign-in: choose your account, continue past the warning (*Advanced → Go to Tessera*), and allow Tessera to see and edit your tasks. The browser then says *Signed in to Google Tasks*; close that tab.

The editor then lists what the panel shows, and adds the To-do button to the panel's rail if there is room (otherwise turn it on under **Panel → Sidebar …**). The client secret and the sign-in are stored sealed for your Windows account in `host/todo.local.json`, never in a profile or an export. *Sign out* removes the sign-in and withdraws it at Google too. When Google no longer accepts it, the panel and the editor say so: sign in again.

### The Spotify screen

The Spotify screen shows your playlists, saved albums, *Liked Songs* and what you played last, searches Spotify, and picks the device that plays. It works from the PC or a phone nearby, without leaving your game.

- **Tap a playlist or album** to see its songs, then a song to play from there. The **▶** at the right end of its row plays it at once.
- **Search** has its letters on the left, so one hand reaches them all. Results come when you pause typing.
- **Devices** lists where Spotify runs now. Tap one to move the music there. When nothing plays yet, Tessera uses a device that is ready.
- Swipe up or down to turn a page, and right to go back. The bar at the bottom has shuffle, previous, play, next, like and the volume.
- Spotify is asked only while this screen shows.

To connect it, once. You need **Spotify Premium**. Spotify lets a personal app in only with a Client ID of its own, so you make one (free, about five minutes):

1. Open [developer.spotify.com/dashboard](https://developer.spotify.com/dashboard), sign in and press *Create app*. Any name will do.
2. As **Redirect URI** enter exactly `http://127.0.0.1:8000/spotify-callback`, and tick **Web API**. Save.
3. Open the app's settings and copy the **Client ID**. The client secret is not needed.
4. In the editor, open **More → Spotify …**, paste the Client ID and press *Save*.
5. Press *Sign in with Spotify …* and allow Tessera in the browser that opens.

Spotify ends every sign-in after six months; the panel then asks you to sign in again. The sign-in is stored sealed in `host/spotify.local.json`, never in a profile or an export. Some lists made by Spotify itself do not show their songs to apps like this one; *Play all* still works on them. Album covers are not shown.

### Display settings

Open **Panel → Display …** (or the tray's *Brightness* menu).

| Setting | What it does |
|---|---|
| *Panel brightness* | The normal level |
| *Dim the panel after* | How long without a press before it dims, or *Never*. It also dims when Windows locks. |
| *Brightness when dimmed* | The level while dimmed, or *Off* |
| *Quiet hours*, *From*, *To* and *Brightness during quiet hours* | A lower level between any two times, for example at night. The window can run past midnight |
| *Clock format* | *Same as Windows* (the default), *24-hour* or *12-hour* with AM/PM, for the idle clock and the rail |
| *Show a big clock when the panel has been idle* and *Show it after* | The idle clock. It waits until both the panel and the PC's keyboard and mouse have been idle that long, and the keys come back when you touch the panel or use the PC. A clock you asked for with a *Switch screen* key stays until you touch the panel. |
| *Weather for (city, optional)* and *Temperature unit* | Weather on the idle clock from open-meteo.com every 15 minutes, with an icon for sun, moon (after sunset there), cloud, fog, drizzle, rain, snow or thunder. Leave the city empty for no weather and no internet use. |

The first touch on a dimmed panel only wakes it; it does not press a key. A long press on the panel's logo opens an About sheet with a brightness slider. The panel keeps its brightness across restarts.

Windows notifications (panel connected or disconnected, a host that stopped, a T3 Code thread waiting for you, a timer that ends, a message from `deckctl say` or a plugin when the panel cannot show it) can be switched off with *Show Windows notifications* in **Program settings** or *Show notifications* in the tray menu. Answers to what you click in the tray still show.

**Panel → Key colors …** sets the default background, text and outline for every key without colors of its own.

### Back up, export and import

- Tessera keeps the latest 30 automatic backups while you edit, at most one every 10 minutes. *Keep* on a backup holds on to it: a kept backup is not removed when newer ones come. **More → Restore a backup …** goes back to an earlier save and keeps the current one as a backup too.
- **More → Export to a file** writes your profiles and keys. It leaves out secrets: the calendar address, plugin passwords and web request credentials.
- **More → Import from a file …** first shows the file's profiles, pages and keys and the risky actions in it, including the host each web request goes to and every automatic rule. Then choose *Add as new profiles* (your profiles stay; rules, rail and settings in the file are not used) or *Replace the configuration*. You can undo an import.

If `host/profiles.json` is broken at start, Tessera restores the newest good backup and the tray says so.

### Keyboard shortcuts

**⌨ Keyboard shortcuts** in the top bar, or `?`, shows the list.

| Keys | Does |
|---|---|
| `/` | Search the actions. Enter adds the first match; ↓ walks the list. |
| Arrow keys | Move between keys on the deck |
| Alt + arrow keys | Move the selected key to the next slot |
| F2 | Rename the selected key |
| Del | Clear the selected key |
| Ctrl+C, Ctrl+V | Copy and paste a key |
| Ctrl+D | Duplicate the key to a free slot |
| Ctrl+Z | Undo |
| Ctrl+Y, Ctrl+Shift+Z | Redo |
| Ctrl+S | Save now |
| Shift+F10 | Open the key menu |

## Reference

### Actions

| Editor name | Type in `profiles.json` | What it does |
|---|---|---|
| Hotkey | `hotkey` | Press a key combination or media key |
| Type text | `text` | Type text |
| Open program / file | `open` | Open a program, file, folder or URL, optionally focusing a running program. `%NAME%` is filled in from the environment in paths, not in addresses |
| Run command, HTTP request | `shell`, `http` | Run a command or call an address. Both have a *Timeout* (1 to 300 seconds; a command gets 30 and a request 5 without one), and a request has *Headers*, one `Name: value` per line; an error status (4xx, 5xx) fails the action, and so does a redirect from https to http. A redirect to another host goes there without the step's headers |
| Run script | `script` | Run a script file without a window, in the script's own folder, with the same timeout and error report as a command. Supported: `.py`, `.pyw` (py launcher), `.ps1` (PowerShell with `-NoProfile`; the execution policy is bypassed for that one process only, and a policy set by an administrator still applies), `.bat`, `.cmd`, `.ahk` (the program Windows has registered for the type, else AutoHotkey from App Paths or PATH) and `.js` (Node.js). The path must be a full path. It can start with a variable such as `%USERPROFILE%`, and quotes around it (as from Explorer's *Copy as path*) are ignored. A variable that is not set on the PC fails the key, with the variable's name as the reason. A `.bat` or `.cmd` path cannot contain a `%` sign after that first variable. Batch files on a network path (`\\server\share`) start in the Windows folder, because cmd.exe does not accept a network folder as its working folder. The editor has Choose file and Edit buttons, and the dry run reports whether the file and its interpreter were found. Import review flags it like a command |
| Wait | `delay` | Wait between steps |
| Open folder (with Back key), Back, Go home, Go to page (no Back key), Switch profile | `folder`, `back`, `home`, `page`, `profile` | Navigate. *Switch profile* goes to the profile's first page, or to the page you choose (`"page"`) |
| Trigger another key | `press` | Run another key |
| Set variable, Toggle variable | `set`, `toggle` | Set a variable, or switch it between two values |
| Set key state | `state` | Set a toggle key's state (`next` or a state number) |
| Mute / unmute audio | `audio` | Mute, unmute or set the volume of the speaker, the microphone or one program (`app:NAME.exe`) |
| Shuffle / repeat | `media` | Toggle shuffle (`"op": "shuffle"`) or cycle repeat off, all, one (`"op": "repeat"`) in the player shown in the Windows media controls. Without a player, or with one that does not offer it, the key fails and says why |
| Remote media | `remote_media` | Play/pause, play, pause, next, previous or stop (`"op": "playpause"`, `"play"`, `"pause"`, `"next"`, `"previous"`, `"stop"`), or turn the volume up or down (`"volumeup"`, `"volumedown"`, by `"step"` percent, 1 to 50, default 5) in the player of a device paired with KDE Connect. `"device"` is `"first"` (the default) or the id of one paired device: a key reaches one device, never every one. Without a reachable device the key fails and says so |
| Counter, Timer | `counter`, `timer` | Change a counter; start, pause, resume, stop or toggle a timer |
| Mouse | `mouse` | Click (left, right, middle or double), scroll, or move the pointer |
| Switch screen | `screen` | Show the clock, the keys, or switch between them |
| Lock profile, Lock panel | `profile_lock`, `panel_lock` | Lock or unlock automatic profile switching; make the panel ignore taps (hold the logo for 2 s to unlock) |
| Copy to clipboard | `clipboard` | Put text on the clipboard and optionally paste it |
| Window | `window` | Minimize, maximize, restore or close a window, toggle always on top, move it to the next monitor or bring a program to the front |
| Plugin command | `plugin` | Send a command and its arguments (a JSON object) to a [plugin](PLUGINS.md). The step fails when the plugin is not installed, off or stopped |

### Labels and variables

A key's title and text steps can use `$(time)`, `$(date)`, `$(profile)`, `$(page)`, `$(profile_lock)`, `$(agent:claude)`, `$(var:name)`, `$(stat:cpu_temp)`, `$(counter:name)`, `$(timer:name)`, `$(timer-state:name)` (IDLE, RUNNING, PAUSED or DONE) and the live PC values `$(pc:mic)`, `$(pc:speaker)`, `$(pc:volume)`, `$(pc:track)`, `$(pc:artist)`, `$(pc:media)`, `$(pc:playing)`, `$(pc:shuffle)` (ON or OFF) and `$(pc:repeat)` (OFF, ALL or ONE). `$(pc:track)` shows *No music* when nothing plays. `$(pc:shuffle)` and `$(pc:repeat)` are empty when the player does not report them. A counter or timer nobody has used yet shows `0` or `00:00`. With KDE Connect, `$(remote:track)` and `$(remote:artist)` give the title and the artist of the first connected paired device (empty when there is none).

An HTTP step can also use `$(env:NAME)` in its address, headers and body. It is filled in from the PC's environment when the key runs, so a token or a webhook address stays out of the profile. If the variable in the address or a header is not set, the key fails and names it; restart Tessera after you set one.

In a `shell` command, put a value in double quotes (`notify.exe "$(pc:track)"`). Tessera refuses values with shell metacharacters; spaces are allowed.

A toggle key can follow the PC with `"bind": "mic_muted" | "speaker_muted" | "media_playing" | "media_shuffle" | "media_repeat" | "remote_playing" | "timer-running:NAME"` (state 1 is off, state 2 is on). A key can change color with a variable: `"status": { "var": "claude", "colors": { "working": "#FFB74D" } }`. The Claude Code profile does this on its first key. In the editor: the key's **Live** tab, *Color follows a variable*, then **＋ Value …** for each value that gets a color. Other values keep the key color.

### Automatic actions

In the editor: **More → Automatic actions …**. Each one runs the steps it copies from a key. They run in every profile, while the host runs. The host log has a line each time one runs, except for the ones on an interval.

`triggers` at the top of `profiles.json` is a list of `{"when": {...}, "actions": [...]}`. `when` is one of:

| `when` | Runs |
|---|---|
| `{"type": "startup"}` | When the host starts |
| `{"type": "interval", "seconds": 60}` | Every 60 seconds |
| `{"type": "daily", "at": "08:30"}` | Every day at that time. With `"days": ["mon", "tue", "wed", "thu", "fri"]` only on those days (*Only on* in the editor) |
| `{"type": "file", "path": "..."}` | When the file changes. The path may start with `~` or an environment variable |
| `{"type": "variable", "name": "claude"}` | When the variable changes |
| `{"type": "variable", "name": "claude", "value": "waiting"}` | When the variable becomes `waiting` |

Import shows every automatic rule before it can run.

### Live gauges and sensors

A key becomes a gauge with the **Live** tab's *Live gauge* field. In `profiles.json` it is a `gauge` block:

```json
{
  "label": "CPU TEMP",
  "icon": "lc:e0a9",
  "gauge": { "key": "cpu_temp", "max": 100, "unit": "C", "warn": 80, "critical": 90, "badge": "lc:e186" }
}
```

The panel shows the value in the gauge's color, amber from `warn` and red from `critical` (*Amber from* and *Red from* in the editor). `icon` is what the gauge belongs to and the optional `badge` is what it measures. Formats are `int`, `ghz`, `gb`, `rate`, `uptime`, `clock` and `live`; `scale: "log"` suits network rates, and `percent_key` fills the icon from another value than the one shown.

| Source | Needs | Provides |
|---|---|---|
| Windows | Nothing | CPU load and busiest core, RAM, disk, network, uptime, GPU load, VRAM, CPU clock |
| Graphics driver | Nothing (AMD through ADL, NVIDIA through `nvidia-smi`) | GPU temperature, power and clock; fan speed, hot spot and voltage on AMD only |
| Libre Hardware Monitor | Free download, administrator rights | Temperatures, CPU and GPU power, fan speed, clocks, CPU and GPU voltage; on a Radeon card also the FPS of a full-screen game |
| HWiNFO | Running with shared memory enabled (`host\Enable-HWiNFO.ps1`, as administrator, turns it on) | Sensor readings when Libre Hardware Monitor is not running; FPS from its PresentMon sensor |

To install the optional sensor source, run `powershell -ExecutionPolicy Bypass -File tools\setup_sensors.ps1` in the Tessera folder. It downloads the official release, verifies its SHA-256, enables the remote web server on `127.0.0.1:8085` and starts it (Windows asks for confirmation once). `Tessera.cmd --sensors` then starts it at every sign-in. On a standard Windows account it cannot, because Libre Hardware Monitor needs administrator rights: `--sensors` starts it once after the prompt, and you run it again after each sign-in. Until it runs, the sensor tile shows `BASIC` and the affected gauges show `--`.

The first time it starts, Libre Hardware Monitor asks to install its PawnIO driver. Click OK: without it Libre Hardware Monitor lists the CPU temperature and power as 0, Tessera shows them as `--` while the tile shows `LIVE`, and the box comes back at every sign-in until it is installed.

If you already run Libre Hardware Monitor yourself, you do not need a second copy. Tessera reads its web server without a password, and without one Libre Hardware Monitor also takes fan and pump settings from anyone who reaches port 8085. It adds no firewall rule of its own, so first block the port from the network, once, in PowerShell as administrator:

```powershell
New-NetFirewallRule -Name Tessera-Sensors-Block-Network -DisplayName 'Tessera Sensors: block network access to Libre Hardware Monitor' -Direction Inbound -Action Block -Protocol TCP -LocalPort 8085 -Profile Any
```

`setup_sensors.ps1` and `Tessera.cmd --sensors` add the same rule. Tessera reads over loopback, which the rule does not touch. Then, in Libre Hardware Monitor's window, choose **Options → Remote Web Server → Run**. Tessera reads `http://127.0.0.1:8085/data.json`, so set **Options → Remote Web Server → Interface / Port** to 0.0.0.0 and port 8085, and leave **Authentication** off. After a change there, switch **Run** off and on again. The temperature unit does not matter: Tessera reads the values in °C. The sensor tile turns to `LIVE` within a few seconds. When Tessera cannot read the sensors, point at the connection status in the editor: it says what to change.

### Control from scripts and AI tools

The host publishes a per-run token in `host/deck-api.local.json`; `host/deckctl.py` uses it. Run it with the Python from Tessera's own environment, as below: a system `python` does not have the packages it needs:

```powershell
host\.venv\Scripts\python.exe host\deckctl.py var claude working     # labels can use $(var:claude)
host\.venv\Scripts\python.exe host\deckctl.py state 3 next           # set a toggle key's state
host\.venv\Scripts\python.exe host\deckctl.py page main status       # show a page
host\.venv\Scripts\python.exe host\deckctl.py press 5                # press key 5
host\.venv\Scripts\python.exe host\deckctl.py ok 5                   # flash key 5 green (alert 5: red)
host\.venv\Scripts\python.exe host\deckctl.py say Build passed --level ok   # a short message on the panel
host\.venv\Scripts\python.exe host\deckctl.py get claude             # print one variable; exit code 1 when it is not set
host\.venv\Scripts\python.exe host\deckctl.py status                 # everything as JSON, with the profiles and their pages; also: wake, dim
```

`say` takes 1 to 100 characters on one line; longer text or a line break is refused and `deckctl` exits with 1. It shows the text in a banner at the top of the panel for `--seconds` (1 to 30, default 6), with a colored edge for `--level` `info`, `ok`, `warn` or `error`. A tap on the banner closes it. A `warn` or `error` message wakes a dimmed panel, except while Windows is locked. Without a panel that can show it (none connected, or firmware older than the banner), the message becomes a tray notification that follows the *Show Windows notifications* setting, and is otherwise dropped.

Each token is limited to 20 calls a second (bursts of 40, then `429`), and every change is logged with the caller's name.

**Claude Code.** Merge the output of `host\.venv\Scripts\python.exe host\deckctl.py hooks claude` into `~/.claude/settings.json`. Every hook runs `deckctl adapter claude`, which reads the hook's JSON from stdin and sets `$(var:claude)` (`working`, `waiting`, `idle`, `ended`), `$(var:claude.tool)`, `$(var:claude.project)` and `$(var:claude.message)`. It always exits 0, so a stopped host never disturbs Claude Code.

**Codex.** Codex reports only finished turns through its `notify` setting. Point it at `host\.venv\Scripts\python.exe host\deckctl.py adapter codex` and `$(var:codex)`, `codex.project` and `codex.message` are set when a turn completes. While Codex works, a key still shows `$(agent:codex)` from process detection.

**Any other tool.** `host\.venv\Scripts\python.exe host\deckctl.py adapter generic NAME STATE [MESSAGE]` sets `$(var:NAME)` and `$(var:NAME.message)`. Adapters live in `host/adapters.py`.

**Your own program.** Write a [plugin](PLUGINS.md): a separate process with its own limited token that sets values, reads key presses and receives commands from a key.

### Real icons for existing keys

`host\.venv\Scripts\python.exe tools\refresh_program_icons.py` gives every program key the icon `"app"`, which the host resolves from the key's `open` action. It is a dry run by default. Add `--apply` to write the changes (the old file is kept as `profiles.backup.local.json`) or `--freeze` to store the images instead.

## Troubleshooting

Start with **More → Host log …**. It shows what the USB host does: connections, presses, actions and problems. **More → Save diagnostics** writes a file to attach to a bug report. Messages in the editor's status bar and fixes for them are in [Install](INSTALL.md#troubleshooting).

| Symptom | Fix |
|---|---|
| A page change takes several seconds | The panel's image cache holds about 33 animated icons of 12 frames. With more on the pages you switch between, the host sends them again on a page change, about 0.65 s each. Use still icons for most keys. |
| The panel stays black but touch works | A touch wakes a dimmed panel. If it stays black, restart the host; it wakes the backlight on connect. |
| Gauges show `--` | CPU temperature and power need Libre Hardware Monitor: `tools\setup_sensors.ps1`, or **Options → Remote Web Server → Run** in a copy you already run. Point at the connection status in the editor to see what is missing. FPS needs Libre Hardware Monitor with a Radeon card and a game in full screen, or HWiNFO with PresentMon. |
| A key does nothing | Check the key for a yellow dot (unfinished). **Test** the key and read the steps. Then read the host log. |
| An action list click made a key on the wrong slot | A click uses the selected slot if it is empty, else the first free one. Select the empty slot first, or drag the action to it. |
