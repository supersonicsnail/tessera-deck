#!/usr/bin/env python3
"""Standalone Tessera terminal and profile editor."""
import argparse
from venv_paths import venv_python
import asyncio
import contextlib
import copy
import json
from pathlib import Path
import subprocess
import sys
import config_store
import import_review
import key_grid
from deck_control import ROOT, Controller, save_profiles
from host_runtime import saving
from config_check import HTTP_METHODS
from tesserad import Daemon, validate_config
from deck_forms import ActionForm
from textual.app import App
from textual.binding import Binding
from textual.containers import Horizontal, Vertical, VerticalScroll, Grid
from textual.screen import ModalScreen
from textual.widgets import Button, DataTable, Footer, Header, Input, Select, Static, TabbedContent, TabPane
from process_flags import NO_WINDOW


ACTION_FIELDS = {'hotkey': ('keys', 'ctrl+shift+b'), 'text': ('text', 'Text to type'),
    'open': ('target', 'Program, file or web address'), 'shell': ('command', 'Command'),
    'http': ('url', 'https://...'), 'delay': ('ms', '250'), 'page': ('page', 'Page name'),
    'profile': ('profile', 'Profile name'), 'press': ('id', 'Button number'),
    'set': ('variable', 'Variable name'), 'folder': ('page', 'Folder'), 'back': (None, 'Back'),
    'state': ('button', 'Button number')}
STOPPED_PATH = ROOT / 'host/deck-stopped.local.json'  # Stop host writes it, so the tray does not start the host again


def profile_buttons(profile):
    """Return every editable button, including pinned and toggle states."""
    return [button for page in profile['pages'].values() for button in page] + list(profile.get('pinned', []))


def button_actions(buttons):
    """Every normal, toggle-state, long-press and double-press action, without skipping hidden variants."""
    for button in buttons:
        for holder in (button, *button.get('states', [])):
            yield from holder.setdefault('actions', [])
        for key in ('hold_actions', 'double_actions'):
            yield from button.get(key, [])


def show_status(pane, text):
    pane.query_one('#deck-state', Static).update(text)


def options(names):
    return [(name, name) for name in names]


class ActionEditor(ModalScreen):
    DEFAULT_CSS = '''
    ActionEditor {align: center middle; background: #000000 70%;}
    ActionEditor > Vertical {width: 80%; max-width: 100; height: auto; max-height: 90%;
        border: round #35d07f; background: #11191d; padding: 1 2;}
    ActionEditor Input, ActionEditor Select {margin-bottom: 1;}
    ActionEditor Static {height: auto;}
    ActionEditor Horizontal {height: 3;}
    '''
    BINDINGS = [('escape', 'cancel', 'Cancel')]

    def __init__(self, action=None):
        super().__init__()
        self.draft = copy.deepcopy(action or {'type': 'hotkey', 'keys': ''})

    def compose(self):
        with Vertical():
            yield Static('ACTION / STEP IN A MULTI-ACTION')
            yield Select(options(ACTION_FIELDS), value=self.draft['type'],
                         allow_blank=False, id='action-type')
            yield Static('', id='parameter-caption')
            yield Input('', id='parameter')
            yield Static('Extra: HTTP body, variable value, or state (next or 1-8)')
            yield Input(str(self.draft.get('body', self.draft.get('task', self.draft.get('value', '')))), id='extra')
            yield Select(options(HTTP_METHODS),
                         value=self.draft.get('method', 'GET'), id='http-method', allow_blank=False)
            yield Static('', id='action-error')
            with Horizontal():
                yield Button('Cancel', id='cancel-action')
                yield Button('Save step', id='save-action', variant='success')

    def on_mount(self):
        self.update_field(self.draft['type'])

    def update_field(self, kind):
        field, example = ACTION_FIELDS[kind]
        self.query_one('#parameter-caption', Static).update((field.upper() + ' / ' + example) if field else example)
        self.query_one('#parameter', Input).value = str(self.draft.get(field, '')) if field else ''
        self.query_one('#parameter').display = field is not None
        self.query_one('#http-method').display = kind == 'http'
        self.query_one('#extra').display = kind in ('http', 'set', 'state')
        if kind == 'state':
            current = self.draft.get('state', 'next') if self.draft['type'] == 'state' else 'next'
            self.query_one('#extra', Input).value = 'next' if current == 'next' else str(current + 1)

    def on_select_changed(self, event):
        event.stop()
        if event.select.id == 'action-type' and self.is_mounted:
            self.update_field(str(event.value))

    def action_cancel(self):
        self.dismiss(None)

    def on_button_pressed(self, event):
        event.stop()
        if event.button.id == 'cancel-action':
            self.action_cancel()
            return
        kind = self.query_one('#action-type', Select).value
        value = self.query_one('#parameter', Input).value
        extra = self.query_one('#extra', Input).value
        try:
            if ACTION_FIELDS[kind][0] and not value and kind != 'text':
                raise ValueError('Enter a value')
            if kind in ('delay', 'press', 'state'):
                value = int(value)
                if kind == 'delay' and not 0 <= value <= 60000:
                    raise ValueError('The delay must be 0-60000 milliseconds')
                if kind in ('press', 'state') and not 1 <= value <= key_grid.MAX_KEYS:
                    raise ValueError(f'The button number must be 1-{key_grid.MAX_KEYS}')
            if kind == 'hotkey':
                from input_common import split_hotkey
                split_hotkey(value)
            action = copy.deepcopy(self.draft) if kind == self.draft['type'] else {}
            action = {'type': kind} if ACTION_FIELDS[kind][0] is None else dict(action, type=kind, **{ACTION_FIELDS[kind][0]: value})
            if kind == 'http':
                action.update(body=extra, method=self.query_one('#http-method', Select).value)
            elif kind == 'set':
                action['value'] = extra
            elif kind == 'state':
                number = extra.strip().lower() or 'next'
                if number != 'next' and not (number.isdigit() and 1 <= int(number) <= 8):
                    raise ValueError("The state must be 'next' or a number from 1 to 8")
                action['state'] = 'next' if number == 'next' else int(number) - 1
            self.dismiss(action)
        except (ValueError, TypeError) as exc:
            self.query_one('#action-error', Static).update(str(exc))


