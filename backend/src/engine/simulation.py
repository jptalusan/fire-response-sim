"""Run one simulation: build the incidents and stations inputs, call the C++
simulator, and summarize its reports."""

import asyncio
import csv
import hashlib
import io
import json
import logging
import os
import signal
from datetime import date
from pathlib import Path
from typing import Callable

import pandas as pd

import core.config as constants
from backend.schemas.sim import SimConfig
from core.inputs import EMS_STATS_FILES, interpolation_dir
from engine.incidents import end_exclusive
from engine.results import calculate_average_response_times_by_incident_type, summarize_station_report_as_json

logger = logging.getLogger(__name__)

# Part of every cached incidents file name. Bump it when a change alters what
# a cached file would contain, so old files are not reused.
CACHE_VERSION = 3

# Lines of stderr and sim.log quoted in a failed job's error.
ERROR_TAIL_LINES = 20


def atomic_write(path: Path, write: Callable[[Path], None]) -> None:
    """Call write(tmp) on a temp file beside path, then rename it onto path, so
    a reader never sees a partial file. The temp file is removed on failure."""
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(f".{path.name}.{os.getpid()}.tmp")
    try:
        write(tmp)
        os.replace(tmp, path)
    finally:
        tmp.unlink(missing_ok=True)


def get_or_create_historical_incidents(start_date: date, end_date: date, incident_type: str = "fire", data_dir=None) -> str:
    """Path of the historical incidents CSV for the date range, created from the
    source export on first use. The range includes the whole end date.

    Raises FileNotFoundError naming the source export when it is missing, and
    ValueError when the range holds no incidents.
    """
    if data_dir is None:
        data_dir = constants.DATA_DIR

    query_hash = hashlib.md5(f"historical_incidents_{start_date}_{end_date}".encode()).hexdigest()
    query_filename = f"historical_{start_date}_{end_date}_v{CACHE_VERSION}_{query_hash[:8]}.csv"
    query_path = data_dir / "incidents" / "historical" / incident_type / "query" / query_filename
    if query_path.exists():
        logger.debug("Using cached historical incidents %s", query_path)
        return str(query_path)

    if incident_type == "ems_fire":
        source_file = data_dir / "incidents_export_apparatus.csv"
    else:
        source_file = data_dir / "incidents_export_apparatus_fire.csv"
    if not source_file.is_file():
        raise FileNotFoundError(f"historical incidents source {source_file} does not exist")

    df = pd.read_csv(source_file)
    df['datetime'] = pd.to_datetime(df['datetime'])
    start_dt = pd.to_datetime(start_date)
    end_dt = end_exclusive(end_date)
    filtered_df = df[(df['datetime'] >= start_dt) & (df['datetime'] < end_dt)].copy()
    if filtered_df.empty:
        raise ValueError(f"No incidents found in date range {start_date} to {end_date}")

    filtered_df['datetime'] = filtered_df['datetime'].dt.strftime('%Y-%m-%d %H:%M:%S')
    atomic_write(query_path, lambda p: filtered_df.to_csv(p, index=False))
    logger.debug("Created %s with %d incidents", query_path, len(filtered_df))
    return str(query_path)


def synthetic_cache_path(model: str, incident_type: str, seed: int, start: date, end: date, data_dir=None) -> Path:
    """Where the synthetic incidents for these inputs are cached. Shared by the
    simulation and the generate-incidents route, so both see the same file."""
    if data_dir is None:
        data_dir = constants.DATA_DIR
    key = f"synthetic_incidents_{model}_{incident_type}_{start}_{end}_seed{seed}_v{CACHE_VERSION}"
    query_hash = hashlib.md5(key.encode()).hexdigest()
    name = f"synthetic_{model}_{start}_{end}_seed{seed}_v{CACHE_VERSION}_{query_hash[:8]}.csv"
    return data_dir / "incidents" / "synthetic" / incident_type / "query" / name


SYNTHETIC_CSV_COLUMNS = ["incident_id", "lat", "lon", "incident_type", "incident_level", "datetime", "category"]


