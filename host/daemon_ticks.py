"""What the host does on its own every second: triggers, timers, plugins, sensors and reloading the configuration."""
from datetime import date
import json
import re
import os
from pathlib import Path
import struct
import threading
import time

import psutil

import cockpit
from platform_support import load

from config_check import WEEKDAYS
from config_store import write_atomic

DAILY_RUNS_FILE = 'triggers.local.json'  # the day each daily trigger last ran, kept across host restarts
FILE_STAT_WAIT = 0.05  # seconds a file trigger waits for its file under the state lock; a local file answers at once


def swipe_pages(profile):
    """The pages a sideways swipe moves between, in the profile's order: every page except those a folder key opens
    (a folder is left with Back, and a swipe right inside one is Back)."""
    pages = profile.get('pages', {})
    folders = set()

    def walk(actions):
        for action in actions if isinstance(actions, list) else ():
            if isinstance(action, dict):
                if action.get('type') == 'folder':
                    folders.add(action.get('page'))
                walk(action.get('actions'))  # the steps a timer runs when it ends

    for buttons in [*pages.values(), profile.get('pinned', [])]:
        for button in buttons if isinstance(buttons, list) else ():
            if isinstance(button, dict):
                for key in ('actions', 'hold_actions', 'double_actions'):
                    walk(button.get(key))
                for state in button.get('states', []) if isinstance(button.get('states'), list) else ():
                    if isinstance(state, dict):
                        walk(state.get('actions'))
    first = next(iter(pages), None)
    return [name for name in pages if name == first or name not in folders]