class ButtonEditor(ModalScreen):
    DEFAULT_CSS = '''
    ButtonEditor {align: center middle; background: #000000 70%;}
    ButtonEditor > Vertical {width: 94%; max-width: 120; height: 94%; border: round #35d07f;
        background: #11191d; padding: 1 2;}
    ButtonEditor Input, ButtonEditor Select {margin-bottom: 1;}
    ButtonEditor Static {height: auto;}
    ButtonEditor Horizontal {height: 3; margin-top: 1;}
    ButtonEditor DataTable {height: 1fr; min-height: 5;}
    ButtonEditor Button {margin-right: 1; min-width: 10;}
    '''
    BINDINGS = [('escape', 'cancel', 'Cancel')]

    def __init__(self, button):
        super().__init__()
        self.draft = copy.deepcopy(button)

    def compose(self):
        with Vertical():
            yield Static(f'Key {self.draft["id"]}: name, look and actions')
            yield Input(self.draft.get('label', ''), placeholder='Button name', id='button-label')
            yield Input(self.draft.get('color', '#35D07F'), placeholder='#35D07F', id='button-color')
            icons = 'ok close settings home download refresh play pause stop plus minus loop list folder upload bolt bell wifi trash edit'.split()
            choices = options(icons)
            selected_icon = self.draft.get('icon', 'ok')
            if selected_icon not in icons:
                choices.append(('Icon chosen in the graphical editor', selected_icon))
            yield Select(choices, value=selected_icon,
                         allow_blank=False, id='button-icon')
            yield Static('ACTIONS / run from top to bottom')
            yield DataTable(id='action-steps', cursor_type='row')
            with Horizontal():
                yield Button('Add step', id='step-add')
                yield Button('Edit step', id='step-edit')
                yield Button('Remove', id='step-remove')
                yield Button('Move up', id='step-up')
                yield Button('Move down', id='step-down')
            yield Static('', id='button-error')
            with Horizontal():
                yield Button('Cancel', id='button-cancel')
                yield Button('Clear slot', id='button-clear', variant='error')
                yield Button('Save button', id='button-save', variant='success')

    def on_mount(self):
        self.query_one(DataTable).add_columns('#', 'Action', 'Value')
        self.refresh_steps()

    def refresh_steps(self):
        table = self.query_one(DataTable)
        selected = table.cursor_row
        table.clear()
        for i, action in enumerate(self.draft.get('actions', [])):
            field = ACTION_FIELDS.get(action['type'], (None,))[0]  # a step made in the graphical editor may be any type
            table.add_row(str(i + 1), action['type'], str(action.get(field, '')), key=str(i))
        if table.row_count:
            table.move_cursor(row=min(selected, table.row_count - 1))

    def action_cancel(self):
        self.dismiss(None)

    def on_button_pressed(self, event):
        event.stop()
        identifier = event.button.id
        if identifier == 'button-cancel':
            self.action_cancel()
        elif identifier == 'button-clear':
            self.dismiss({'id': self.draft['id'], 'delete': True})
        elif identifier == 'button-save':
            self.save()
        elif identifier == 'step-add':
            self.edit_step(None)
        elif self.draft.setdefault('actions', []):
            index = self.query_one(DataTable).cursor_row
            if identifier == 'step-edit':
                self.edit_step(index)
            elif identifier == 'step-remove':
                del self.draft['actions'][index]
                self.refresh_steps()
            elif identifier in ('step-up', 'step-down'):
                self.move_step(index, index + (-1 if identifier == 'step-up' else 1))

    def save(self):
        self.draft.setdefault('actions', [])
        self.draft.update(label=self.query_one('#button-label', Input).value,
            color=self.query_one('#button-color', Input).value,
            icon=self.query_one('#button-icon', Select).value)
        if not self.draft['label'].strip():
            self.query_one('#button-error', Static).update('Enter a name for the button')
            return
        self.dismiss(self.draft)

    def edit_step(self, index):
        """Edit the step at `index`, or add one when it is None."""
        actions = self.draft.setdefault('actions', [])
        step = None if index is None else actions[index]
        if step and step['type'] not in ACTION_FIELDS:
            self.query_one('#button-error', Static).update(
                'This Home Assistant step from the Wi-Fi beta is kept as it is' if step['type'] == 'homeassistant'
                else 'Edit this step in the graphical editor')
            return

        def saved(action):
            if action is None:
                return
            if index is None:
                actions.append(action)
            else:
                actions[index] = action
            self.refresh_steps()
        self.app.push_screen(ActionEditor(step), saved)

    def move_step(self, index, target):
        actions = self.draft['actions']
        if 0 <= target < len(actions):
            actions[index], actions[target] = actions[target], actions[index]
            self.refresh_steps()
            self.query_one(DataTable).move_cursor(row=target)


