"""Paths to the compiler under test and the corresponding firmware SDK."""
import os
from pathlib import Path
import sys

REPO = Path(__file__).resolve().parents[1]
HERE = REPO / "compiler"
ROOT = Path(os.environ.get("SOLAROS_FIRMWARE_PROJECT_DIR", REPO.parent / "solar_os")).resolve()
sys.path.append(str(ROOT / "tests"))
sys.path.insert(0, str(HERE))