class BackgroundMixin:
    """Methods of the Daemon; they use its state."""

    def fire_trigger(self, when):
        for index, trigger in enumerate(self.config.get('triggers', [])):
            if trigger['when'] == when and self.enqueue(('actions', trigger.get('actions', []))):
                self.log(f'Automatic action {index + 1} ({when.get("type")}) ran')

    def daily_runs(self):
        """trigger key -> the day a daily trigger last ran (or was marked done), from triggers.local.json."""
        if getattr(self, '_daily_runs', None) is None:
            try:
                data = json.loads(Path(self.args.profiles).with_name(DAILY_RUNS_FILE).read_text(encoding='utf-8'))
            except (OSError, ValueError):
                data = {}
            self._daily_runs = {str(k): v for k, v in data.items() if isinstance(v, str)} if isinstance(data, dict) else {}
        return self._daily_runs

    def save_daily_run(self, key, day):
        self.daily_runs()[key] = day
        try:
            write_atomic(Path(self.args.profiles).with_name(DAILY_RUNS_FILE),
                         json.dumps(self._daily_runs, indent=1).encode('utf-8'))
        except OSError as exc:
            self.log(f'Could not remember the daily trigger run: {exc}')

    def file_mtime(self, path):
        """os.stat(path).st_mtime_ns, read on its own thread: on a share that is offline it can hang for many
        seconds, and trigger_tick runs under the state lock, so every press would wait and go stale. A read that
        takes longer than FILE_STAT_WAIT counts as not readable this second; its answer is used when it comes."""
        read = self.file_stats.get(path)
        if read is None or 'used' in read:
            read = self.file_stats[path] = {'done': threading.Event()}

            def stat():
                try:
                    read['value'] = os.stat(path).st_mtime_ns
                except Exception as exc:  # raised again on the tick's thread, which knows what to do with it
                    read['error'] = exc
                read['done'].set()
            threading.Thread(target=stat, name='file-trigger-stat', daemon=True).start()
            read['done'].wait(FILE_STAT_WAIT)
        if not read['done'].is_set():  # the last read has not returned: do not wait for it again
            raise TimeoutError(f'{path} does not answer')
        read['used'] = True
        if 'error' in read:
            raise read['error']
        return read['value']

    def trigger_tick(self, now):
        for index, trigger in enumerate(self.config.get('triggers', [])):
            spec, fire = trigger['when'], False
            before = self.trigger_state.get(index)
            kind = spec['type']
            value = before
            if kind == 'interval':
                if before is None:
                    value = now
                elif now-before >= spec['seconds']:
                    value, fire = now, True
            elif kind == 'daily':
                today = time.strftime('%Y-%m-%d')
                listed = 'days' not in spec or WEEKDAYS[date.fromisoformat(today).weekday()] in spec['days']
                due = listed and time.strftime('%H:%M') >= spec['at']
                runs, key = self.daily_runs(), f'{index}:{spec["at"]}'
                if before is None:
                    # No state yet (the host just started, or the trigger is new). The day it last ran is kept in
                    # a file, so a restart after its time does not run it again, but a PC that was off at its time
                    # still runs it once. A trigger never run before and set after its time waits for tomorrow.
                    # '' means "watching, not run today".
                    last = runs.get(key)
                    if last == today:
                        value = today
                    elif last is not None and due:
                        value, fire = today, True
                    else:
                        value = today if due else ''
                elif due and before != today:
                    value, fire = today, True
            elif kind == 'file':
                try:
                    value = self.file_mtime(os.path.expanduser(os.path.expandvars(spec['path'])))
                except FileNotFoundError:
                    value = 0 if before is None else before  # 0: missing at start, so the file appearing fires
                except (OSError, ValueError):
                    continue
                fire = before is not None and before != value
            elif kind == 'variable':
                value = self.custom_vars.get(spec['name'])
                # with a value: only when the variable becomes that value, not on every change
                fire = value is not None and before != value and ('value' not in spec or str(value) == spec['value'])
            # Each trigger fires once; triggers of the same type are independent.
            ran = fire and self.enqueue(('actions', trigger.get('actions', [])))
            if fire and not ran and kind == 'daily':
                value = before  # a full queue dropped today's run: try again next second, and do not save it as done
            if ran and kind != 'interval':  # an interval can be every second: it would fill the log
                self.log(f'Automatic action {index + 1} ({kind}) ran')
            self.trigger_state[index] = value
            if kind == 'daily' and value == today and runs.get(key) != today:
                self.save_daily_run(key, today)

    def agent_tick(self, now):
        if now < self.agent_scan_at:
            return
        self.agent_scan_at = now + 2
        names = set()
        try:
            for process in psutil.process_iter(['name']):
                name = process.info.get('name')
                if name:
                    names.add(name.lower())
        except (psutil.Error, OSError):
            return
        names |= {name[:-4] for name in names if name.endswith('.exe')}  # Linux programs have no .exe
        self.agents = {'codex': 'codex.exe' in names or 'codex' in names,
                       'claude': 'claude.exe' in names or 'claude' in names,
                       'zcode': 'zcode.exe' in names or 'zcode' in names}

    def live_tick(self):
        """Announce timers that ran out: a notice for the tray, an optional sound and the timer's own actions."""
        for done in self.live.tick():
            self.log(f'Timer {done["name"]} finished')
            self.notices.append({'id': int(time.time() * 1000), 'title': 'Tessera timer', 'message': done['message']})
            if done['sound']:
                try:
                    load('processes').notification_beep()
                except (OSError, RuntimeError, ImportError):  # no sound device: the other timers still run
                    pass
            if done['actions']:
                self.enqueue(('actions', done['actions']))
            self.enqueue(('push',))
        self.live.flush()

    def plugin_tick(self, now):
        # Starts, restarts and stops plugins to match the configuration (cheap; at most every 3 seconds).
        if self.plugins is None or now - self.plugins_checked < 3:
            return
        self.plugins_checked = now
        self.plugins.sync(self.config.get('plugins'))

    def uses_cockpit(self):
        return (self.device_info.get('protocol') or 1) >= cockpit.PROTOCOL

    def notify(self, title, message):
        self.notices.append({'id': int(time.time() * 1000), 'title': title, 'message': message[:120]})

    def use_rail_shortcut(self, index):
        """A shortcut button on the panel's rail: go to that page of that profile (the panel already shows the keys)."""
        items = getattr(self, 'rail_items', [])
        if not 0 <= index < len(items) or items[index].get('k') not in ('page', 'keys', 'act'):
            return
        if items[index]['k'] == 'act':  # a shortcut that runs steps, like a key
            self.start_actions(items[index]['a'])
            return
        if items[index]['k'] == 'keys':  # Keys tapped while the keys show: back to where a shortcut came from
            if getattr(self, 'before_shortcut', None) is None:
                return  # no shortcut was used: stay on the page you are on
            profile, page = self.before_shortcut
            self.before_shortcut = None
            if profile not in self.config['profiles']:
                profile = self.profile
            pages = self.config['profiles'][profile]['pages']
            page = page if page in pages else next(iter(pages))
        else:
            profile, page = items[index]['p'], items[index]['g']
            if getattr(self, 'before_shortcut', None) is None:
                self.before_shortcut = (self.profile, self.page)
        if profile in self.config['profiles'] and page in self.config['profiles'][profile]['pages']:
            remember, self.rail_moving = self.before_shortcut, True
            try:
                self._go_to(profile, page)
            finally:
                self.rail_moving = False
            self.before_shortcut = remember

    def swipe_position(self):
        """Where a swipe can go from here: {'pageNo', 'pages', 'profileNo', 'profiles'}, numbered from 1. Inside a
        folder there is no page row (a swipe right is Back), so only the profile position is given."""
        profiles = list(self.config['profiles'])
        place = {'profileNo': profiles.index(self.profile) + 1, 'profiles': len(profiles)} if self.profile in profiles else {}
        pages = swipe_pages(self.config['profiles'].get(self.profile, {}))
        if not self.folder_stack and self.page in pages:
            place.update(pageNo=pages.index(self.page) + 1, pages=len(pages))
        return place

    def navigate(self, what, step):
        """A swipe on the panel: 'back' leaves a folder (or goes back to where a shortcut came from), 'page' moves along
        the profile's pages and 'profile' along the profiles, one step either way. Neither wraps around."""
        if what == 'back':
            if self.folder_stack:
                before = (self.page, list(self.folder_stack))
                self.page = self.folder_stack.pop()
                try:
                    self.push_page(force=True)
                except ValueError:  # the panel refused the page (too large): it still shows the folder
                    self.page, self.folder_stack[:] = before
                    raise
                self.events.add('page', profile=self.profile, page=self.page)
            else:
                keys = next((i for i, item in enumerate(getattr(self, 'rail_items', [])) if item.get('k') == 'keys'), None)
                if keys is not None:
                    self.use_rail_shortcut(keys)
            return
        if what == 'page':
            pages = swipe_pages(self.config['profiles'][self.profile])
            if self.folder_stack or self.page not in pages:
                return
            index = pages.index(self.page) + step
            if 0 <= index < len(pages):
                self.switch_page(pages[index])
            return
        profiles = list(self.config['profiles'])
        index = (profiles.index(self.profile) if self.profile in profiles else 0) + step
        if 0 <= index < len(profiles):
            self.switch_profile(profiles[index])

    def _go_to(self, profile, page):
        moved = profile != self.profile
        self.switch_profile(profile, page=page)  # straight to the page: the profile's first page is never shown
        if moved:
            return
        if self.page != page:
            self.switch_page(page)
        else:
            self.folder_stack = []
            self.push_page(force=True)

    def cockpit_tick(self, now):
        """Keep the mixer, status and Discord screens of a cockpit panel current: once a second, only what changed.
        (The T3 screen has its own thread: t3_service.py.)"""
        if self.panel is None or self.connection_failed.is_set() or not self.uses_cockpit():
            return
        choice = self.config.get('panel', {})
        if self.device_info.get('discordMax') and 'discord' in choice.get('screens', ()):
            # Fast updates while the Discord screen is open; quiet when another screen is shown.
            discord_open = getattr(self, 'panel_view', None) == 5
            discord_at = getattr(self, 'discord_at', 0.0)
            if 'AD_DISCORD' not in self.cockpit_sent or (discord_open and now - discord_at >= 0.1) or now - discord_at >= 5:
                payload = self.discord.payload
                if self.cockpit_sent.get('AD_DISCORD') != payload:
                    self.panel.send_line('AD_DISCORD ' + payload)
                    self.cockpit_sent['AD_DISCORD'] = payload
                    self.discord_at = now
        if now - self.cockpit_at < 1:
            return
        self.cockpit_at = now
        version = tuple(int(part) for part in re.findall(r'\d+', str(self.device_info.get('firmwareVersion') or ''))[:3])
        self.rail_items = cockpit.rail_items(choice, self.config['profiles'], actions=version >= (0, 6, 3),
                                             discord=bool(self.device_info.get('discordMax')),
                                             todo=bool(self.device_info.get('todoMax')),
                                             spotify=bool(self.device_info.get('spotifyRows')))
        lines = {'AD_RAIL': cockpit.rail_payload(self.rail_items),
                 'AD_STATS': cockpit.stats_payload(self.stats.display, self.stats.raw, cockpit.saved_stats(choice),
                                                   cockpit.stats_limit(self.device_info))}
        # Reading the sound sessions takes 15-45 ms: every second on the mixer screen, every 5 s behind it.
        if getattr(self, 'panel_view', None) == 2 or now - getattr(self, 'mixer_at', 0.0) >= 5:
            self.mixer_at = now
            try:
                with self.state_lock.suspended():  # 15-45 ms: a key press must not wait behind it
                    mixer = cockpit.read_mixer(choice.get('apps'), choice.get('mic', True), choice.get('remote'))
                if self.panel is None:
                    return  # the link dropped meanwhile
                self.cockpit_mixer = mixer
                lines['AD_MIXER'] = cockpit.mixer_payload(self.cockpit_mixer)
            except (OSError, ImportError):
                pass  # no sound device or no audio library: the mixer screen keeps what it had
        for command, payload in lines.items():
            if self.cockpit_sent.get(command) != payload:
                self.panel.send_line(f'{command} {payload}')
                self.cockpit_sent[command] = payload

    def stats_tick(self, now):
        if now < self.stats_scan_at:
            return
        self.stats_scan_at = now + 1
        try:
            self.stats.sample()
        except (OSError, ValueError, TypeError, struct.error) as exc:
            self.log(f'System sensors: {exc}')

    def reload_profiles(self):
        try:
            stamp = Path(self.args.profiles).stat().st_mtime_ns
        except OSError as exc:
            self.log(f'The configuration is temporarily unavailable; keeping the previous one: {exc}')
            return
        if stamp == self.profile_stamp:
            return
        self.profile_stamp = stamp
        try:
            config = self.load_profiles(self.args.profiles)
        except OSError as exc:
            self.profile_stamp = None  # locked for a moment, for example by a virus scanner: read it again next second
            self.log(f'The configuration could not be read; trying again: {exc}')
            return
        except ValueError as exc:
            self.log(f'The configuration was rejected; keeping the previous one: {exc}')
            return
        with self.state_lock:
            # A trigger that did not change keeps its state, so saving the configuration does not
            # run today's daily triggers (or an unchanged variable trigger) a second time.
            # Matched by when, not by place: moving or removing a rule in the editor does not rerun the others.
            unused = [(index, trigger.get('when')) for index, trigger in enumerate(self.config.get('triggers', []))
                      if index in self.trigger_state]
            kept = {}
            for index, trigger in enumerate(config.get('triggers', [])):
                match = next((item for item in unused if item[1] == trigger.get('when')), None)
                if match:
                    unused.remove(match)
                    kept[index] = self.trigger_state[match[0]]
            # The host and the tray save the file themselves (brightness slider, notifications switch): when
            # the keys did not change, toggle states and the open folder stay, and a dimmed panel stays dim.
            same_keys = config['profiles'] == self.config.get('profiles')
            self.config = config
            if self.profile not in config['profiles']:
                self.profile = config.get('default_profile', next(iter(config['profiles'])))
            if self.page not in config['profiles'][self.profile]['pages']:
                self.page = next(iter(config['profiles'][self.profile]['pages']))
            self.trigger_state = kept
            if not same_keys:
                self.folder_stack.clear()
                self.button_states.clear()
            self.enqueue(('force-push',))
            if not (same_keys and self.dimmed):
                self.enqueue(('brightness',))
