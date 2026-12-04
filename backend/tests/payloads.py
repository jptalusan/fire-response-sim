"""Valid job payloads for tests that submit jobs through /api/jobs."""

from __future__ import annotations


def sim_config(**overrides) -> dict:
    """A run-simulation payload that passes validation on the stub and real data trees."""
    config = {
        "models": {"incident": "historical_incidents", "travelTime": "OSRM", "serviceTime": "ml_based"},
        "date_range": {"start_date": "2024-06-01", "end_date": "2024-06-03"},
        "incident_type": "fire",
        "dispatch_policy": "nearest",
        "station_data": "default_stations",
        "disable_ems": True,
        "seed": 42,
    }
    config.update(overrides)
    return config


def comparison(**new_overrides) -> dict:
    return {"baseline": sim_config(), "newConfig": sim_config(**new_overrides)}
