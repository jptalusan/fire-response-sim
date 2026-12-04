"""Which data files a run needs. The single source of truth behind data/README.md.

Functions read core.config at call time (not import time), so this module's
lists can be imported before the environment is configured, and tests can point
core.config.DATA_DIR elsewhere.
"""

from __future__ import annotations

import os
from pathlib import Path
from typing import TYPE_CHECKING

if TYPE_CHECKING:
    from backend.schemas.sim import SimConfig

# Apparatus columns of stations_with_apparatus.csv and ResponsePlan.csv, in file
# order. The simulator reads them by position.
APPARATUS_COLUMNS = (
    "Engine_ID", "Truck", "Rescue", "Hazard", "Squad", "FAST", "Medic",
    "Brush", "Boat", "UTV", "REACH", "Suppression_Chief", "EMS_Chief",
)

ALWAYS_REQUIRED = (
    "ResponsePlan.csv",
    "response_time_summary2.csv",
    "stations_with_apparatus.csv",
    "zones.csv",
    "bounds.geojson",
    "beats_shpfile.geojson",
    "incidents_export_apparatus.csv",
    "incidents_export_apparatus_fire.csv",
    "models/fire_incident_gb_model.onnx",
    "models/fire_model_features_mapping.json",
    "models/ems_model/fire_incident_gb_model.onnx",
    "models/ems_model/fire_model_features_mapping.json",
)

# Served to the browser by nginx; a missing one is a warning, not a start-up failure.
UI_FILES = ("stations.csv", "beats_shpfile_merged.geojson")

FIREBEATS_FILES = ("beats.bin",)

INTERPOLATION_FILES = (
    "mean_zone_travel_time_matrix.json",
    "std_zone_travel_time_matrix.json",
    "zone_fire_station_info.json",
)

# Keyed by the simulator option the backend passes each one as.
EMS_STATS_FILES = {
    "HOSPITALS_CSV_PATH": "ems_stats/hospital_locations.csv",
    "EMS_SCENE_TIME_STATS_PATH": "ems_stats/scene_time_by_category.csv",
    "EMS_TRANSPORT_STATS_PATH": "ems_stats/transport_prob_by_category.csv",
    "HOSPITAL_TIME_STATS_PATH": "ems_stats/hospital_turnaround_overall.csv",
    "ZONE_HOSPITAL_PROBS_PATH": "ems_stats/hospital_zone_probs.csv",
    "SCENE_TIME_COUPLING_PARAMS_PATH": "ems_stats/scene_time_model_params.csv",
    "HOSPITAL_TIME_BY_DEST_PATH": "ems_stats/hospital_turnaround_by_dest.csv",
    "MULTI_MEDIC_TRANSPORT_DIST_PATH": "ems_stats/transport_multi_medic_dist.csv",
}

GROWTH_FILES = tuple(
    f"models/growth_poisson_v1/{name}"
    for name in (
        "growth_poisson_v1.pkl", "cell_features_yearly.csv", "cluster_type_marginal.json",
        "clustering_data.csv", "fire_incident_types.json", "grid.geojson",
    )
)


def _data_dir() -> Path:
    import core.config as config

    return config.DATA_DIR


def interpolation_dir(incident_type: str) -> str:
    return "interpolation_fire" if incident_type == "fire" else "interpolation_data"


def required_inputs(config: SimConfig) -> list[Path]:
    """Every data file a run with this config opens."""
    names = list(ALWAYS_REQUIRED)
    if config.runs_firebeats:
        names += FIREBEATS_FILES
    if config.models.travelTime == "INTERPOLATED":
        folder = interpolation_dir(config.incident_type)
        names += [f"{folder}/{name}" for name in INTERPOLATION_FILES]
    if not config.disable_ems:
        names += EMS_STATS_FILES.values()
    if config.models.incident == "synthetic_incidents":
        names += GROWTH_FILES
    data_dir = _data_dir()
    return [data_dir / name for name in names]


def missing_inputs(config: SimConfig) -> list[Path]:
    return [p for p in required_inputs(config) if not p.is_file()]


def _csv_header(path: Path) -> list[str]:
    with open(path, encoding="utf-8-sig", newline="") as f:
        return [c.strip() for c in f.readline().rstrip("\r\n").split(",")]


def startup_missing() -> list[str]:
    """Problems that stop the API and the worker from starting, one message each."""
    import core.config as config

    data_dir = config.DATA_DIR
    problems = [f"missing data file {data_dir / name}" for name in ALWAYS_REQUIRED if not (data_dir / name).is_file()]
    binary = config.SIMULATOR_BINARY
    if not (binary.is_file() and os.access(binary, os.X_OK)):
        problems.append(f"SIMULATOR_BINARY {binary} is not an executable file")
    for name, folder in (("LOGS_DIR", config.LOGS_DIR), ("STORAGE_ROOT", config.STORAGE_ROOT)):
        if not (folder.is_dir() and os.access(folder, os.W_OK)):
            problems.append(f"{name} {folder} is not a writable directory")
    plan = data_dir / "ResponsePlan.csv"
    if plan.is_file():
        header = _csv_header(plan)
        absent = [c for c in APPARATUS_COLUMNS if c not in header]
        if absent:
            problems.append(f"{plan} header is missing apparatus columns {absent}")
    return problems


def missing_ui_files() -> list[Path]:
    data_dir = _data_dir()
    return [data_dir / name for name in UI_FILES if not (data_dir / name).is_file()]


def default_roster_ids() -> list[str]:
    """StationID column of the default roster, in file order."""
    import csv

    path = _data_dir() / "stations_with_apparatus.csv"
    with open(path, encoding="utf-8-sig", newline="") as f:
        return [(row.get("StationID") or "").strip() for row in csv.DictReader(f)]


def stations_outside_bounds_error(config: SimConfig) -> str | None:
    """The simulator refuses a station outside bounds.geojson; say so at submit. None when all are inside."""
    import json

    from shapely.geometry import Point, shape
    from shapely.ops import unary_union

    if config.stations is None:
        return None
    path = _data_dir() / "bounds.geojson"
    area = unary_union([shape(f["geometry"]) for f in json.loads(path.read_text())["features"]])
    outside = [f"'{s.id}' at ({s.lat}, {s.lon})" for s in config.stations if not area.covers(Point(s.lon, s.lat))]
    return f"stations outside {path}: " + ", ".join(outside) if outside else None


def firebeats_roster_error(config: SimConfig) -> str | None:
    """beats.bin indexes stations by position, so FIREBEATS with a custom roster
    needs the default roster's ids in the same order. None when the config is fine."""
    if not config.runs_firebeats or config.stations is None:
        return None
    policy = "dispatch_policy 'firebeats'" if config.dispatch_policy else "an empty dispatch_policy (defaults to 'firebeats')"
    given = [str(s.id).strip() for s in config.stations]
    default = default_roster_ids()
    for i, (a, b) in enumerate(zip(given, default)):
        if a != b:
            return f"{policy} needs the default station roster: ids differ at position {i}"
    if len(given) != len(default):
        return (
            f"{policy} needs the default station roster: "
            f"ids differ at position {min(len(given), len(default))}"
        )
    return None
