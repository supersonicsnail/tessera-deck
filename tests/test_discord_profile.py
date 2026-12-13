"""The single-page Discord profile and its system mixer readouts."""
import json
from unittest.mock import call, patch

from host_support import HostCase, ROOT, deck


class DiscordProfileTests(HostCase):
    def setUp(self):
        super().setUp()
        self.host = self.daemon()
        self.host.profile = 'Discord'

    def test_template_and_defaults_match(self):
        profile = self.host.config['profiles']['Discord']
        self.assertEqual(list(profile['pages']), ['main'])
        catalog = json.loads((ROOT / 'host/action_packs.json').read_text(encoding='utf-8'))
        self.assertEqual(next(t['profile'] for t in catalog['templates'] if t['name'] == 'Discord'), profile)
        linux = json.loads((ROOT / 'host/profiles.default.linux.json').read_text(encoding='utf-8'))
        self.assertEqual(linux['profiles']['Discord'], profile)

    def test_buttons_dispatch_shortcuts_and_separate_audio_targets(self):
        with patch.object(deck, 'send_hotkey') as hotkey, patch.object(deck, 'control_audio') as audio:
            for button in self.host.effective_buttons():
                if button['id'] != 28:
                    for action in button['actions']:
                        self.host.run_action(action)
        self.assertEqual(hotkey.call_args_list, [call('ctrl+shift+m'), call('ctrl+shift+d')])
        self.assertEqual(audio.call_args_list, [call(target, op, None, 5)
                                               for target in ('app:Discord.exe', 'mic', 'speaker')
                                               for op in ('down', 'up')])

    def test_levels_refresh_and_clear_when_a_session_ends(self):
        speaker = {'id': 'speaker', 'level': 51, 'muted': False}
        mic = {'id': 'mic', 'level': 80, 'muted': True}
        for app in ('app:Discord.exe', 'app:discord'):
            with patch.object(deck, 'read_mixer', return_value=[speaker, mic, {'id': app, 'level': 0}]):
                self.host.pc.poll()
            keys = {b['id']: b for b in self.host.current_buttons()}
            self.assertEqual([keys[i]['progress'] for i in (10, 17, 24)], [0, 80, 51])
            self.assertEqual(keys[17]['sub'], 'System muted')
            self.assertEqual(keys[24]['sub'], 'Speaker volume')
        with patch.object(deck, 'read_mixer', return_value=[speaker]):
            self.host.pc.poll()
        for kind in ('discord_volume', 'mic_level'):
            self.assertNotIn('progress', self.host.live_content(kind))
        self.host.profile = 'Chrome'
        with patch.object(deck, 'read_mixer') as mixer, patch.object(deck, 'read_audio', return_value={}):
            self.host.pc.poll()
            mixer.assert_not_called()
