"""Makes `python -m unittest tests.test_editor`, run from the repository root, find the shared modules (repo, fakes,
host_support, ...) that `discover -s tests` finds by itself."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