class DeckPane(TabPane):
    DEFAULT_CSS = '''
    #deck-picker {height: 3; margin-top: 1;}
    #deck-picker Select {width: 1fr; margin-right: 1;}
    #deck-toolbar {height: auto; layout: horizontal; margin: 1 0;}
    #deck-toolbar Button {min-width: 10; margin-right: 1;}
    #deck-run {height: 3; margin-bottom: 1;}
    #deck-run Button {margin-right: 1;}
    #deck-grid {grid-size: 6 3; grid-gutter: 1 2; height: 17;}
    #deck-grid Button {width: 1fr; height: 5; border: round #526572;}
    #deck-state {height: auto; margin-bottom: 1; color: #95ffc2;}
    #deck-connection {height: auto; color: #a3b2bc; margin-bottom: 1;}
    #deck-log {height: auto; min-height: 4; color: #a3b2bc;}
    '''

    def __init__(self, path=None):
        super().__init__('Deck', id='deck-editor')
        self.path = Path(path or ROOT / 'host/profiles.json')
        if not self.path.exists():
            Daemon.load_profiles(self.path)  # first run: creates the file from profiles.default.json
        self.reload()
        self.profile = self.config.get('default_profile', next(iter(self.config['profiles'])))
        self.page = next(iter(self.config['profiles'][self.profile]['pages']))
        self.loaded = False

    def compose(self):
        with VerticalScroll():
            with Horizontal(id='deck-picker'):
                yield Select(options(self.config['profiles']), value=self.profile,
                             allow_blank=False, id='deck-profile')
                yield Select(options(self.config['profiles'][self.profile]['pages']),
                             value=self.page, allow_blank=False, id='deck-page')
            with Horizontal(id='deck-toolbar'):
                for caption, identifier in [('New profile', 'profile-add'), ('Profile rules', 'profile-edit'),
                    ('Templates', 'template-add'),
                    ('New page', 'page-add'), ('Rename page', 'page-edit'), ('Delete page', 'page-delete'), ('Export', 'deck-export'),
                    ('Import', 'deck-import')]:
                    yield Button(caption, id=identifier)
            with Horizontal(id='deck-run'):
                yield Button('Show on device', id='deck-activate', variant='success')
                yield Button('Start host', id='deck-host-start')
                yield Button('Stop host', id='deck-host-stop')
                yield Button('Drag and drop ↗', id='deck-graphic-editor')
                yield Button('Delete profile', id='profile-delete')
            yield Static('Choose a slot to edit its name, icon, color and actions.', id='deck-state')
            yield Static('Checking USB status …', id='deck-connection')
            with Grid(id='deck-grid'):
                for index in range(1, key_grid.MAX_KEYS + 1):  # the page's grid shows as many as it has
                    yield Button('', id=f'deck-slot-{index}')
            yield Static('DECK LOG', id='deck-log', classes='panel', markup=False)

    def on_mount(self):
        self.loaded = True
        self.refresh_grid()
        self.set_interval(2, self.refresh_log)

    def refresh_log(self):
        try:
            status = self.app.controller.status()
        except (AttributeError, OSError, ValueError):
            status = None
        if not isinstance(status, dict):
            status = {'connection': 'USB status unavailable', 'device': {}}
        device = status.get('device') if isinstance(status.get('device'), dict) else {}
        if device.get('connected'):
            message = f'● CONNECTED  {device.get("port")}  ·  {device.get("profile", "")} / {device.get("page", "")}'
        else:
            message = f'○ {str(status.get("connection", "Waiting for the panel")).upper()}'
        self.query_one('#deck-connection', Static).update(message)
        path = ROOT / 'host/deck.local.log'
        if path.exists():
            with path.open('rb') as stream:
                stream.seek(max(0, path.stat().st_size - 8000))
                lines = stream.read().decode('utf-8', 'replace').splitlines()[-8:]
            self.query_one('#deck-log', Static).update('TESSERA / USB HOST\n' + '\n'.join(lines))

    def placed_page(self):
        """The page in its own grid, with the pinned keys placed on it as a panel of that grid shows them."""
        profile = self.config['profiles'][self.profile]
        grid = key_grid.grid_of_page(profile, self.page)
        return grid, key_grid.place_profile_page(profile, self.page, grid, deep=False)

    def refresh_grid(self):
        grid, placed = self.placed_page()
        buttons = {b['id']: b for b in placed.buttons}
        pinned = {slot for slot in buttons if placed.stored(slot)[0] == 'pinned'}
        area = self.query_one('#deck-grid', Grid)
        area.styles.grid_size_columns, area.styles.grid_size_rows = grid.cols, grid.rows
        area.styles.height = grid.rows * 5 + grid.rows - 1
        for i in range(1, key_grid.MAX_KEYS + 1):
            item = self.query_one(f'#deck-slot-{i}', Button)
            item.display = i <= grid.keys
            button = buttons.get(i)
            marker = ' ◆' if i in pinned else ''
            item.label = f'{i:02d}{marker}  {button["label"]}\n{len(button.get("actions", []))} actions' if button else f'{i:02d}\n+ Add'
            item.styles.border = ('round', button.get('color', '#35D07F') if button else '#263239')
        self.refresh_log()

    def reload(self):
        """Read profiles.json. commit() saves only over the bytes read here, so a save from another window stays."""
        raw = self.path.read_bytes()
        self.config = config_store.check(raw)
        self.raw = raw

    def show(self, profile, page=None):
        """Select `profile` and `page`, or the first one where it does not exist, in the pickers and the grid."""
        profiles = self.config['profiles']
        self.profile = profile if profile in profiles else next(iter(profiles))
        pages = profiles[self.profile]['pages']
        self.page = page if page in pages else next(iter(pages))
        for identifier, names, value in (('#deck-profile', profiles, self.profile), ('#deck-page', pages, self.page)):
            picker = self.query_one(identifier, Select)
            picker.set_options(options(names))
            picker.value = value
        self.refresh_grid()

    def commit(self, draft, force_backup=False, select=None):
        """Save `draft`, then show `select` (profile, page). False when it was refused; when another window saved
        since the file was read, that file is loaded instead."""
        try:
            validate_config(draft)
            with saving(self.path):
                if self.path.read_bytes() != self.raw:
                    self.reload()
                    self.show(self.profile, self.page)
                    show_status(self, 'Not saved: the profiles were changed in another window. They are loaded again; make the change once more.')
                    return False
                config_store.backup(self.path, force=force_backup)  # the same safety copy the graphical editor keeps
                save_profiles(draft, self.path)
            self.reload()
            self.show(*(select or (self.profile, self.page)))
            show_status(self, 'Saved. The active page updates automatically.')
            return True
        except (ValueError, OSError) as exc:
            show_status(self, 'Not saved: ' + str(exc))
            return False

    def on_select_changed(self, event):
        event.stop()
        value = event.select.value  # the newest one: show() sets each picker twice in a row
        if not self.loaded or value is Select.NULL:
            return
        if event.select.id == 'deck-profile' and value != self.profile:
            self.show(str(value))
        elif event.select.id == 'deck-page' and value != self.page:
            self.page = str(value)
            self.refresh_grid()

    def on_button_pressed(self, event):
        event.stop()
        identifier = event.button.id or ''
        if identifier.startswith('deck-slot-'):
            self.edit_slot(int(identifier.rsplit('-', 1)[-1]))
        elif identifier in self.BUTTONS:
            self.BUTTONS[identifier](self)

    def ask(self, form, saved):
        """Open `form`; `saved` gets its values unless the user cancels."""
        self.app.push_screen(form, lambda values: None if values is None else saved(values))

    def start_host(self):
        with contextlib.suppress(OSError):
            STOPPED_PATH.unlink(missing_ok=True)
        self.app.dispatch('start')

    def stop_host(self):
        with contextlib.suppress(OSError):  # without the file the tray starts the host again, as after a crash
            STOPPED_PATH.write_text('{}', encoding='utf-8')
        self.app.dispatch('stop')

    def show_on_device(self):
        config_store.write_atomic(ROOT / 'host/deck-command.local.json',
                                  json.dumps({'profile': self.profile, 'page': self.page}).encode('utf-8'))
        show_status(self, f'Sent to the device: {self.profile} / {self.page}')

    def edit_slot(self, number):
        _, placed = self.placed_page()
        kind, slot = placed.stored(number) or ('page', number)
        profile, page = self.profile, self.page

        def keys(config):
            data = config['profiles'][profile]
            return data.setdefault('pinned', []) if kind == 'pinned' else data['pages'][page]

        def saved(result):
            draft = copy.deepcopy(self.config)
            target = keys(draft)
            target[:] = [button for button in target if button['id'] != slot]
            if not result.get('delete'):
                target.append(result)
                target.sort(key=lambda button: button['id'])
            self.commit(draft)
        button = next((button for button in keys(self.config) if button['id'] == slot), {'id': slot, 'label': '', 'actions': []})
        self.ask(ButtonEditor(button), saved)

    def add_profile(self):
        def saved(values):
            name = values['name'].strip()
            if not name:
                return
            draft = copy.deepcopy(self.config)
            if name in draft['profiles']:
                show_status(self, 'The profile already exists')
                return
            draft['profiles'][name] = {'match': [], 'pages': {'main': []}}
            self.commit(draft, select=(name, None))
        self.ask(ActionForm('NEW PROFILE', [('name', 'Name', 'text', '', None)]), saved)

    def add_page(self):
        def saved(values):
            name = values['name'].strip()
            if not name:
                return
            draft = copy.deepcopy(self.config)
            profile = draft['profiles'][self.profile]
            if name in profile['pages']:
                show_status(self, 'The page already exists')
                return
            profile['pages'][name] = []
            key_grid.stamp_new_page(profile, name, key_grid.load_last_grid(self.path.with_name(key_grid.LAST_GRID_FILE)))
            self.commit(draft, select=(self.profile, name))
        self.ask(ActionForm('NEW PAGE', [('name', 'Name', 'text', '', None)]), saved)

    def add_template(self):
        try:
            catalog = json.loads((ROOT / 'host/action_packs.json').read_text(encoding='utf-8'))
            templates = {item['name']: item for item in catalog['templates']}
        except (OSError, ValueError, KeyError, TypeError):
            show_status(self, 'Could not read the templates')
            return

        def saved(values):
            template = templates.get(values['template'])
            if template is None:
                return
            draft = copy.deepcopy(self.config)
            name, suffix = template['name'], 2
            while name in draft['profiles']:
                name = f'{template["name"]} {suffix}'
                suffix += 1
            draft['profiles'][name] = copy.deepcopy(template['profile'])
            self.commit(draft, select=(name, None))
        choices = [(f'{name} · {item["description"]}', name) for name, item in templates.items()]
        self.ask(ActionForm('PROFILE TEMPLATES', [('template', 'Template', 'select', next(iter(templates)), choices)],
                            note='Added as a new profile. Existing profiles are kept.'), saved)

    def edit_profile(self):
        def saved(values):
            draft = copy.deepcopy(self.config)
            draft['profiles'][self.profile]['match'] = [name.strip() for name in values['match'].split(',') if name.strip()]
            if values['default']:
                draft['default_profile'] = self.profile
            self.commit(draft)
        match = ', '.join(self.config['profiles'][self.profile].get('match', []))
        self.ask(ActionForm('SMART PROFILE / ACTIVE PROGRAM', [
            ('match', 'Program names, separated by commas', 'text', match, None),
            ('default', 'Use as the default profile', 'bool', self.config.get('default_profile') == self.profile, None)]), saved)

    def rename_page(self):
        original = self.page

        def saved(values):
            name = values['name'].strip()
            if not name:
                return
            draft = copy.deepcopy(self.config)
            profile = draft['profiles'][self.profile]
            if name in profile['pages'] and name != original:
                show_status(self, 'The page already exists')
                return
            # same place: the first page is the one the panel opens
            profile['pages'] = {(name if key == original else key): buttons for key, buttons in profile['pages'].items()}
            key_grid.rename_page_stamp(profile, original, name)
            actions = [*button_actions(profile_buttons(profile))]
            shortcuts = [item for item in (draft.get('panel') or {}).get('shortcuts', []) if isinstance(item, dict)]
            # Rail steps and triggers are checked against the pages of all profiles, as in the graphical editor:
            # they stay while another profile still has a page with the old name.
            if not any(other != self.profile and original in item['pages'] for other, item in draft['profiles'].items()):
                actions += button_actions(item for item in shortcuts if item.get('type') == 'actions')
                for trigger in draft.get('triggers', []):
                    actions += trigger.setdefault('actions', [])
            for action in actions:
                if action.get('type') in ('page', 'folder') and action.get('page') == original:
                    action['page'] = name
            for item in shortcuts:
                if item.get('type', 'page') == 'page' and (item.get('profile'), item.get('page')) == (self.profile, original):
                    item['page'] = name
            self.commit(draft, select=(self.profile, name))
        self.ask(ActionForm('RENAME PAGE', [('name', 'Page name', 'text', original, None)]), saved)

    def delete_profile(self):
        if len(self.config['profiles']) <= 1:
            show_status(self, 'Keep at least one profile')
            return
        draft = copy.deepcopy(self.config)
        del draft['profiles'][self.profile]
        if draft.get('default_profile') == self.profile:
            draft['default_profile'] = next(iter(draft['profiles']))
        try:
            validate_config(draft)
        except ValueError:
            show_status(self, 'Remove actions that point to the profile before deleting it')
            return
        self.commit(draft, force_backup=True, select=(draft.get('default_profile'), None))

    def delete_page(self):
        draft = copy.deepcopy(self.config)
        profile = draft['profiles'][self.profile]
        if len(profile['pages']) <= 1:
            show_status(self, 'Keep at least one page in every profile')
            return
        del profile['pages'][self.page]
        key_grid.drop_page_stamp(profile, self.page)
        self.commit(draft, force_backup=True, select=(self.profile, None))

    def ask_for_file(self, title, use):
        def saved(values):
            try:
                use(Path(values['path']).expanduser())
            except (ValueError, OSError) as exc:
                show_status(self, str(exc))
        self.ask(ActionForm(title, [('path', 'Path to profile file', 'text', '', None)],
                            note='Imported actions become active when you press the buttons. Check the source first.'), saved)

    BUTTONS = {
        'deck-host-start': start_host, 'deck-host-stop': stop_host, 'deck-activate': show_on_device,
        'deck-graphic-editor': lambda self: self.app.action_graphic_editor(),
        'profile-add': add_profile, 'profile-edit': edit_profile, 'profile-delete': delete_profile, 'template-add': add_template,
        'page-add': add_page, 'page-edit': rename_page, 'page-delete': delete_page,
        'deck-import': lambda self: self.ask_for_file(
            'IMPORT', lambda path: self.review_import(config_store.check(path.read_bytes()), path.name)),
        'deck-export': lambda self: self.ask_for_file('EXPORT', self.export)}

    def review_import(self, draft, name):
        """List what in the file runs commands, uses the network or runs by itself, as the graphical editor does.
        It is left out unless the user keeps it."""
        findings = import_review.review(draft)
        if not findings:
            return self.finish_import(draft)
        def chosen(values):
            if values['keep']:
                return self.finish_import(draft)
            safe = import_review.strip_executable(draft)
            if 'plugins' in self.config:  # plugins run code: the ones set up on this PC stay as they are
                safe['plugins'] = copy.deepcopy(self.config['plugins'])
            self.finish_import(safe)
        lines = [f"{item['risk'].upper()}{' (automatic)' if item['automatic'] else ''}: {item['where']} {item['detail']}"
                 for item in findings]
        self.ask(ActionForm('IMPORT / CHECK THE FILE', [
            ('keep', 'Keep these actions? Only if you trust where the file came from.', 'bool', False, None)],
            note=f'{len(findings)} action(s) in {name} run programs, run commands or use the network. '
                 'They are removed unless you keep them.\n\n' + '\n'.join(lines)), chosen)

    def finish_import(self, draft):
        if self.commit(draft, force_backup=True, select=(draft.get('default_profile'), None)):
            show_status(self, 'Imported')

    def export(self, path):
        """Write a copy to share, redacted as in the graphical editor's export: credentials in web requests become
        $(env:NAME), and the calendar address and plugin secrets stay on this PC."""
        if path.exists():
            raise ValueError('Choose a new file name; existing export files are not overwritten')
        shared, names = import_review.redact_secrets(self.config)
        save_profiles(shared, path)
        notes = [f'Left out: {item}.' for item in import_review.export_left_out(self.config)]
        notes += [f'A credential in a web request became $(env:{name}); set that environment variable on the PC '
                  'that imports the file.' for name in names]
        show_status(self, ' '.join(['Exported.', *notes]))


