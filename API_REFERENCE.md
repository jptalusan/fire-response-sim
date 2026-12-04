# FIRE_response API reference

This file covers every endpoint, the login, the job model, and the payload and result shapes for `run-simulation` and `run-comparison`.
The generated OpenAPI cannot show the job payload in full because the request types it as a free-form object, so the payload is described here.
The code in `backend/src` is the source of truth, and this file follows it.

- Base URL: `http://<server>:$BACKEND_PORT` (default `8000`).
- Live docs: `/docs` (Swagger), `/redoc`, and the raw spec at `/api/v1/openapi.json`.
- Login: an HttpOnly cookie set by `POST /auth/login`, or `Authorization: Bearer <access_token>`.
- Starting the backend: see the "Quick start" section of [`README.md`](./README.md).

---

## 1. Concepts

### Login
The session is a JWT that expires after 6 hours.
The browser sends the `auth_token` cookie on every request once you log in.
A client can send the same token as `Authorization: Bearer <access_token>` instead.
Every `/api/` endpoint returns 401 when the session is missing, expired, or names a deleted user.
Treat a 401 as "log in again".

### The job model
Simulations run in the background, so one call does not return results.

```
POST /api/jobs            -> { id, status: "pending", ... }     (returns at once)
        |
        v  a worker claims it
   status: pending -> running -> done | failed
        |
GET /api/jobs/{id}/progress  -> incidents processed / total   (while running)
GET /api/jobs/{id}           -> the job; `result` is filled when status="done"
```

- One job runs at a time across the whole system, whatever the number of workers or users.
- Pending jobs are taken by `priority` (highest first), then by submit time (oldest first).
- The two legs of a comparison run in parallel inside that one job.
- A job that runs longer than `JOB_TIMEOUT_SEC` (default 3600 seconds) is stopped and marked `failed`.
- Before it starts the simulator, the worker checks that the run's data files exist and that OSRM accepts a connection, for every travel-time model.
- Jobs are stored with their payload, result, error, duration and timestamps, so a page refresh loses nothing.
- `attempts` counts how often a worker claimed the job. A failed job is never retried.

### Status lifecycle
| status | meaning | fields set |
|---|---|---|
| `pending` | queued, not started | `queue_position` |
| `running` | the worker is running it | `started_at` |
| `done` | finished | `result`, `finished_at`, `duration_seconds` |
| `failed` | errored, cancelled or timed out | `error`, `finished_at` |

---

## 2. Endpoint summary

| Method | Path | Login | Purpose |
|---|---|---|---|
| GET | `/health` | no | Liveness |
| GET | `/version` | no | Name and version |
| POST | `/auth/register` | no | Create an account |
| POST | `/auth/login` | no | Log in (sets the cookie) |
| POST | `/auth/portal-login` | no | Username-only login, only when `PORTAL_AUTH_ENABLED=true` |
| GET | `/auth/me` | yes | Current user, or a session check |
| POST | `/auth/logout` | no | Clear the cookie |
| POST | `/api/jobs` | yes | Submit a simulation job |
| GET | `/api/jobs` | yes | List your jobs (`?compact=true` leaves out payload and result) |
| GET | `/api/jobs/{id}` | yes | One job, with its result |
| POST | `/api/jobs/{id}/cancel` | yes | Cancel a pending or running job |
| GET | `/api/jobs/{id}/progress` | yes | Live progress |
| GET | `/api/jobs/queue/status` | yes | Queue snapshot |
| POST | `/api/incidents/get-incidents` | yes | Historical incidents (CSV) |
| POST | `/api/incidents/generate-incidents` | yes | Synthetic incidents (CSV) |
| POST | `/api/incidents/process-incidents` | yes | Statistics for an uploaded CSV |
| GET | `/api/stations/get-stations` | yes | List station CSV file names |
| GET | `/api/stations/get-shapes` | yes | List GeoJSON file names |
| GET | `/api/stations/roster` | yes | A station CSV as JSON |

---

## 3. Auth endpoints

### POST /auth/register
Request `{ "username": "alice", "password": "hunter2" }`.

