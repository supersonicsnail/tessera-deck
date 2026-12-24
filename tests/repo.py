"""The checkout the tests run on. Importing this puts host/ on the import path: import it before the host's modules."""
import json
from pathlib import Path
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'host'))


def default_config():
    """A fresh copy of the bundled default profiles."""
    return json.loads((ROOT / 'host/profiles.default.json').read_text(encoding='utf-8'))


def one_page_config(*keys):
    """The smallest configuration: profile Main with the page First, which has these keys."""
    return {'default_profile': 'Main', 'profiles': {'Main': {'match': [], 'pages': {'First': list(keys)}}}}


def temp_folder(test):
    """A folder that is deleted when the test ends."""
    return Path(test.enterContext(tempfile.TemporaryDirectory()))
