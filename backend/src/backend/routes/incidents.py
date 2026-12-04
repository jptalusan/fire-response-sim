"""Incidents endpoints: query historical, process uploaded, generate synthetic."""

import io
import logging
from pathlib import Path

import numpy as np
import pandas as pd
from fastapi import APIRouter, Body, Depends, HTTPException
from fastapi.responses import Response

import core.config as constants
from backend.schemas.incidents import (
    GenerateIncidentsRequest,
    GetIncidentsRequest,
    ProcessIncidentsResponse,
)
from backend.services.auth import get_current_user
from engine.incidents import predict_incidents_with_types_and_coordinates
from engine.incidents_variants import (
    predict_incidents as predict_incidents_growth_v1,
    remap_categories,
    sanitize_incident_types,
)
from engine.simulation import (
    atomic_write,
    get_or_create_historical_incidents,
    incidents_csv_text,
    synthetic_cache_path,
)

router = APIRouter()
logger = logging.getLogger(__name__)
DATA_DIR = constants.DATA_DIR

# Columns /process-incidents reads from an uploaded CSV.
UPLOAD_COLUMNS = ("incident_type", "datetime")


@router.post("/get-incidents")
def get_incidents(payload: GetIncidentsRequest, _user: int = Depends(get_current_user)) -> Response:
    if payload.model_id != "historical_incidents":
        raise HTTPException(status_code=400, detail="Only historical_incidents model is supported")

    date_range = payload.filters.date_range
    incident_type = payload.filters.incident_type
    try:
        query_path = get_or_create_historical_incidents(date_range.start, date_range.end, incident_type, DATA_DIR)
    except FileNotFoundError as e:
        logger.error("get-incidents: %s", e)
        raise HTTPException(status_code=500, detail=str(e)) from e
    except ValueError as e:
        raise HTTPException(status_code=400, detail=str(e)) from e
    csv_content = Path(query_path).read_text()
    return Response(content=csv_content, media_type="text/csv")


@router.post("/process-incidents", response_model=ProcessIncidentsResponse)
def process_incidents(
    csv_data: str = Body(..., media_type="text/csv"),
    _user: int = Depends(get_current_user),
):
    if not csv_data.strip():
        raise HTTPException(status_code=400, detail="No CSV data provided")
    try:
        df = pd.read_csv(io.StringIO(csv_data))
    except pd.errors.ParserError as e:
        raise HTTPException(status_code=400, detail=f"CSV could not be parsed: {str(e).strip()}") from e
    if not isinstance(df.index, pd.RangeIndex):
        # pandas turns the first column into the index when every row has one field more than the header.
        raise HTTPException(status_code=400, detail="CSV rows have more fields than the header has columns")
    for column in UPLOAD_COLUMNS:
        if column not in df.columns:
            raise HTTPException(status_code=400, detail=f"CSV is missing required column '{column}'")
    # Rows are counted from 1 after the header; pandas skips blank lines, so file line numbers would drift.
    for column in ("incident_type", "datetime"):
        blank = df[column].isna() | (df[column].astype(str).str.strip() == "")
        if blank.any():
            raise HTTPException(status_code=400, detail=f"column '{column}' is blank in data row {blank.idxmax() + 1}")
    # ISO 8601 only (the simulator reads YYYY-MM-DD HH:MM:SS); each value is parsed on its own terms.
    try:
        parsed = pd.to_datetime(df["datetime"], errors="coerce", format="ISO8601")
    except ValueError as e:
        raise HTTPException(status_code=400, detail=f"column 'datetime' could not be parsed: {e}") from e
    if parsed.isna().any():
        row = parsed.isna().idxmax()
        raise HTTPException(
            status_code=400,
            detail=f"column 'datetime' has unparseable value '{df.at[row, 'datetime']}' in data row {row + 1}",
        )
    incident_counts = df["incident_type"].value_counts().to_dict()
    df["datetime"] = parsed
    df = df.sort_values("datetime")
    deltas = df["datetime"].diff().dt.total_seconds() / 60.0
    deltas = deltas.dropna()
    avg = float(deltas.mean()) if len(deltas) else 0.0
    return {
        "status": "success",
        "incident_counts": incident_counts,
        "average_time_between_incidents_minutes": avg,
        "total_incidents": len(df),
    }


@router.post("/generate-incidents")
def generate_incidents(
    payload: GenerateIncidentsRequest,
    _user: int = Depends(get_current_user),
) -> Response:
    start_date, end_date = payload.date_range.start, payload.date_range.end
    incident_type = payload.incident_type
    model_name = payload.model
    seed = payload.seed
    query_path = synthetic_cache_path(model_name, incident_type, seed, start_date, end_date, DATA_DIR)

    if query_path.exists():
        csv_content = query_path.read_text()
        return Response(content=csv_content, media_type="text/csv")

    if model_name == "growth_v1":
        df = predict_incidents_growth_v1(str(start_date), str(end_date), seed=seed, incident_type=incident_type)
        if not df.empty:
            rng = np.random.default_rng(seed)
            df = df.copy()
            df["incident_level"] = rng.choice(["Low", "Moderate", "High"], size=len(df), p=[0.4, 0.4, 0.2])
        predicted = df
    else:
        predicted = predict_incidents_with_types_and_coordinates(
            str(start_date), str(end_date), incident_type=incident_type, seed=seed
        )

    # Sanitize incident_type FIRST so the keys line up with the historical
    # convention (' -  ' in place of comma); then remap categories using that
    # aligned key, replacing the generator's placeholder 'Major' / 'Unknown'
    # with the real ResponsePlan Enum (e.g. 'Nine', 'ThreeF').
    predicted = sanitize_incident_types(predicted)
    predicted = remap_categories(predicted)

    # The C++ simulator's datetime parser only accepts 'YYYY-MM-DD HH:MM:SS'.
    # Strip any fractional seconds before serialising; nanosecond timestamps
    # like '2027-01-01 00:03:47.463952217' otherwise fall through the parser
    # and the row mis-aligns from there.
    if not predicted.empty and "datetime" in predicted.columns:
        predicted = predicted.copy()
        predicted["datetime"] = pd.to_datetime(predicted["datetime"]).dt.strftime("%Y-%m-%d %H:%M:%S")

    csv_content = incidents_csv_text(predicted)
    atomic_write(query_path, lambda p: p.write_text(csv_content))
    return Response(content=csv_content, media_type="text/csv")
