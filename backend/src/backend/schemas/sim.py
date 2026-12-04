"""Simulation job schemas (queued via /api/jobs).

A job wraps a simulation request. `kind` selects what runs; `payload` carries the
simulation configuration. The payload is enforced: POST /api/jobs parses it into
the models below (unknown fields are rejected) and stores the parsed form, and
the worker parses it again, so documented defaults are the defaults that run.

Two payload shapes:

* kind="run-simulation"  -> payload is a single SimConfig.
* kind="run-comparison"  -> payload is {"baseline": SimConfig, "newConfig": SimConfig}.
"""

from datetime import date, datetime
from typing import Annotated, Any, Literal, Optional

from pydantic import BaseModel, BeforeValidator, ConfigDict, Field, field_validator, model_validator


JobKind = Literal["run-simulation", "run-comparison"]


# --------------------------------------------------------------------------- #
# The simulation config (the contents of `payload`), enforced on submit.
# --------------------------------------------------------------------------- #

_STRICT = ConfigDict(extra="forbid")
MAX_RANGE_DAYS = 366


def _date_part(v: Any) -> Any:
    """A datetime string with a time, such as '2024-06-01T05:00:00.000Z' (what
    the earlier backend accepted), becomes its date part; the date type checks the rest."""
    if isinstance(v, str) and len(v) > 10:
        return datetime.fromisoformat(v).date()
    return v


# A date given as YYYY-MM-DD or as an ISO datetime whose date part is used.
DatePart = Annotated[date, BeforeValidator(_date_part)]


class ApparatusSpec(BaseModel):
    """One apparatus entry on a station."""
    model_config = _STRICT

    type: Literal[
        "Engine", "Truck", "Rescue", "Hazard", "Squad", "FAST",
        "Medic", "Brush", "Boat", "UTV", "REACH",
        "Suppression_Chief", "EMS_Chief",
    ] = Field(
        description="Apparatus type. Fire incidents need an Engine; EMS need a "
        "Medic. Chiefs come in two flavours: Suppression_Chief for structure/"
        "hazmat calls, EMS_Chief for medical dispatches."
    )
    count: int = Field(ge=0, description="How many of this apparatus at the station.")


class StationSpec(BaseModel):
    """A station in a custom layout (used when station_data='custom_stations')."""
    model_config = _STRICT

    id: str = Field(min_length=1, description="Station id, e.g. '0'.")
    name: str = Field(description="Display name, e.g. 'Station 01'.")
    lat: float = Field(ge=-90, le=90, description="Latitude.")
    lon: float = Field(ge=-180, le=180, description="Longitude.")
    apparatus: list[ApparatusSpec] = Field(default_factory=list, description="Apparatus at this station.")
    serviceZone: Optional[str] = Field(default=None, description="Sent by the UI; not used by the simulation.")
    address: Optional[str] = Field(default=None, description="Returned by /api/stations/roster; not used by the simulation.")

    @field_validator("id")
    @classmethod
    def _id_not_blank(cls, v: str) -> str:
        if not v.strip():
            raise ValueError("station id must not be blank")
        return v


class SimModels(BaseModel):
    """Model selections for a run."""
    model_config = _STRICT

    incident: Literal["historical_incidents", "synthetic_incidents"] = Field(
        description="historical_incidents replays real incidents in the date range; "
        "synthetic_incidents generates them."
    )
    travelTime: Literal["OSRM", "ARCGIS", "INTERPOLATED"] = Field(
        default="OSRM", description="Travel-time model (ARCGIS is treated as OSRM)."
    )
    serviceTime: Literal["ml_based", "constant", "empirical_servicetimes"] = Field(
        default="ml_based", description="On-scene service-time model ('constant' is not supported)."
    )

    @field_validator("serviceTime")
    @classmethod
    def _service_time_supported(cls, v: str) -> str:
        if v == "constant":
            raise ValueError("serviceTime 'constant' is not supported by the simulator")
        return v