def incidents_csv_text(df: pd.DataFrame) -> str:
    """RFC-4180 CSV, so incident_type values that contain commas (e.g. "Public
    service assistance, other") are quoted rather than spilling into extra
    columns, which the simulator would misparse."""
    buf = io.StringIO()
    writer = csv.writer(buf, lineterminator="\n")
    writer.writerow(SYNTHETIC_CSV_COLUMNS)
    for incident in df.to_dict("records"):
        writer.writerow([incident[c] for c in SYNTHETIC_CSV_COLUMNS])
    return buf.getvalue()


def _create_synthetic_incidents(config: SimConfig, data_dir) -> str:
    """Path of the growth_v1 synthetic incidents CSV for this config, generated
    on first use. Raises ValueError when the generator produces no incidents."""
    start, end = config.date_range.start_date, config.date_range.end_date
    query_path = synthetic_cache_path("growth_v1", config.incident_type, config.seed, start, end, data_dir)
    if query_path.exists():
        logger.debug("Using cached synthetic incidents %s", query_path)
        return str(query_path)

    # growth_v1 (the Poisson rate model) is the default synthetic generator,
    # matching the /generate-incidents endpoint default.
    import numpy as np

    from engine.incidents_variants import (
        predict_incidents as predict_incidents_growth_v1,
        remap_categories,
        sanitize_incident_types,
    )
    df = predict_incidents_growth_v1(str(start), str(end), seed=config.seed, incident_type=config.incident_type)
    if df.empty:
        raise ValueError(f"synthetic generator produced 0 incidents for {start}..{end}")
    # Sanitize incident_type FIRST so the keys line up with the historical
    # convention (' -  ' in place of comma); then remap categories using that
    # aligned key, replacing the generator's placeholder 'Major' / 'Unknown'
    # with the real ResponsePlan Enum (e.g. 'Nine', 'ThreeF').
    df = remap_categories(sanitize_incident_types(df)).copy()
    # growth_v1 has no incident_level; assign one to match the CSV schema.
    # Datetimes are 'YYYY-MM-DD HH:MM:SS' (no fractional seconds): the C++
    # simulator's datetime parser rejects anything longer.
    rng = np.random.default_rng(config.seed)
    df["incident_level"] = rng.choice(["Low", "Moderate", "High"], size=len(df), p=[0.4, 0.4, 0.2])
    df["datetime"] = pd.to_datetime(df["datetime"]).dt.strftime("%Y-%m-%d %H:%M:%S")
    text = incidents_csv_text(df)
    atomic_write(query_path, lambda p: p.write_text(text))
    logger.debug("Generated %d synthetic incidents into %s", len(df), query_path)
    return str(query_path)


def _count_incidents(path: str) -> int:
    """Data rows in an incidents CSV (quoted newlines counted correctly)."""
    with open(path, newline="") as f:
        return max(sum(1 for _ in csv.reader(f)) - 1, 0)


def _tail(text: str, n: int = ERROR_TAIL_LINES) -> str:
    lines = text.strip().splitlines()[-n:]
    return " | ".join(lines) if lines else "(empty)"


def _file_tail(path: Path) -> str:
    try:
        return _tail(path.read_text(errors="replace"))
    except FileNotFoundError:
        return "(no file)"


def _kill_process_group(process) -> None:
    """Kill the simulator and anything it started (it leads its own session)."""
    try:
        os.killpg(process.pid, signal.SIGKILL)
    except ProcessLookupError:
        pass


