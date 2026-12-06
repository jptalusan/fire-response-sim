# FIRE_response

FIRE_response runs a fire response simulator as a web service.
One `docker-compose.yml` and one `.env` file build and run four services.

| Service | What it does | Port |
|---|---|---|
| `web` | The React UI, served by nginx. It forwards `/api/`, `/auth/` and `/health` to the backend. | `WEB_PORT` |
| `backend` | The FastAPI API. It stores users and jobs in SQLite. | `BACKEND_PORT` |
| `worker` | Runs queued jobs with the C++ simulator, which uses ONNX Runtime and OSRM. | none |
| `osrm` | The OSRM routing server with the road network built in. | `OSRM_HOST_PORT`, on 127.0.0.1 only |

```
browser ──> web (nginx) ──> backend ──> SQLite (storage/)
                               │
                            worker ──> fire_simulator ──> osrm
                               │
                         data/ (inputs), logs/ (per-job output)
```

The backend and the worker share one image built on Rocky Linux 8.10, so it matches a RHEL 8.10 host.
The simulator in that image is built from source against ONNX Runtime 1.22.1 and a static Boost 1.89.

This README is the quick start.
The [Full setup](https://github.com/jptalusan/fire-response-sim/wiki/Full-setup) wiki page explains each step and adds production settings, operations and troubleshooting.

## Requirements

- RHEL 8.10 on x86_64, registered with Red Hat so `dnf` can install packages. Rocky Linux 8.10 needs no registration.
- 4 CPUs and 16 GB of RAM for the Tennessee OSRM build. Bigger regions need more.
- 30 GB of free disk. A full build on a fresh Rocky 8.10 machine used 15 GB, operating system included.
- Internet access during the build
- The data bundle `fire_response_data.zip` and its download link, from the maintainer (see `data/README.md`)

## Quick start

Run these on the server as a user with `sudo`, one block at a time.

1. Install git, unzip, openssl and Docker. `--allowerasing` removes podman, buildah and runc.

```bash
sudo dnf install -y dnf-plugins-core git unzip openssl
sudo dnf config-manager --add-repo https://download.docker.com/linux/rhel/docker-ce.repo
sudo dnf install -y --allowerasing docker-ce docker-ce-cli containerd.io docker-buildx-plugin docker-compose-plugin
```

2. Check the addresses your server uses before Docker starts.
Docker gives its networks addresses in `172.17.0.0/16` to `172.31.0.0/16` and in `192.168.0.0/16`, and once it starts it cuts connections that come from those ranges, SSH included.

```bash
echo "$SSH_CLIENT"   # the first field is the address you connect from, empty on the console
ip -4 route          # the networks the server reaches
```

If any of those addresses is in those ranges, give Docker a range your network does not use. Otherwise skip this block.

```bash
sudo mkdir -p /etc/docker
echo '{"default-address-pools": [{"base": "10.200.0.0/16", "size": 24}]}' | sudo tee /etc/docker/daemon.json
```

3. Start Docker, and open the UI and API ports when firewalld runs.

```bash
sudo systemctl enable --now docker
if systemctl is-active --quiet firewalld; then
  sudo firewall-cmd --permanent --add-port=8081/tcp --add-port=8000/tcp
  sudo firewall-cmd --reload
fi
```

4. Get the code and the data, and write the settings.
For a Dropbox link, change `dl=0` at its end to `dl=1`, or curl saves the preview page instead of the file.
The checksum step prints nothing when every file is intact.

```bash
git clone https://github.com/jptalusan/fire-response-sim.git
cd fire-response-sim
curl -fL -o fire_response_data.zip '<link from the maintainer>'
unzip -q fire_response_data.zip
(cd data && sha256sum -c SHA256SUMS --quiet)
cp .env.example .env
echo "SECRET_KEY=$(openssl rand -hex 32)" >> .env
```

5. Build, check the data and start. The first build takes about 15 minutes.
`core.check_data` lists every missing data file. It exits 1 when a required file is missing or a required CSV has Windows line endings.

```bash
sudo docker compose build
sudo docker compose run --rm --no-deps backend python -m core.check_data
sudo docker compose up -d --wait
```

## Test

Run these from the `fire-response-sim` folder.

```bash
curl -fsS http://localhost:8000/health    # prints {"status":"ok"}
sudo scripts/smoke_test.sh                # prints "All checks passed", then removes its copy
```

`scripts/smoke_test.sh` starts a second copy of the stack on ports 18000, 18081 and 18085.
It checks every service and runs `fire` and `ems_fire` simulations, and removes the copy when every check passes.
Then open `http://<server>:8081` in a browser, register a user and run a simulation, or run one through the API below.

## Using the API

The API is at `http://<server>:8000` (your `BACKEND_PORT`), and the UI forwards `/api/` and `/auth/` to it.
Every `/api/` call needs a login, sent as the cookie that `POST /auth/login` sets or as `Authorization: Bearer <access_token>` from its answer.
`API_REFERENCE.md` describes every endpoint, field and result, and `http://<server>:8000/docs` shows the live schema.

From the repository folder:

```bash
B=http://localhost:8000
curl -X POST $B/auth/register -H 'Content-Type: application/json' -d '{"username":"alice","password":"hunter2"}'
curl -c cookies.txt -X POST $B/auth/login -H 'Content-Type: application/json' -d '{"username":"alice","password":"hunter2"}'
JOB=$(curl -s -b cookies.txt -X POST $B/api/jobs -H 'Content-Type: application/json' \
  -d @examples/simulation_fire.json | grep -o '"id":[0-9]*' | cut -d: -f2)
curl -b cookies.txt $B/api/jobs/$JOB/progress   # incidents processed so far
curl -b cookies.txt $B/api/jobs/$JOB            # the job's "status" turns "done" and "result" fills in
```

This is `examples/simulation_fire.json`:

```json
{
  "kind": "run-simulation",
  "payload": {
    "models": {"incident": "historical_incidents", "travelTime": "OSRM", "serviceTime": "ml_based"},
    "date_range": {"start_date": "2024-06-01", "end_date": "2024-06-03"},
    "incident_type": "fire",
    "dispatch_policy": "nearest",
    "station_data": "default_stations",
    "disable_ems": true
  }
}
```

`examples/simulation.json` is the same job with `"incident_type": "ems_fire"` and `"disable_ems": false`.

| Field | Required | Values |
|---|---|---|
| `kind` | no | `run-simulation` (default). `run-comparison` runs two configs side by side, with `payload` set to `{"baseline": {...}, "newConfig": {...}}`. |
| `priority` | no | 0 (default) to 10. Higher runs first. |
| `payload.models.incident` | yes | `historical_incidents` replays recorded incidents. `synthetic_incidents` draws new ones from a model. |
| `payload.models.travelTime` | no | `OSRM` (default) or `INTERPOLATED`. `ARCGIS` runs as `OSRM`. `INTERPOLATED` fails for `fire` runs ([#1](https://github.com/jptalusan/fire-response-sim/issues/1)) and for runs with `disable_ems: false` ([#3](https://github.com/jptalusan/fire-response-sim/issues/3)). |
| `payload.models.serviceTime` | no | `ml_based` (default) or `empirical_servicetimes` |
| `payload.date_range.start_date`, `end_date` | yes | `YYYY-MM-DD`, or an ISO datetime such as `2024-06-01T05:00:00.000Z` whose date part is used. The end date is included, and it may be at most 366 days after the start. The historical incidents in the data bundle run from 2022-01-01 to 2025-07-22. |
| `payload.incident_type` | yes | `fire` runs fire incidents only. `ems_fire` adds medical calls, so it has many more incidents and runs longer. |
| `payload.dispatch_policy` | no | `nearest`, or `firebeats`, which runs when the field is left out. FIREBEATS works only with the default stations. |
| `payload.station_data` | no | `default_stations` (default), `custom_stations` or `optimized_stations`. The last two need `stations`. |
| `payload.stations` | for custom or optimized stations | 1 to 500 stations, each with `id`, `name`, `lat`, `lon` and `apparatus`. Ids are `"0"`, `"1"` and so on, in list order. |
| `apparatus` (in each station) | no | A list such as `[{"type": "Engine", "count": 1}]`. `type` is one of `Engine`, `Truck`, `Rescue`, `Hazard`, `Squad`, `FAST`, `Medic`, `Brush`, `Boat`, `UTV`, `REACH`, `Suppression_Chief` and `EMS_Chief`, and `count` is 0 or more. The stations together need an `Engine`, and a `Medic` when `disable_ems` is `false`. |
| `payload.disable_ems` | no | `true` (default) models fire operations only. `false` adds medic transport to hospitals. |
| `payload.seed` | no | 0 or more, 42 by default. It seeds synthetic incidents. |

The API rejects a submit with HTTP 422 and says why when:

- a field is unknown, missing or out of range,
- a FIREBEATS run has stations other than the default roster,
- a data file the run needs is missing,
- or a station lies outside `data/bounds.geojson`.

A job moves through `pending`, `running`, then `done` or `failed`.
When it is `done`, `result` holds `total_incidents`, `average_response_time` in seconds, `coverage_percent` (incidents reached within 320 seconds), `P90_continuous`, and tables per station, per apparatus type and per incident type.
When it has `failed`, `error` says why. A date range with no incidents fails this way.

## Teardown

This deletes the install. Run it from the `fire-response-sim` folder when you no longer need it.

```bash
sudo docker compose down --rmi all       # delete the containers, network and images
cd .. && sudo rm -rf fire-response-sim   # delete the code, data, users, jobs and job logs
sudo docker builder prune -af            # delete the build cache, for every project on this server
```

The containers write `storage/` and `logs/` as root, so deleting the folder needs `sudo`.
Docker itself, `/etc/docker/daemon.json` and the firewall ports stay. The [Full setup](https://github.com/jptalusan/fire-response-sim/wiki/Full-setup#10-teardown) page removes those too.

## Configuration

All settings live in `.env`. The backend and the worker read them, and docker compose uses the ports, folders and build settings to build and connect the services.

| Key | Default | Meaning |
|---|---|---|
| `COMPOSE_PROJECT_NAME` | `fire_response` | Prefix for container, network and image names |
| `BACKEND_PORT` | `8000` | Host port of the API |
| `WEB_PORT` | `8081` | Host port of the UI |
| `OSRM_HOST_PORT` | `8085` | Host port of OSRM, bound to 127.0.0.1 only |
| `DATA_PATH` | `./data` | Host folder with the input data |
| `STORAGE_PATH` | `./storage` | Host folder for the SQLite database |
| `LOGS_PATH` | `./logs` | Host folder for per-job simulator output |
| `OSRM_PBF_URL` | Tennessee extract from Geofabrik | Road network for OSRM. It must contain 36.16,-86.78, because the simulator checks OSRM with a route there. |
| `LOG_LEVEL` | `info` | Log level for the backend, worker and simulator (`debug`, `info`, `warning` or `error`) |
| `SIMULATOR_BUILD_TYPE` | `Debug` | `Debug` builds the simulator with `-g -O0`. `Release` builds it with `-O2`. Rebuild after changing it. |
| `PORTAL_AUTH_ENABLED` | `false` | When `true`, `POST /auth/portal-login` logs in any username without a password. Only use it behind a portal that has already checked the user. |
| `MAX_ATTEMPTS` | `5` | Stored with each job. The worker does not retry failed jobs yet. |
| `SECRET_KEY` | unset | Signs login tokens. Unset means a fixed development key. The quick start sets a random one. |
| `CORS_ALLOWED_ORIGINS` | local development origins | Comma-separated origins of your own frontend |
| `COOKIE_SAMESITE` | `lax` | `lax` or `strict` for the bundled UI. `none` when your frontend is on another site. |
| `COOKIE_SECURE` | `false` (`true` with `COOKIE_SAMESITE=none`) | Set `true` once the site is served over HTTPS |

After changing `.env`, run `sudo docker compose up -d --wait`.
After changing `WEB_PORT` or `BACKEND_PORT`, open the new ports in the firewall as in step 3.
After changing `SIMULATOR_BUILD_TYPE` or `OSRM_PBF_URL`, run `sudo docker compose build` first.

## Logs

| What | Where |
|---|---|
| API and worker | `sudo docker compose logs -f backend worker` |
| One job's simulator log, always at debug | `logs/job_<id>/sim.log` |
| One job's simulator console output | `logs/job_<id>/stdout.log` |
| OSRM and the web server | `sudo docker compose logs osrm web` |

## Before production

- Keep the random `SECRET_KEY` from the quick start.
- Keep `PORTAL_AUTH_ENABLED=false` unless a trusted portal sits in front of the API.
- Serve the UI over HTTPS and set `COOKIE_SECURE=true`.

## Versions

| Part | Version |
|---|---|
| Base image | Rocky Linux 8.10 |
| ONNX Runtime | 1.22.1 (NuGet `Microsoft.ML.OnnxRuntime`) |
| Boost | 1.89.0, static |
| Compiler | gcc-toolset-13 |
| Python | 3.12, packages locked in `backend/uv.lock` |
| Node (build only) | 22.23 |
| nginx | 1.28 |
| Simulator build type | `SIMULATOR_BUILD_TYPE`, `Debug` by default |

## Known issues

- The UI's "Arc GIS" travel-time option is not supported by the API, which rejects it with HTTP 422.
- `MAX_ATTEMPTS` and the job `attempts` count never trigger a retry.
- `_persist_outputs` and `LocalStorage.copy_outputs` copy nothing.
- The summary by incident type keeps only the top 10 types.
- The models include pickle files, which can run code when loaded, so only use a data folder you trust.
- `ADMINER_PORT` and `API_PORT` in `backend/src/core/config.py` are unused.
- The simulator's `CURLOPT_CAINFO` path is fixed, which only matters for an HTTPS OSRM.
- Fire runs with INTERPOLATED travel times stop with an error naming zone 278, because `interpolation_fire/std_zone_travel_time_matrix.json` has no row for it ([#1](https://github.com/jptalusan/fire-response-sim/issues/1)).
- When the ML service-time model predicts a negative time, the simulator uses 45 minutes and logs one warning per run with the count ([#2](https://github.com/jptalusan/fire-response-sim/issues/2)).
- EMS runs with INTERPOLATED travel times stop before they start, naming four hospitals that lie outside every beat ([#3](https://github.com/jptalusan/fire-response-sim/issues/3)).
- ONNX Runtime 1.22.1 comes only from NuGet, because its GitHub release is gone ([#4](https://github.com/jptalusan/fire-response-sim/issues/4)).
- `simulator/src/models/processors.cpp` holds unused demo code, and the station available-count clamp in `simulator/src/objects/firestation.cpp` is never reached.

The [Changes from the original code](https://github.com/jptalusan/fire-response-sim/wiki/Changes-from-the-original-code) wiki page lists the fixes that change simulation results compared with the original code.

## Contributing

Run `pre-commit install` once after cloning. Every commit is then scanned for secrets with gitleaks.
`.env` holds your settings and possible secrets, so git and Docker both ignore it.

## Source

The simulator, backend and frontend derive from earlier internal code.