| Parameter | Type | Required | Accepts |
|---|---|---|---|
| `username` | string | **yes** | 3 to 64 characters, unique |
| `password` | string | **yes** | 6 to 128 characters, and at most 72 bytes in UTF-8 |

Response `201 { "id": 1, "username": "alice" }`.
A username that exists returns `409 { "detail": "User already exists" }`.
A field out of range, or a password over 72 bytes, returns `422`.

### POST /auth/login
Request `{ "username": "alice", "password": "hunter2" }`.

| Parameter | Type | Required | Accepts |
|---|---|---|---|
| `username` | string | **yes** | an existing username |
| `password` | string | **yes** | the matching password |

Response `200 { "access_token": "<jwt>", "token_type": "bearer" }`.
It also sets `Set-Cookie: auth_token=...; HttpOnly; Max-Age=21600; SameSite=<COOKIE_SAMESITE>`, with `Secure` when `COOKIE_SECURE=true`.
`COOKIE_SAMESITE` is `lax` by default, and `none` needs `COOKIE_SECURE=true`.
A wrong username or password returns `401 { "detail": "Invalid username/password" }`.

### GET /auth/me
Response `200 { "id": 1, "username": "alice" }`.
A missing or expired session returns `401`.
Call it on app load to choose between the login page and the app.

### POST /auth/logout
Response `200 { "status": "ok" }`, and the cookie is cleared.
It needs no session.
A Bearer client just drops its token.

### POST /auth/portal-login
Username-only login for callers behind a trusted portal that has already checked the user.
It is off by default.
Set `PORTAL_AUTH_ENABLED=true` in the backend environment to turn it on.
While it is off, it returns `404 { "detail": "Not Found" }`, which looks the same as a missing route.

Request:
```json
{ "username": "alice" }
```
| Parameter | Type | Required | Accepts |
|---|---|---|---|
| `username` | string | **yes** | 3 to 64 characters |

When on, it returns `200 { "access_token": "<jwt>", "token_type": "bearer" }` and sets the `auth_token` cookie, as login does.
The first call for a new username creates the user with a random password hash.
Nobody can then use `/auth/login` for that user with a guessed password.
Anyone who can reach the API can log in as anyone while it is on.

---

## 4. Jobs

### POST /api/jobs: submit a simulation

**Request body**
```jsonc
{
  "kind": "run-simulation",   // or "run-comparison"
  "payload": { /* SimConfig (run-simulation) or {baseline, newConfig} (run-comparison) */ },
  "priority": 0               // 0 to 10, higher runs first
}
```

**Response `201`**: a `JobResponse` (see section 5) with `status: "pending"` and `queue_position`.
The stored `payload` is the checked form, with every default filled in and each date cut to `YYYY-MM-DD`.

**Checks at submit**, in this order, each a `422`:

1. The body itself. An unknown top-level field, a bad `kind` or a `priority` outside 0 to 10 gives FastAPI's error list, with `loc` starting at `"body"`.
2. The payload. Every field is checked against the tables below, and an unknown field anywhere is rejected by name. `detail` is a list of errors whose `loc` starts inside the payload, such as `["models", "serviceTime"]` or `["baseline", "stations", 0, "id"]`.
3. The FIREBEATS roster. A FIREBEATS run with a `stations` list needs the default roster's station ids in the same order. `detail` is a string such as `"dispatch_policy 'firebeats' needs the default station roster: ids differ at position 3"`. With no `dispatch_policy` the text starts `"an empty dispatch_policy (defaults to 'firebeats')"`.
4. The data files. A run whose data files are missing returns `detail: "missing data files: <path>, <path>"`, listing every missing file. See `data/README.md` for which files each option needs.
5. The station locations. A station outside `data/bounds.geojson` returns `detail: "stations outside <path>: '<id>' at (<lat>, <lon>)"`, listing every such station.