def create_stations_csv_from_payload(stations_data, output_path):
    """
    Create a stations_with_apparatus.csv file from the payload stations data
    
    Args:
        stations_data: List of station dictionaries from the payload
        output_path: Path where to save the CSV file
    """
    # Column names of stations_with_apparatus.csv (must match ResponsePlan.csv
    # headers exactly, otherwise the C++ simulator's per-station apparatus
    # inventory column-index lookup silently reads zeros).
    apparatus_types = [
        'Engine_ID', 'Truck', 'Rescue', 'Hazard', 'Squad', 'FAST', 'Medic',
        'Brush', 'Boat', 'UTV', 'REACH',
        'Suppression_Chief', 'EMS_Chief',
    ]
    # Payload uses friendlier names in a couple of cases (e.g. 'Engine' →
    # 'Engine_ID'). Kept minimal: chiefs already flow through as-is because
    # the schema Literal is authoritative.
    payload_to_column = {'Engine': 'Engine_ID'}

    rows = []
    for station in stations_data:
        # Initialize apparatus counts to empty
        apparatus_counts = {app_type: '' for app_type in apparatus_types}

        # Fill in the apparatus counts from the payload
        for apparatus in station.get('apparatus', []):
            app_type = apparatus['type']
            count = apparatus['count']
            col = payload_to_column.get(app_type, app_type)
            if col not in apparatus_counts:
                raise ValueError(f"station {station['id']!r}: apparatus type {app_type!r} has no simulator column")
            apparatus_counts[col] = count
        
        # Create row for CSV
        row = {
            'StationID': station['id'],
            'Stations': station['name'],
            'lat': station['lat'],
            'lon': station['lon'],
            'Address': f"User Station {station['id']}",  # Generic address for user-defined stations
            **apparatus_counts
        }
        rows.append(row)
    
    # Create DataFrame and save to CSV
    df = pd.DataFrame(rows)
    # Ensure columns are in the right order
    columns = ['StationID', 'Stations', 'lat', 'lon', 'Address'] + apparatus_types
    df = df[columns]
    df.to_csv(output_path, index=False)
    logger.debug("Wrote %d stations to %s", len(rows), output_path)


