"""One log format and one level (LOG_LEVEL) for the API, the worker and uvicorn."""

import logging
import sys

import core.config as config

LOG_FORMAT = "%(asctime)s %(levelname)s %(name)s - %(message)s"
_UVICORN_LOGGERS = ("uvicorn", "uvicorn.error", "uvicorn.access")


def setup_logging() -> None:
    """Send every log line to stderr in LOG_FORMAT at LOG_LEVEL. Idempotent.

    uvicorn's own handlers are removed so its lines go through the root handler
    in the same format. Per-request access lines are debug-only noise, so
    uvicorn.access stays at WARNING unless LOG_LEVEL=debug.
    """
    root = logging.getLogger()
    for handler in list(root.handlers):
        root.removeHandler(handler)
    handler = logging.StreamHandler(sys.stderr)
    handler.setFormatter(logging.Formatter(LOG_FORMAT))
    root.addHandler(handler)
    root.setLevel(config.LOG_LEVEL.upper())

    for name in _UVICORN_LOGGERS:
        logger = logging.getLogger(name)
        logger.handlers.clear()
        logger.propagate = True
        logger.setLevel(logging.NOTSET)
    logging.getLogger("uvicorn.access").setLevel(
        logging.DEBUG if config.LOG_LEVEL == "debug" else logging.WARNING
    )
