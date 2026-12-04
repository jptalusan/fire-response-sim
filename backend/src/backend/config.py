"""API settings. Paths and OSRM come from core.config; this adds auth and cookie settings."""

import os
from pathlib import Path

import core.config as core
from core.config import ConfigError, _bool, _choice, _int


class Settings:
    DATABASE_URL: str
    SECRET_KEY: str
    MAX_ATTEMPTS: int
    STORAGE_ROOT: str
    # When True, POST /auth/portal-login accepts a bare username and issues a
    # session for it (creating the user on first use). Only for deployments
    # where an upstream portal has already authenticated the caller.
    PORTAL_AUTH_ENABLED: bool
    CORS_ALLOWED_ORIGINS: list[str]
    COOKIE_SAMESITE: str   # "lax", "strict" or "none" (cross-site; requires Secure)
    COOKIE_SECURE: bool    # True for HTTPS-only cookies (required when SameSite=None)


_DEFAULT_DEV_ORIGINS = [
    "http://localhost:3000",  "http://127.0.0.1:3000",
    "http://localhost:5173",  "http://127.0.0.1:5173",
    "http://localhost:8000",  "http://127.0.0.1:8000",
]


def _parse_origins(raw: str | None) -> list[str]:
    """Comma-separated list of allowed CORS origins. Empty/unset -> dev defaults.

    Use the literal string `*` to allow everything (NOT compatible with
    credentialed requests — set ALLOW_CREDENTIALS=false too in that case).
    """
    if not raw:
        return _DEFAULT_DEV_ORIGINS
    return [o.strip() for o in raw.split(",") if o.strip()]


def load_settings() -> Settings:
    """Read the API settings from the environment; raises ConfigError naming a bad variable."""
    s = Settings()
    s.DATABASE_URL = core.DATABASE_URL
    s.SECRET_KEY = os.getenv("SECRET_KEY", "dev-secret-change-me")
    s.MAX_ATTEMPTS = _int("MAX_ATTEMPTS", 5, 1, 100)
    s.STORAGE_ROOT = str(core.STORAGE_ROOT)
    s.PORTAL_AUTH_ENABLED = _bool("PORTAL_AUTH_ENABLED", False)
    s.CORS_ALLOWED_ORIGINS = _parse_origins(os.getenv("CORS_ALLOWED_ORIGINS"))
    s.COOKIE_SAMESITE = _choice("COOKIE_SAMESITE", ("lax", "strict", "none"), "lax")
    s.COOKIE_SECURE = _bool("COOKIE_SECURE", s.COOKIE_SAMESITE == "none")
    if s.COOKIE_SAMESITE == "none" and not s.COOKIE_SECURE:
        raise ConfigError("COOKIE_SAMESITE=none requires COOKIE_SECURE=true")
    return s


settings = load_settings()


def ensure_runtime_dirs() -> None:
    """Create STORAGE_ROOT, LOGS_DIR and the SQLite file's folder if missing.

    The data folder is not created here: it is mounted with the input files.
    Idempotent; safe to call repeatedly.
    """
    targets = [core.STORAGE_ROOT, core.LOGS_DIR]
    if settings.DATABASE_URL.startswith("sqlite:///") and ":memory:" not in settings.DATABASE_URL:
        targets.append(Path(settings.DATABASE_URL.removeprefix("sqlite:///")).parent)
    for d in targets:
        d.mkdir(parents=True, exist_ok=True)
