"""The one place paths, OSRM settings and the log level come from.

Every value is read from the environment at import. A missing or malformed
required value stops start-up with an error naming the variable, so a
misconfigured container fails at once instead of on the first job.
"""

import math
import os
from pathlib import Path

import dotenv

# Local runs may keep settings in a .env file; inside docker compose the
# variables arrive through env_file and this finds nothing to load.
dotenv.load_dotenv()

LOG_LEVELS = ("debug", "info", "warning", "error")


class ConfigError(RuntimeError):
    """An environment variable is missing or malformed."""


def _require(name: str) -> str:
    value = os.environ.get(name, "").strip()
    if not value:
        raise ConfigError(f"{name} is not set")
    return value


def _require_path(name: str) -> Path:
    return Path(_require(name))


def _parse_int(name: str, raw: str, lo: int, hi: int) -> int:
    try:
        value = int(raw)
    except ValueError:
        value = None
    if value is None or not lo <= value <= hi:
        raise ConfigError(f"{name} must be an integer in [{lo}, {hi}], got '{raw}'")
    return value


def _require_int(name: str, lo: int, hi: int) -> int:
    return _parse_int(name, _require(name), lo, hi)


def _int(name: str, default: int, lo: int, hi: int) -> int:
    raw = os.environ.get(name, "").strip()
    return _parse_int(name, raw, lo, hi) if raw else default


def positive_float(name: str, default: float) -> float:
    raw = os.environ.get(name, "").strip()
    if not raw:
        return default
    try:
        value = float(raw)
    except ValueError:
        value = math.nan
    if not (math.isfinite(value) and value > 0):
        raise ConfigError(f"{name} must be a number > 0, got '{raw}'")
    return value


def _choice(name: str, options: tuple[str, ...], default: str) -> str:
    raw = os.environ.get(name, "").strip().lower() or default
    if raw not in options:
        raise ConfigError(f"{name} must be one of {list(options)}, got '{raw}'")
    return raw


_TRUE = ("1", "true", "yes", "on")
_FALSE = ("0", "false", "no", "off")


def _bool(name: str, default: bool) -> bool:
    raw = os.environ.get(name, "").strip().lower()
    if not raw:
        return default
    if raw in _TRUE:
        return True
    if raw in _FALSE:
        return False
    raise ConfigError(f"{name} must be one of {list(_TRUE + _FALSE)}, got '{raw}'")


DATA_DIR = _require_path("DATA_DIR")
LOGS_DIR = _require_path("LOGS_DIR")
STORAGE_ROOT = _require_path("STORAGE_ROOT")
SIMULATOR_BINARY = _require_path("SIMULATOR_BINARY")
DATABASE_URL = _require("DATABASE_URL")
OSRM_HOST = _require("OSRM_HOST")
OSRM_PORT = _require_int("OSRM_PORT", 1, 65535)
LOG_LEVEL = _choice("LOG_LEVEL", LOG_LEVELS, "info")

# Unused; listed under README known issues.
ADMINER_PORT = os.getenv("ADMINER_PORT", 9090)
API_PORT = os.getenv("API_PORT", 8050)