#### Payload for `run-simulation`: a `SimConfig`
```json
{
  "models": { "incident": "historical_incidents", "travelTime": "OSRM", "serviceTime": "ml_based" },
  "date_range": { "start_date": "2024-06-01", "end_date": "2024-06-03" },
  "incident_type": "fire",
  "dispatch_policy": "nearest",
  "station_data": "default_stations",
  "disable_ems": true
}
```
This is `examples/simulation_fire.json`.
`examples/simulation.json` runs `ems_fire` with `disable_ems: false`.

#### Payload for `run-comparison`
```jsonc
{
  "baseline":  { /* SimConfig, usually default_stations */ },
  "newConfig": { /* SimConfig, the change to evaluate */ }
}
```
Both sides are checked as above.
Both legs run in parallel, and the result holds both legs and a per-metric comparison.

#### Custom stations
Send a `stations` list for `station_data: "custom_stations"` or `"optimized_stations"`.
A `stations` list with `default_stations` replaces the default roster too.
Each station:
```json
{
  "id": "0",
  "name": "Station 01",
  "lat": 36.2293898,
  "lon": -86.75674762,
  "apparatus": [
    { "type": "Engine", "count": 1 },
    { "type": "Medic",  "count": 1 }
  ]
}
```
Apparatus `type` is one of `Engine, Truck, Rescue, Hazard, Squad, FAST, Medic, Brush, Boat, UTV, REACH, Suppression_Chief, EMS_Chief`.
`Chief` is rejected with `422`.

Rules checked at submit:

- `stations` holds 1 to 500 stations. An empty list is rejected; leave the field out to use the default roster.
- Station ids are `"0"`, `"1"`, `"2"` and so on, in list order, because the simulator indexes stations by position. The UI already numbers them this way.
- The stations hold at least one `Engine` in total.
- The stations hold at least one `Medic` in total when `disable_ems` is `false`.
- Every station lies inside `data/bounds.geojson` (submit check 5).

#### Enum reference
| Field | Allowed values |
|---|---|
| `kind` | `run-simulation`, `run-comparison` |
| `models.incident` | `historical_incidents`, `synthetic_incidents` |
| `models.travelTime` | `OSRM`, `ARCGIS`, `INTERPOLATED` |
| `models.serviceTime` | `ml_based`, `empirical_servicetimes` (`constant` is rejected) |
| `incident_type` | `fire`, `ems_fire` |
| `dispatch_policy` | `firebeats`, `nearest`, or left out |
| `station_data` | `default_stations`, `custom_stations`, `optimized_stations` |
| apparatus `type` | `Engine, Truck, Rescue, Hazard, Squad, FAST, Medic, Brush, Boat, UTV, REACH, Suppression_Chief, EMS_Chief` |

#### Parameter dictionary

**`JobSubmitRequest`** (the request body)

| Parameter | Type | Required | Default | Accepts |
|---|---|---|---|---|
| `kind` | string | no | `"run-simulation"` | `run-simulation`, `run-comparison` |
| `payload` | object | **yes** | none | a `SimConfig` for run-simulation, or `{ "baseline": SimConfig, "newConfig": SimConfig }` for run-comparison |
| `priority` | integer | no | `0` | 0 to 10; higher numbers run first |

**`SimConfig`** (the payload of run-simulation, and each side of a comparison)

| Parameter | Type | Required | Default | Accepts |
|---|---|---|---|---|
| `models` | object | **yes** | none | the `models` object below |
| `date_range` | object | **yes** | none | the `date_range` object below |
| `incident_type` | string | **yes** | none | `fire`, `ems_fire` |
| `dispatch_policy` | string or null | no | `null` | `firebeats`, `nearest`. Left out or null runs FIREBEATS, and the job log warns that `dispatch_policy` is empty. |
| `station_data` | string | no | `default_stations` | `default_stations`, `custom_stations`, `optimized_stations` |
| `stations` | array of Station, or null | conditional | `null` | required for `custom_stations` and `optimized_stations`; 1 to 500 stations |
| `disable_ems` | boolean | no | `true` | `true` runs fire only. `false` adds EMS and medic operations and needs the files in `data/ems_stats/`. |
| `seed` | integer | no | `42` | 0 or more. Seeds the synthetic incident draw; historical runs ignore it. |

**`models`**