class DateRange(BaseModel):
    """Date window, at most 366 days long. Each date is YYYY-MM-DD or an ISO
    datetime whose date part is used."""
    model_config = _STRICT

    start_date: DatePart = Field(description="e.g. '2024-06-01' or '2024-06-01T05:00:00.000Z'.")
    end_date: DatePart = Field(description="e.g. '2024-06-03'.")

    @model_validator(mode="after")
    def _ordered_and_bounded(self) -> "DateRange":
        if self.start_date > self.end_date:
            raise ValueError(f"start_date {self.start_date} is after end_date {self.end_date}")
        span = (self.end_date - self.start_date).days
        if span > MAX_RANGE_DAYS:
            raise ValueError(f"date range spans {span} days; the limit is {MAX_RANGE_DAYS}")
        return self


class SimConfig(BaseModel):
    """The simulation configuration — the `payload` for a run-simulation job,
    and each side of a run-comparison job."""
    model_config = _STRICT

    models: SimModels
    date_range: DateRange
    incident_type: Literal["fire", "ems_fire"] = Field(description="Incident set to simulate.")
    dispatch_policy: Optional[Literal["firebeats", "nearest"]] = Field(
        default=None,
        description="Unit selection policy. Omitted or null runs firebeats (as the earlier backend did) "
        "and the job log warns that dispatch_policy is empty.",
    )
    station_data: Literal["default_stations", "custom_stations", "optimized_stations"] = Field(
        default="default_stations", description="Which station layout to use."
    )
    stations: Optional[list[StationSpec]] = Field(
        default=None,
        max_length=500,
        description="Station roster (positions + apparatus). Required for "
        "station_data='custom_stations' or 'optimized_stations'. Omit to use the default roster.",
    )
    disable_ems: bool = Field(
        default=True, description="True = fire-only; false = include EMS/medic operations (needs data/ems_stats/)."
    )
    seed: int = Field(default=42, ge=0, description="Seed for synthetic incident sampling.")

    @property
    def runs_firebeats(self) -> bool:
        """True for 'firebeats' and for an empty dispatch_policy, which defaults to it."""
        return self.dispatch_policy != "nearest"

    @model_validator(mode="after")
    def _stations_consistent(self) -> "SimConfig":
        if self.stations is None:
            if self.station_data != "default_stations":
                raise ValueError(f"station_data '{self.station_data}' requires stations")
            return self
        if not self.stations:
            raise ValueError("stations must not be empty; omit it to use the default roster")
        seen: set[str] = set()
        for s in self.stations:
            if s.id in seen:
                raise ValueError(f"duplicate station id '{s.id}'")
            seen.add(s.id)
        counts = {t: sum(a.count for s in self.stations for a in s.apparatus if a.type == t) for t in ("Engine", "Medic")}
        if counts["Engine"] == 0:
            raise ValueError("stations need at least one Engine")
        if not self.disable_ems and counts["Medic"] == 0:
            raise ValueError("stations need at least one Medic when disable_ems is false")
        last = len(self.stations) - 1
        for i, st in enumerate(self.stations):
            if st.id != str(i):
                raise ValueError(
                    f"station ids must be '0' to '{last}' in order, because the simulator indexes stations "
                    f"by position; position {i} has '{st.id}'"
                )
        return self


class ComparisonPayload(BaseModel):
    """The `payload` for a run-comparison job: baseline vs new configuration."""
    model_config = _STRICT

    baseline: SimConfig = Field(description="Reference config (typically default stations).")
    newConfig: SimConfig = Field(description="Modified config to compare against baseline.")


def parse_payload(kind: str, payload: dict[str, Any]) -> "SimConfig | ComparisonPayload":
    """Parse a job payload by kind; raises pydantic.ValidationError naming the bad field."""
    if kind == "run-comparison":
        return ComparisonPayload.model_validate(payload)
    if kind == "run-simulation":
        return SimConfig.model_validate(payload)
    raise ValueError(f"unknown job kind '{kind}'")


# --------------------------------------------------------------------------- #
# Request / response models actually used by the routes.
# --------------------------------------------------------------------------- #

_EXAMPLE_RUN_SIMULATION = {
    "summary": "Run a single simulation",
    "value": {
        "kind": "run-simulation",
        "payload": {
            "models": {"incident": "historical_incidents", "travelTime": "OSRM", "serviceTime": "ml_based"},
            "date_range": {"start_date": "2024-06-01", "end_date": "2024-06-03"},
            "incident_type": "ems_fire",
            "dispatch_policy": "nearest",
            "station_data": "default_stations",
            "disable_ems": True,
        },
        "priority": 0,
    },
}

