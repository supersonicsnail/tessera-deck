"""Check the screenshot comparison without starting firmware or replacing any baselines."""
from contextlib import redirect_stdout, redirect_stderr
from io import StringIO
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

from PIL import Image

if sys.platform == 'linux':
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
    import vp_shots


@unittest.skipUnless(sys.platform == 'linux', 'virtual panel runs on Linux')
class BaselineTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.golden = Path(temp.name) / 'golden'
        self.golden.mkdir()
        self.out = Path(temp.name) / 'out'
        self.image = Image.new('RGB', (4, 4), 'blue')

    def compare(self):
        with patch.object(vp_shots.vp, 'VirtualPanel') as panel, \
                patch.object(vp_shots, 'scenes', return_value=[('deck', 'Deck')]), redirect_stdout(StringIO()):
            panel.return_value.__enter__.return_value.screenshot.return_value = self.image
            return vp_shots.main([str(self.out), '--golden', str(self.golden)])

    def test_only_a_complete_matching_set_passes(self):
        self.assertEqual(self.compare(), 1)
        self.image.save(self.golden / 'deck.png')
        self.assertEqual(self.compare(), 0)
        self.image.save(self.golden / 'old.png')
        self.assertEqual(self.compare(), 1)

    def test_comparison_cannot_clear_its_own_baselines(self):
        self.out = self.golden
        (self.golden / vp_shots.MARKER).touch()
        self.image.save(self.golden / 'deck.png')
        with redirect_stderr(StringIO()), self.assertRaises(SystemExit):
            self.compare()
        self.assertTrue((self.golden / 'deck.png').exists())