class TesseraApp(App):
    TITLE = 'Tessera'
    CSS = '''
    Screen {background: #0b1114; color: #e9f4ef;}
    #brand {height: 3; padding: 1 2; background: #14211c; color: #92edba;
      text-style: bold;}
    #pages {height: 1fr;}
    TabbedContent ContentSwitcher {background: #0b1114;}
    '''
    BINDINGS = [('q','quit','Quit'), Binding('f8','graphic_editor','Drag and drop')]

    def action_graphic_editor(self):
        subprocess.Popen([str(venv_python(ROOT, True)),
                          str(ROOT / 'host/tessera_app.py'), '--editor'],
                         creationflags=NO_WINDOW)

    def __init__(self, controller=None, profile_path=None):
        self.controller = controller or Controller()
        self.profile_path = profile_path
        super().__init__()

    def compose(self):
        yield Header()
        yield Static('TESSERA  /  18 BUTTONS  /  ONE USB CONNECTION', id='brand')
        with TabbedContent(id='pages'):
            yield DeckPane(self.profile_path)
        yield Footer()

    def dispatch(self, action):
        async def run():
            output = []
            try:
                await asyncio.to_thread(getattr(self.controller, action), emit=output.append)
                self.notify(output[-1] if output else 'Done')
            except Exception as exc:
                self.notify(str(exc), severity='error')
        self.run_worker(run(), exclusive=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--check', action='store_true', help='Synthetic terminal test without USB or actions')
    args = parser.parse_args()
    if args.check:
        from terminal_check import check
        asyncio.run(check())
        return 0
    controller = Controller()
    if not sys.stdin.isatty() or not sys.stdout.isatty():
        print('Open Tessera.cmd in a terminal, or use --check for tests.')
        return 2
    TesseraApp(controller).run()
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