| Parameter | Type | Required | Default | Accepts |
|---|---|---|---|---|
| `incident` | string | **yes** | none | `historical_incidents` replays real incidents in the range; `synthetic_incidents` draws them with the `growth_v1` model |
| `travelTime` | string | no | `OSRM` | `OSRM`, `ARCGIS` (runs as OSRM), `INTERPOLATED` |
| `serviceTime` | string | no | `ml_based` | `ml_based`, `empirical_servicetimes`. `constant` is rejected because the simulator does not support it. |

**`date_range`**

| Parameter | Type | Required | Default | Accepts |
|---|---|---|---|---|
| `start_date` | string | **yes** | none | `YYYY-MM-DD`, or an ISO 8601 datetime such as `2024-06-01T05:00:00.000Z` |
| `end_date` | string | **yes** | none | same formats; the whole end date is included |

Only the date part of a datetime is used, as written, with no time zone conversion.
`start_date` must not be after `end_date`, and `end_date` must be at most 366 days after `start_date`.

**`Station`** (each item of `stations`)

| Parameter | Type | Required | Default | Accepts |
|---|---|---|---|---|
| `id` | string | **yes** | none | `"0"`, `"1"`, ... in list order |
| `name` | string | **yes** | none | free text, such as `"Station 01"` |
| `lat` | number | **yes** | none | -90 to 90 (the service area is about 35.8 to 36.5) |
| `lon` | number | **yes** | none | -180 to 180 (the service area is about -87.1 to -86.4) |
| `apparatus` | array of Apparatus | no | `[]` | the apparatus entries below |
| `serviceZone` | string or null | no | `null` | sent by the UI; the simulation ignores it |
| `address` | string or null | no | `null` | returned by `/api/stations/roster`; the simulation ignores it |