async def run_simulation_internal(config: SimConfig, data_dir, logs_dir, models_dir, config_name="simulation"):
    """Run one simulation for a validated config and return its result dict.

    Returns {"status": "success", ...metrics} or {"status": "error", "error": text}.
    A non-zero simulator exit gives the exit code and the tails of stderr and
    sim.log; any other failure gives "<ExceptionType>: <message>".
    """
    try:
        # Per-run stations file under this run's logs_dir, so concurrent runs
        # don't collide.
        user_stations_path = logs_dir / "user_stations.csv"
        if config.stations:
            create_stations_csv_from_payload([s.model_dump() for s in config.stations], user_stations_path)
        apparatus_path = user_stations_path if config.stations else data_dir / "stations_with_apparatus.csv"

        if config.dispatch_policy is None:
            logger.warning("%s: dispatch_policy is empty; defaulting to FIREBEATS", config_name)
        incident_type = config.incident_type
        if config.models.incident == "historical_incidents":
            incidents_path = await asyncio.to_thread(
                get_or_create_historical_incidents,
                config.date_range.start_date, config.date_range.end_date, incident_type, data_dir,
            )
        else:
            incidents_path = await asyncio.to_thread(_create_synthetic_incidents, config, data_dir)

        total_incidents_count = _count_incidents(incidents_path)
        if total_incidents_count == 0:
            raise ValueError(f"{incidents_path} holds 0 incidents")
        # Progress readers compute processed / total from this file.
        progress = json.dumps({"total": total_incidents_count, "config_name": config_name})
        atomic_write(logs_dir / "progress.json", lambda p: p.write_text(progress))

        model_subdir = models_dir if incident_type == "fire" else models_dir / "ems_model"
        interp = data_dir / interpolation_dir(incident_type)
        flags = {
            "BASE_OSRM_URL": f"http://{constants.OSRM_HOST}:{constants.OSRM_PORT}",
            "DISPATCH_POLICY": "FIREBEATS" if config.runs_firebeats else "NEAREST",
            "FIRE_MODEL_TYPE": {"ml_based": "ML", "empirical_servicetimes": "HISTORICAL"}[config.models.serviceTime],
            "MODEL_PATH": model_subdir / "fire_incident_gb_model.onnx",
            "FEATURES_PATH": model_subdir / "fire_model_features_mapping.json",
            "TRAVEL_TIME_MODEL_TYPE": "OSRM" if config.models.travelTime == "ARCGIS" else config.models.travelTime,
            "INCIDENTS_CSV_PATH": incidents_path,
            "APPARATUS_CSV_PATH": apparatus_path,
            "BOUNDS_GEOJSON_PATH": data_dir / "bounds.geojson",
            "RESPONSE_PLAN_CSV_PATH": data_dir / "ResponsePlan.csv",
            "RESOLUTION_STATS_CSV_PATH": data_dir / "response_time_summary2.csv",
            "MEAN_MATRIX_PATH": interp / "mean_zone_travel_time_matrix.json",
            "STD_MATRIX_PATH": interp / "std_zone_travel_time_matrix.json",
            "ZONE_INFO_PATH": interp / "zone_fire_station_info.json",
            "REPORT_CSV_PATH": logs_dir / "incident_report.csv",
            "STATION_REPORT_CSV_PATH": logs_dir / "station_report.csv",
            "EMS_TRANSPORT_REPORT_PATH": logs_dir / "ems_transport_report.csv",
            "FIREBEATS_MATRIX_PATH": constants.DATA_DIR / "beats.bin",
            "ZONE_MAP_PATH": data_dir / "zones.csv",
            "BEATS_SHAPEFILE_PATH": data_dir / "beats_shpfile.geojson",
            "RANDOM_SEED": 42,
            "INCIDENT_MODEL_TYPE": "EMPIRICAL",
            "DISABLE_EMS": "true" if config.disable_ems else "false",
            "LOG_LEVEL": constants.LOG_LEVEL,
            "LOGS_PATH": logs_dir / "sim.log",
        }
        if not config.disable_ems:
            flags.update({key: data_dir / rel for key, rel in EMS_STATS_FILES.items()})
        command = [str(constants.SIMULATOR_BINARY)] + [f"--{k}={v}" for k, v in flags.items()]
        logger.info("%s: starting simulator with %d incidents", config_name, total_incidents_count)
        logger.debug("%s: command %s", config_name, " ".join(command))

        with open(logs_dir / "stdout.log", "wb") as stdout_file:
            process = await asyncio.create_subprocess_exec(
                *command,
                stdout=stdout_file,
                stderr=asyncio.subprocess.PIPE,
                cwd=str(logs_dir),
                start_new_session=True,
            )
            try:
                _, stderr = await process.communicate()
            except asyncio.CancelledError:
                # Timeout, user cancel or SIGTERM: kill the simulator's process
                # group so it doesn't keep running (and hogging OSRM) orphaned.
                _kill_process_group(process)
                await process.wait()
                raise
        stderr_text = stderr.decode(errors="replace")
        rc = process.returncode
        if rc != 0:
            sig = f" (signal {-rc})" if rc < 0 else ""
            error = (
                f"simulator exited with code {rc}{sig}; stderr tail: {_tail(stderr_text)}; "
                f"sim.log tail ({flags['LOGS_PATH']}): {_file_tail(flags['LOGS_PATH'])}"
            )
            logger.error("%s: %s", config_name, error)
            return {"status": "error", "error": error}
        if stderr_text.strip():
            logger.debug("%s: simulator stderr: %s", config_name, stderr_text)

        station_report_path, report_path = str(flags["STATION_REPORT_CSV_PATH"]), str(flags["REPORT_CSV_PATH"])
        (station_report, total_incidents, average_response_time, coverage_percent, vehicle_json,
         P90_continuous) = await asyncio.to_thread(summarize_station_report_as_json, station_report_path, report_path)
        average_response_time_per_incident_type, unmatched_incidents = await asyncio.to_thread(
            calculate_average_response_times_by_incident_type, station_report_path, report_path, incidents_path
        )
        logger.info("%s: simulation completed with %s incidents", config_name, total_incidents)

        return {
            "status": "success",
            "total_incidents": total_incidents,
            "station_report": station_report,
            "average_response_time": float(average_response_time),
            "coverage_percent": coverage_percent,
            "vehicle_report": vehicle_json,
            "average_response_time_per_incident_type": average_response_time_per_incident_type,
            "P90_continuous": float(P90_continuous),
            "unmatched_incidents": unmatched_incidents,
        }
    except Exception as e:
        logger.exception("%s: simulation failed", config_name)
        return {"status": "error", "error": f"{type(e).__name__}: {e}"}


