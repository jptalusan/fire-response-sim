"""Check the data folder: `python -m core.check_data`.

Prints every missing file, grouped by what needs it, and every required CSV
with Windows (CRLF) line endings. Exits 1 when an always-required file is
missing or a CSV has CRLF line endings, else 0.
"""

from __future__ import annotations

import sys
from pathlib import Path

import core.config as config
from core.inputs import (
    ALWAYS_REQUIRED,
    EMS_STATS_FILES,
    FIREBEATS_FILES,
    GROWTH_FILES,
    INTERPOLATION_FILES,
    UI_FILES,
)

FEATURE_FILES = {
    "FIREBEATS dispatch policy": FIREBEATS_FILES,
    "INTERPOLATED travel time": tuple(
        f"{folder}/{name}" for folder in ("interpolation_data", "interpolation_fire") for name in INTERPOLATION_FILES
    ),
    "EMS modelling (disable_ems false)": tuple(EMS_STATS_FILES.values()),
    "synthetic incidents": GROWTH_FILES,
}


def first_crlf_line(path: Path) -> int | None:
    """1-based number of the first line ending in \\r\\n, or None."""
    data = path.read_bytes()
    at = data.find(b"\r\n")
    return None if at < 0 else data.count(b"\n", 0, at) + 1


def check(data_dir: Path) -> tuple[list[str], list[str]]:
    """Return (errors, notes). Errors make the check fail."""
    errors: list[str] = []
    notes: list[str] = []
    missing = [name for name in ALWAYS_REQUIRED if not (data_dir / name).is_file()]
    errors += [f"missing (always required): {data_dir / name}" for name in missing]
    for feature, names in FEATURE_FILES.items():
        notes += [f"missing (needed for {feature}): {data_dir / n}" for n in names if not (data_dir / n).is_file()]
    notes += [f"missing (UI map only): {data_dir / n}" for n in UI_FILES if not (data_dir / n).is_file()]

    csvs = [n for names in (ALWAYS_REQUIRED, *FEATURE_FILES.values()) for n in names if n.endswith(".csv")]
    for name in csvs:
        path = data_dir / name
        if path.is_file():
            line = first_crlf_line(path)
            if line is not None:
                errors.append(f"{path}: line {line} ends with CRLF (\\r\\n); convert the file to LF line endings")
    return errors, notes


def main() -> int:
    errors, notes = check(config.DATA_DIR)
    for line in errors:
        print(f"ERROR {line}")
    for line in notes:
        print(f"NOTE  {line}")
    if errors:
        print(f"check_data: {len(errors)} problem(s) in {config.DATA_DIR}")
        return 1
    print(f"check_data: {config.DATA_DIR} has every always-required file")
    return 0


if __name__ == "__main__":
    sys.exit(main())