**`Apparatus`** (each item of a station's `apparatus`)

| Parameter | Type | Required | Default | Accepts |
|---|---|---|---|---|
| `type` | string | **yes** | none | `Engine`, `Truck`, `Rescue`, `Hazard`, `Squad`, `FAST`, `Medic`, `Brush`, `Boat`, `UTV`, `REACH`, `Suppression_Chief`, `EMS_Chief` |
| `count` | integer | **yes** | none | 0 or more |

`Suppression_Chief` serves structure and hazmat calls, and `EMS_Chief` serves medical calls.

### GET /api/jobs
Lists your jobs, newest first, as an array of `JobResponse`.
Pending jobs carry `queue_position`.

| Query param | Type | Default | Accepts |
|---|---|---|---|
| `compact` | bool | `false` | `true` sets every row's `payload` and `result` to `null`. Status, timestamps, duration and queue position stay. Use it for history lists. |

### GET /api/jobs/{id}
Returns one `JobResponse`.
`result` holds the full simulation output once `status="done"`, and `error` explains a `failed` job.
A job that does not exist or is not yours returns `404 { "detail": "Job not found" }`.

### POST /api/jobs/{id}/cancel
Cancels a pending or running job you own.
It returns `202` with:
```jsonc
{
  "result": "cancelled_pending",   // or "cancel_requested" or "already_terminal"
  "job":    { /* the current JobResponse */ }
}
```

| Outcome | When | Effect |
|---|---|---|
| `cancelled_pending` | the job was `pending` | It turns `failed` at once with `error="Cancelled by user before it started."` |
| `cancel_requested` | the job was `running` | A flag is set. The worker checks it every `CANCEL_POLL_SEC` (default 2 seconds), kills the simulator, and marks the job `failed` with `error="Cancelled by user."` |
| `already_terminal` | the job was `done` or `failed` | Nothing changes. The status code is still `202`. |

A job that does not exist or is not yours returns `404`, so a caller cannot tell the two apart.

### GET /api/jobs/{id}/progress
```jsonc
{
  "job_id": 42, "status": "running",
  "processed": 470, "total": 810, "percent": 58.0,
  "legs": { "simulation": { "processed": 470, "total": 810 } }
  // a comparison has "legs": { "baseline": {...}, "newConfig": {...} }
}
```
`processed` counts incidents the simulator has reported, which fills early.
`total` stays `0` until the run has built its incidents.
`status` is the source of truth for completion.
A job that does not exist or is not yours returns `404`.

### GET /api/jobs/queue/status
```jsonc
{ "pending_total": 2, "running_total": 1, "your_pending": 1, "your_running": 0, "your_next_position": 1 }
```
`your_next_position` is the 1-based place of your earliest pending job in the global queue, or `null` when you have none.

---

## 5. Schemas

### JobResponse
```jsonc
{
  "id": 42,
  "user_id": 1,
  "kind": "run-simulation",
  "status": "done",
  "payload": { /* the checked SimConfig or {baseline, newConfig}, with defaults filled in */ },
  "result":  { /* SimulationResult or ComparisonResult, see below; null until done */ },
  "error":   null,                 // a string when failed
  "attempts": 1,
  "created_at":  "2026-05-26T20:18:00",
  "started_at":  "2026-05-26T20:18:59",
  "finished_at": "2026-05-26T20:19:37",
  "duration_seconds": 38.16,       // finished_at - started_at; null until terminal
  "queue_position": null           // 1-based while pending, else null
}
```
Timestamps are UTC.

### SimulationResult
This is the `result` of run-simulation, and each leg of a comparison.
```jsonc
{
  "status": "success",
  "total_incidents": 810,
  "average_response_time": 264.06,          // seconds, travel time of the first unit to arrive
  "coverage_percent": 72.84,                // incidents reached within 320 seconds
  "P90_continuous": 446.2,                  // seconds
  "unmatched_incidents": 0,
  "station_report": [
    { "Station 01": {
        "travel_time_mean": 218.4,
        "travel_time_p90": 365.1,
        "incident_count": 23,
        "travel_times": [225.1, 185.3],              // per incident, seconds
        "incident_locations": [[36.24, -86.75]],     // [lat, lon]
        "total_service_time": 41230.0,               // seconds
        "service_times": [1800.0, 2100.5]            // per incident, seconds
    } }
    // one object per station that responded, keyed by station name
  ],
  "vehicle_report": [
    { "Engine": { "travel_time_mean": 240.2, "travel_time_p90": 420.0, "incident_count": 700 } }
    // one object per apparatus type that was dispatched
  ],
  "average_response_time_per_incident_type": [
    { "Medical": { "average_travel_time": 252.4, "travel_time_p90": 430.1, "incident_count": 640 } }
    // the 10 most frequent incident types
  ],
  "duration_seconds": 38.16                 // run-simulation only; a comparison has it at the top level
}
```
`unmatched_incidents` counts incidents that a unit was sent to but that were still open when the run ended.
They count toward `total_incidents`, `average_response_time`, `coverage_percent` and `P90_continuous`.
They are left out of `station_report` and the per-type figures, and the job log warns about them.
Values in `travel_times`, `incident_locations` and `service_times` can be `null`.

### ComparisonResult
This is the `result` of run-comparison.
```jsonc
{
  "status": "success",
  "baseline":  { /* SimulationResult */ },
  "newConfig": { /* SimulationResult */ },
  "duration_seconds": 75.4,
  "comparison": {
    "overall_metrics": {
      "average_response_time": { "baseline": 266.05, "new": 261.27, "difference": -4.78, "percent_change": -1.8, "improved": true },
      "coverage_percent":      { "baseline": 72.1, "new": 74.2, "difference": 2.1, "percent_change": 2.91, "improved": true },
      "p90_response_time":     { "baseline": 450.2, "new": 446.2, "difference": -4.0, "percent_change": -0.89, "improved": true }
    },
    "station_comparison": [
      { "station_id": "Station 01", "station_name": "Station 01",
        "total_incidents": { "baseline": 24, "new": 24, "difference": 0 },
        "average_travel_time": { "baseline": 239.3, "new": 234.1, "difference": -5.2, "improved": true },
        "p90_travel_time": { "baseline": 365.1, "new": 360.0, "difference": -5.1, "improved": true },
        "status": "existing_station" }   // or "new_station" or "removed_station"
    ],
    "incident_type_comparison": [
      { "incident_type": "Medical",
        "incident_count": { "baseline": 640, "new": 640, "difference": 0 },
        "average_travel_time": { "baseline": 252.4, "new": 248.1,
                                 "difference": -4.3, "percent_change": -1.7, "improved": true } }
    ],
    "improvements": {
      "response_time_improved": true, "coverage_improved": true, "p90_improved": true,
      "stations_with_better_response": 27, "stations_with_worse_response": 8,
      "new_stations_added": 0, "stations_removed": 0
    },
    "summary": {
      "overall_assessment": "improved",   // or "mixed" or "degraded"
      "key_findings": [ "Average response time improved by 4.78 seconds (1.8%)" ]
    }
  }
}
```
Stations are matched by name, so `station_id` and `station_name` both hold the name.
A station value is `null` where one side has no figure for it.
The job fails when either leg fails, so a `done` comparison always has two good legs.

### Failed job errors
A failed job is `200` on `GET /api/jobs/{id}` with `status: "failed"` and an `error` string.

| Cause | `error` |
|---|---|
| The simulator exited with a non-zero code | `<leg>: simulator exited with code <rc>; stderr tail: ...; sim.log tail (<path>): ...` |
| Another failure inside a run, such as no incidents in the range | `<leg>: <ExceptionType>: <message>` |
| A data file went missing after submit | `FileNotFoundError: missing data files: <paths>` |
| OSRM refused the connection | `ConnectionError: OSRM unreachable at <host>:<port>: ...` |
| The run took longer than `JOB_TIMEOUT_SEC` | `Job exceeded the 3600s limit and was cancelled after <n> incidents were processed. ...` |
| Cancelled while pending, or while running | `Cancelled by user before it started.`, or `Cancelled by user.` |
| The worker got SIGTERM | `worker stopped (SIGTERM)` |
| The worker restarted during the run | `worker restarted while job was running` |
| No live worker finished it in time | `Orphaned: no live worker (exceeded max run age); reaped to unblock the queue.` |

`<leg>` is `job_<id>` for a single run, and `baseline` or `newConfig` for a comparison.
When both legs of a comparison fail, both messages are joined with `; `.
A simulator killed by a signal adds ` (signal <n>)` after the code.

| Simulator exit code | Meaning |
|---|---|
| 2 | A setting or an input file is wrong. The `FATAL:` line in the stderr tail names the setting, or the file and line. |
| 3 | OSRM failed, or the simulation failed after it started. The `FATAL:` line has the cause. |

---

## 6. Incidents

The request bodies of these endpoints accept extra fields and ignore them.

### POST /api/incidents/get-incidents: historical incidents as CSV
```json
{ "model_id": "historical_incidents",
  "filters": { "date_range": { "start": "2024-06-01", "end": "2024-06-03" },
               "incident_type": "ems_fire" } }
```
| Parameter | Type | Required | Accepts |
|---|---|---|---|
| `model_id` (or `modelId`) | string | **yes** | `historical_incidents` only |
| `filters.date_range` (or `dateRange`) | object | **yes** | `start` and `end`; `start_date`/`end_date` and `startDate`/`endDate` also work |
| `filters.date_range.start` | string | **yes** | `YYYY-MM-DD`, or an ISO 8601 datetime whose date part is used |
| `filters.date_range.end` | string | **yes** | same formats; the whole end date is included |
| `filters.incident_type` (or `incidentType`) | string | **yes** | `fire`, `ems_fire` |

**Response**: `text/csv`, the rows of the source export that fall in the range, with `datetime` written as `YYYY-MM-DD HH:MM:SS`.
The source is `data/incidents_export_apparatus.csv` for `ems_fire` and `data/incidents_export_apparatus_fire.csv` for `fire`, and the CSV keeps its columns.

Errors:

- A bad `model_id`, a missing or malformed date, `start` after `end`, or a bad `incident_type` returns `422`.
- A range with no incidents returns `400 { "detail": "No incidents found in date range <start> to <end>" }`.
- A missing source export returns `500 { "detail": "historical incidents source <path> does not exist" }`.

### POST /api/incidents/generate-incidents: synthetic incidents as CSV
```json
{ "date_range": { "start": "2024-06-01", "end": "2024-06-03" },
  "incident_type": "ems_fire", "model": "growth_v1", "seed": 42 }
```
| Parameter | Type | Required | Default | Accepts |
|---|---|---|---|---|
| `date_range` (or `dateRange`) | object | **yes** | none | `start` and `end`, with the same aliases and formats as get-incidents |
| `incident_type` (or `incidentType`) | string | no | `fire` | `fire`, `ems_fire` |
| `model` (or `modelName`) | string | no | `growth_v1` | `growth_v1`, `legacy` |
| `seed` | integer | no | `42` | any integer; the same seed gives the same incidents |

**Response**: `text/csv` with the columns `incident_id,lat,lon,incident_type,incident_level,datetime,category`.
Datetimes are `YYYY-MM-DD HH:MM:SS`.
Each result is cached per model, incident type, dates and seed.
A `synthetic_incidents` job uses `growth_v1` and the same cache, so this endpoint with the job's dates, type and seed previews the job's incidents.
A malformed date or `start` after `end` returns `422`.

### POST /api/incidents/process-incidents: statistics
**Request**: a raw CSV body with `Content-Type: text/csv`.

| Input | Type | Required | Accepts |
|---|---|---|---|
| body | CSV text | **yes** | a header with `incident_type` and `datetime`; other columns are ignored |

Each `datetime` must be ISO 8601, such as `2024-06-01 05:00:00` or `2024-06-01T05:00:00`.

**Response**:
```json
{ "status": "success", "total_incidents": 810,
  "incident_counts": { "Medical": 640, "Building fire": 22 },
  "average_time_between_incidents_minutes": 5.34 }
```
The average is `0.0` for a single row.

Errors, all `400` with a `detail` string:

| Problem | `detail` |
|---|---|
| A body of only whitespace | `No CSV data provided` |
| A CSV pandas cannot parse, such as some rows wider than the header | `CSV could not be parsed: <pandas message with the line>` |
| Every row one field wider than the header | `CSV rows have more fields than the header has columns` |
| A required column missing | `CSV is missing required column '<column>'` |
| A blank `incident_type` or `datetime` cell | `column '<column>' is blank in data row <n>` |
| A `datetime` that is not ISO 8601 | `column 'datetime' has unparseable value '<value>' in data row <n>` |

Data rows count from 1 after the header, and blank lines are skipped.
A missing body returns `422`.

---

## 7. Stations and shapes

### GET /api/stations/get-stations
Lists the `stations*.csv` files in the data folder, sorted.
`{ "stations": ["stations.csv", "stations_with_apparatus.csv"] }`

### GET /api/stations/get-shapes
Lists the `.geojson` files in the data folder, sorted.
`{ "shapes": ["beats_shpfile.geojson", "beats_shpfile_merged.geojson", "bounds.geojson"] }`

Both return `500` naming the folder when the data folder does not exist.

### GET /api/stations/roster
Returns a station CSV as JSON, close to the shape `POST /api/jobs` takes in `payload.stations`.

| Query param | Type | Default | Accepts |
|---|---|---|---|
| `file` | string | `stations_with_apparatus.csv` | a file name in the data folder that starts with `stations` and ends in `.csv`, with no `/` or `\` |

**Response**:
```json
{
  "file": "stations_with_apparatus.csv",
  "count": 40,
  "stations": [
    { "id": "0", "name": "Station 01", "address": "...",
      "lat": 36.2293898, "lon": -86.75674762,
      "apparatus": [
        { "type": "Engine", "count": 1 },
        { "type": "Rescue", "count": 1 },
        { "type": "Medic",  "count": 1 }
      ] }
  ]
}
```

- The CSV needs the columns `StationID, Stations, lat, lon, Address` and the 13 apparatus columns `Engine_ID, Truck, Rescue, Hazard, Squad, FAST, Medic, Brush, Boat, UTV, REACH, Suppression_Chief, EMS_Chief`.
- The `Engine_ID` column becomes `type: "Engine"`. The other columns keep their names, including `Suppression_Chief` and `EMS_Chief`.
- Apparatus with a count of 0 or a blank cell are left out.
- A blank `lat` or `lon` becomes `null`.
- The stations can be sent back unchanged as `payload.stations`.

Errors:

- A file name that breaks the rule above returns `400`.
- A file that is not in the data folder returns `404 { "detail": "roster file not found: <file>" }`.
- Missing columns return `500 { "detail": "roster <file> missing columns [...]" }`, naming them.
- A non-numeric coordinate or a non-integer apparatus count returns `500`, naming the cell.

---

## 8. System

`GET /health` returns `{ "status": "ok" }`.
`GET /version` returns `{ "name": "fire_response", "version": "0.1.0" }`.

---

## 9. Errors

| Code | When | Body |
|---|---|---|
| 401 | missing, expired or bad session, or a deleted user | `{ "detail": "Missing authorization header or auth cookie" }`, `"Token expired"`, `"Invalid token"` or `"User no longer exists"` |
| 401 | wrong login | `{ "detail": "Invalid username/password" }` |
| 404 | job missing or not yours, roster file missing, or portal login off | `{ "detail": "Job not found" }`, `"roster file not found: <file>"` or `"Not Found"` |
| 409 | username taken | `{ "detail": "User already exists" }` |
| 422 | request checks: bad value, missing field, unknown job payload field, missing body | `{ "detail": [ { "type": "...", "loc": [...], "msg": "...", "input": ... } ] }` |
| 422 | job submit: FIREBEATS with a non-default roster, missing data files, or a station outside the bounds | `{ "detail": "<reason>" }` |
| 400 | bad roster file name, bad `process-incidents` CSV, or no historical incidents in the range | `{ "detail": "..." }` |
| 500 | data folder missing, historical source export missing, or a malformed roster CSV | `{ "detail": "..." }` |

A failed job is not an HTTP error.
`GET /api/jobs/{id}` returns `200` with `status: "failed"` and an `error` string, as section 5 lists.

---

## 10. End-to-end example (cURL)

```bash
BASE=http://localhost:${BACKEND_PORT:-8000}

# 1. create an account, then log in and store the cookie
curl -s -X POST $BASE/auth/register \
  -H 'Content-Type: application/json' \
  -d '{"username":"alice","password":"hunter2"}'
curl -s -c cookies.txt -X POST $BASE/auth/login \
  -H 'Content-Type: application/json' \
  -d '{"username":"alice","password":"hunter2"}'

# 2. submit a fire-only run-simulation job
JID=$(curl -s -b cookies.txt -X POST $BASE/api/jobs \
  -H 'Content-Type: application/json' \
  -d '{"kind":"run-simulation","payload":{
        "models":{"incident":"historical_incidents","travelTime":"OSRM","serviceTime":"ml_based"},
        "date_range":{"start_date":"2024-06-01","end_date":"2024-06-03"},
        "incident_type":"fire","dispatch_policy":"nearest",
        "station_data":"default_stations","disable_ems":true}}' \
  | python3 -c 'import sys,json;print(json.load(sys.stdin)["id"])')

# 3. check progress, then fetch the result
curl -s -b cookies.txt $BASE/api/jobs/$JID/progress
curl -s -b cookies.txt $BASE/api/jobs/$JID      # status -> done, result filled
```

From the repository folder, `-d @examples/simulation_fire.json` sends the same job.

---

## 11. Typical frontend sequence

```
GET  /auth/me                          -> logged in? else show login
GET  /api/stations/get-stations        -> fill dropdowns
GET  /api/stations/get-shapes
GET  /api/stations/roster              -> default roster to edit
POST /api/incidents/get-incidents      -> preview incidents on the map
POST /api/jobs {kind, payload}         -> job id
loop GET /api/jobs/{id}/progress       -> progress bar
     GET /api/jobs/{id}                -> until status is done or failed, then show result or error
GET  /api/jobs + /api/jobs/queue/status   -> history and queue badge (background poll)
```
