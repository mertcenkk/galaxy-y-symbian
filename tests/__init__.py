"""Host test package for the s5360 Python MMIO models.

Makes the repository root importable so ``import s5360`` works regardless of
how ``unittest`` discovers this directory.
"""

import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))