def calculate_comparison_stats(baseline_result, new_result):
    """
    Calculate comparative statistics between baseline and new configuration.
    
    Returns detailed comparison metrics including improvements and differences.
    """
    comparison = {
        "overall_metrics": {},
        "station_comparison": [],
        "incident_type_comparison": [],
        "improvements": {},
        "summary": {}
    }
    
    # Overall metrics comparison
    baseline_avg_response = baseline_result.get('average_response_time', 0)
    new_avg_response = new_result.get('average_response_time', 0)
    baseline_coverage = baseline_result.get('coverage_percent', 0)
    new_coverage = new_result.get('coverage_percent', 0)
    baseline_p90 = baseline_result.get('P90_continuous', 0)
    new_p90 = new_result.get('P90_continuous', 0)
    
    comparison["overall_metrics"] = {
        "average_response_time": {
            "baseline": round(baseline_avg_response, 2),
            "new": round(new_avg_response, 2),
            "difference": round(new_avg_response - baseline_avg_response, 2),
            "percent_change": round(((new_avg_response - baseline_avg_response) / baseline_avg_response * 100), 2) if baseline_avg_response > 0 else 0,
            "improved": new_avg_response < baseline_avg_response
        },
        "coverage_percent": {
            "baseline": round(baseline_coverage, 2),
            "new": round(new_coverage, 2),
            "difference": round(new_coverage - baseline_coverage, 2),
            "percent_change": round(((new_coverage - baseline_coverage) / baseline_coverage * 100), 2) if baseline_coverage > 0 else 0,
            "improved": new_coverage > baseline_coverage
        },
        "p90_response_time": {
            "baseline": round(baseline_p90, 2),
            "new": round(new_p90, 2),
            "difference": round(new_p90 - baseline_p90, 2),
            "percent_change": round(((new_p90 - baseline_p90) / baseline_p90 * 100), 2) if baseline_p90 > 0 else 0,
            "improved": new_p90 < baseline_p90
        }
    }
    
    # Station-level comparison
    baseline_stations = baseline_result.get('station_report', [])
    new_stations = new_result.get('station_report', [])
    
    # Create lookup dictionaries - station_report is a list of dicts with station name as key
    baseline_station_dict = {}
    for station_dict in baseline_stations:
        for station_name, station_data in station_dict.items():
            baseline_station_dict[station_name] = station_data
    
    new_station_dict = {}
    for station_dict in new_stations:
        for station_name, station_data in station_dict.items():
            new_station_dict[station_name] = station_data
    
    all_station_names = set(baseline_station_dict.keys()) | set(new_station_dict.keys())
    
    for station_name in sorted(all_station_names):
        baseline_station = baseline_station_dict.get(station_name, {})
        new_station = new_station_dict.get(station_name, {})
        
        baseline_incidents = baseline_station.get('incident_count', 0)
        new_incidents = new_station.get('incident_count', 0)
        baseline_avg = baseline_station.get('travel_time_mean', 0)
        new_avg = new_station.get('travel_time_mean', 0)
        baseline_p90 = baseline_station.get('travel_time_p90', 0)
        new_p90 = new_station.get('travel_time_p90', 0)
        
        station_comparison = {
            "station_id": station_name,
            "station_name": station_name,
            "total_incidents": {
                "baseline": baseline_incidents,
                "new": new_incidents,
                "difference": new_incidents - baseline_incidents
            },
            "average_travel_time": {
                "baseline": round(baseline_avg, 2) if baseline_avg else None,
                "new": round(new_avg, 2) if new_avg else None,
                "difference": round(new_avg - baseline_avg, 2) if (baseline_avg and new_avg) else None,
                "improved": new_avg < baseline_avg if (baseline_avg and new_avg) else None
            },
            "p90_travel_time": {
                "baseline": round(baseline_p90, 2) if baseline_p90 else None,
                "new": round(new_p90, 2) if new_p90 else None,
                "difference": round(new_p90 - baseline_p90, 2) if (baseline_p90 and new_p90) else None,
                "improved": new_p90 < baseline_p90 if (baseline_p90 and new_p90) else None
            },
            "status": "new_station" if station_name not in baseline_station_dict else (
                "removed_station" if station_name not in new_station_dict else "existing_station"
            )
        }
        comparison["station_comparison"].append(station_comparison)
    
    # Incident type comparison - it's a list of dicts
    baseline_incident_types_list = baseline_result.get('average_response_time_per_incident_type', [])
    new_incident_types_list = new_result.get('average_response_time_per_incident_type', [])
    
    # Convert to dictionaries for easier lookup
    baseline_incident_types = {}
    for item in baseline_incident_types_list:
        for incident_type, data in item.items():
            baseline_incident_types[incident_type] = data
    
    new_incident_types = {}
    for item in new_incident_types_list:
        for incident_type, data in item.items():
            new_incident_types[incident_type] = data
    
    all_incident_types = set(baseline_incident_types.keys()) | set(new_incident_types.keys())
    
    for incident_type in sorted(all_incident_types):
        baseline_data = baseline_incident_types.get(incident_type, {})
        new_data = new_incident_types.get(incident_type, {})
        
        baseline_time = baseline_data.get('average_travel_time', 0)
        new_time = new_data.get('average_travel_time', 0)
        baseline_count = baseline_data.get('incident_count', 0)
        new_count = new_data.get('incident_count', 0)
        
        incident_comparison = {
            "incident_type": incident_type,
            "incident_count": {
                "baseline": baseline_count,
                "new": new_count,
                "difference": new_count - baseline_count
            },
            "average_travel_time": {
                "baseline": round(baseline_time, 2) if baseline_time else None,
                "new": round(new_time, 2) if new_time else None,
                "difference": round(new_time - baseline_time, 2) if (baseline_time and new_time) else None,
                "percent_change": round(((new_time - baseline_time) / baseline_time * 100), 2) if baseline_time > 0 else None,
                "improved": new_time < baseline_time if (baseline_time and new_time) else None
            }
        }
        comparison["incident_type_comparison"].append(incident_comparison)
    
    # Calculate improvements summary
    improvements = {
        "response_time_improved": new_avg_response < baseline_avg_response,
        "coverage_improved": new_coverage > baseline_coverage,
        "p90_improved": new_p90 < baseline_p90,
        "stations_with_better_response": sum(1 for s in comparison["station_comparison"] 
                                             if s["average_travel_time"].get("improved")),
        "stations_with_worse_response": sum(1 for s in comparison["station_comparison"] 
                                            if not s["average_travel_time"].get("improved")),
        "new_stations_added": sum(1 for s in comparison["station_comparison"] if s["status"] == "new_station"),
        "stations_removed": sum(1 for s in comparison["station_comparison"] if s["status"] == "removed_station")
    }
    comparison["improvements"] = improvements
    
    # Summary text
    summary = {
        "overall_assessment": "improved" if (improvements["response_time_improved"] and improvements["coverage_improved"]) else 
                             "mixed" if (improvements["response_time_improved"] or improvements["coverage_improved"]) else 
                             "degraded",
        "key_findings": []
    }
    
    if improvements["response_time_improved"]:
        summary["key_findings"].append(f"Average response time improved by {abs(comparison['overall_metrics']['average_response_time']['difference']):.2f} seconds ({abs(comparison['overall_metrics']['average_response_time']['percent_change']):.1f}%)")
    else:
        summary["key_findings"].append(f"Average response time increased by {abs(comparison['overall_metrics']['average_response_time']['difference']):.2f} seconds ({abs(comparison['overall_metrics']['average_response_time']['percent_change']):.1f}%)")
    
    if improvements["coverage_improved"]:
        summary["key_findings"].append(f"Coverage improved by {comparison['overall_metrics']['coverage_percent']['difference']:.2f} percentage points")
    else:
        summary["key_findings"].append(f"Coverage decreased by {abs(comparison['overall_metrics']['coverage_percent']['difference']):.2f} percentage points")
    
    if improvements["new_stations_added"] > 0:
        summary["key_findings"].append(f"{improvements['new_stations_added']} new station(s) added")
    
    if improvements["stations_removed"] > 0:
        summary["key_findings"].append(f"{improvements['stations_removed']} station(s) removed")
    
    comparison["summary"] = summary
    
    return comparison