_EXAMPLE_RUN_COMPARISON = {
    "summary": "Compare default vs a custom station layout",
    "value": {
        "kind": "run-comparison",
        "payload": {
            "baseline": {
                "models": {"incident": "historical_incidents", "travelTime": "OSRM", "serviceTime": "ml_based"},
                "date_range": {"start_date": "2024-06-01", "end_date": "2024-06-03"},
                "incident_type": "ems_fire",
                "dispatch_policy": "nearest",
                "station_data": "default_stations",
                "disable_ems": True,
            },
            "newConfig": {
                "models": {"incident": "historical_incidents", "travelTime": "OSRM", "serviceTime": "ml_based"},
                "date_range": {"start_date": "2024-06-01", "end_date": "2024-06-03"},
                "incident_type": "ems_fire",
                "dispatch_policy": "nearest",
                "station_data": "custom_stations",
                "disable_ems": True,
                "stations": [
                    {
                        "id": "0",
                        "name": "Station 01",
                        "lat": 36.2293898,
                        "lon": -86.75674762,
                        "apparatus": [{"type": "Engine", "count": 1}, {"type": "Medic", "count": 1}],
                    }
                ],
            },
        },
        "priority": 0,
    },
}


class JobSubmitRequest(BaseModel):
    """Submit a simulation job to the queue.

    - kind="run-simulation": `payload` is a SimConfig.
    - kind="run-comparison": `payload` is {baseline: SimConfig, newConfig: SimConfig}.
    """
    kind: JobKind = Field(default="run-simulation", description="What to run.")
    payload: dict[str, Any] = Field(
        description="Simulation config. SimConfig for run-simulation; "
        "{baseline, newConfig} for run-comparison. See examples."
    )
    priority: int = Field(default=0, ge=0, le=10, description="Higher runs first in the queue.")

    model_config = ConfigDict(
        extra="forbid",
        json_schema_extra={
            "examples": [_EXAMPLE_RUN_SIMULATION["value"], _EXAMPLE_RUN_COMPARISON["value"]]
        },
    )


class JobResponse(BaseModel):
    """A job row. `result` is null until status='done'; `error` is set on 'failed'."""
    id: int = Field(description="Job id.")
    user_id: Optional[int] = Field(description="Owner user id.")
    kind: str = Field(description="run-simulation | run-comparison.")
    status: str = Field(description="pending | running | done | failed.")
    payload: dict[str, Any] | None = Field(description="The submitted config (echoed).")
    result: dict[str, Any] | None = Field(
        description="Simulation output once done. Shape depends on kind "
        "(see SimulationResult / ComparisonResult in the reference)."
    )
    error: Optional[str] = Field(description="Failure reason when status='failed'.")
    attempts: int = Field(description="How many times the worker has attempted this job.")
    created_at: Optional[datetime] = None
    started_at: Optional[datetime] = None
    finished_at: Optional[datetime] = None
    duration_seconds: Optional[float] = Field(
        default=None, description="Wall-clock run time (finished - started); null until terminal."
    )
    queue_position: Optional[int] = Field(
        default=None, description="1-based position in the global pending queue; null unless pending."
    )

    class Config:
        from_attributes = True


class JobProgress(BaseModel):
    """Live progress for a running job, derived from the simulator log."""
    job_id: int
    status: str
    processed: int = Field(description="Incidents reported so far (summed across legs).")
    total: int = Field(description="Total incidents expected (summed across legs).")
    percent: float = Field(description="processed/total * 100.")
    legs: dict[str, Any] = Field(
        description="Per-leg {processed,total}: {'simulation':…} or {'baseline':…, 'newConfig':…}."
    )


class QueueStatus(BaseModel):
    """Snapshot of the queue across all users plus this user's standing."""
    pending_total: int = Field(description="Pending jobs across everyone.")
    running_total: int = Field(description="Running jobs across everyone.")
    your_pending: int = Field(description="Your pending jobs.")
    your_running: int = Field(description="Your running jobs.")
    your_next_position: Optional[int] = Field(
        default=None, description="1-based position of your earliest pending job; null if none."
    )
