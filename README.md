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

## Requirements

- RHEL 8.10 (or another Linux) on x86_64
- 4 CPUs and 16 GB of RAM for the Tennessee OSRM build. Bigger regions need more.
- 30 GB of free disk. A full build with the Tennessee road network on a fresh Rocky 8.10 machine used 15 GB, operating system included. After the build, `docker builder prune` deletes the leftover build steps and keeps the images the stack runs.
- Internet access during the build, for packages and the OSRM road network
- The data bundle (see `data/README.md`)

## RHEL 8.10 host setup

RHEL ships podman. Docker CE replaces it.

```bash
sudo dnf install -y dnf-plugins-core git unzip
sudo dnf config-manager --add-repo https://download.docker.com/linux/rhel/docker-ce.repo
sudo dnf install -y --allowerasing docker-ce docker-ce-cli containerd.io docker-buildx-plugin docker-compose-plugin
sudo systemctl enable --now docker
```

Docker gives its own networks addresses from `172.17.0.0/16` to `172.31.0.0/16` and from `192.168.0.0/16`. If you reach the server from one of those ranges, Docker takes over the route and cuts the connection, SSH included, as soon as it starts. In that case create `/etc/docker/daemon.json` with a free range before the `systemctl enable --now docker` step, for example `{"default-address-pools": [{"base": "10.200.0.0/16", "size": 24}]}`.

The `--allowerasing` flag removes podman, buildah and runc.
To run docker without `sudo`, add your user to the docker group with `sudo usermod -aG docker $USER` and log in again.

If firewalld is running, open the UI and API ports (use your values of `WEB_PORT` and `BACKEND_PORT`).
`systemctl is-active firewalld` prints `active` when it is; minimal and cloud images often have no firewalld, and then this step is not needed.

```bash
sudo firewall-cmd --permanent --add-port=8081/tcp --add-port=8000/tcp
sudo firewall-cmd --reload
```

## Quick start

```bash
git clone https://github.com/jptalusan/fire-response-sim.git
cd fire-response-sim
curl -fL -o fire_response_data.zip '<link from the maintainer>'
unzip -q fire_response_data.zip
(cd data && sha256sum -c SHA256SUMS --quiet)
cp .env.example .env
sudo docker compose build
sudo docker compose run --rm --no-deps backend python -m core.check_data
sudo docker compose up -d --wait
```

`data/README.md` explains the data bundle and where to get its link.
`core.check_data` lists every required data file that is missing and every required CSV with Windows line endings, and exits 1 when it finds one.

The first build takes a while, because it compiles Boost and the simulator and builds the OSRM road network.
When it is up, open `http://<server>:8081` (your `WEB_PORT`) and register a user.

## Configuration

All settings live in `.env`. docker compose passes them to every service.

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
| `SECRET_KEY` | unset | Signs login tokens. Unset means a fixed development key. Set a long random value before production. |
| `CORS_ALLOWED_ORIGINS` | local development origins | Comma-separated origins of your own frontend |
| `COOKIE_SAMESITE` | `lax` | `lax` for the bundled UI. `none` when your frontend is on another site. |
| `COOKIE_SECURE` | `false` (`true` with `COOKIE_SAMESITE=none`) | Set `true` once the site is served over HTTPS |

To build an optimized simulator, set `SIMULATOR_BUILD_TYPE=Release` and run `sudo docker compose build backend`.

## Using the API

The API is at `http://<server>:<BACKEND_PORT>`, and the UI forwards `/api/` and `/auth/` to it as well.
Every `/api/` call needs a login, sent either as the session cookie that `POST /auth/login` sets or as `Authorization: Bearer <token>`.
`API_REFERENCE.md` describes every endpoint, field and default, and `http://<server>:<BACKEND_PORT>/docs` shows the live schema.

From the repository folder, with `B` set to your API address:

```bash
B=http://localhost:8000

# create an account
curl -X POST $B/auth/register \
  -H 'Content-Type: application/json' \
  -d '{"username":"alice","password":"hunter2"}'

# log in (stores the session cookie in cookies.txt)
curl -c cookies.txt -X POST $B/auth/login \
  -H 'Content-Type: application/json' \
  -d '{"username":"alice","password":"hunter2"}'

# submit a simulation job; the answer holds its "id"
curl -b cookies.txt -X POST $B/api/jobs \
  -H 'Content-Type: application/json' \
  -d @examples/simulation.json

# check the job until "status" is "done" or "failed"
curl -b cookies.txt $B/api/jobs/1
curl -b cookies.txt $B/api/jobs/1/progress
```

`examples/simulation.json` runs fire and EMS incidents with EMS modelling on, and `examples/simulation_fire.json` runs fire incidents only.
A job moves through `pending`, `running`, then `done` or `failed`. `result` is filled when it is `done`, and `error` when it has `failed`.

For debugging without a password, set `PORTAL_AUTH_ENABLED=true` in `.env`, run `sudo docker compose up -d`, and log in with a username only:

```bash
curl -c cookies.txt -X POST $B/auth/portal-login \
  -H 'Content-Type: application/json' \
  -d '{"username":"debug"}'
```

Anyone who can reach the API can then log in as anyone, so set it back to `false` afterwards.

Payload defaults that matter:

- A missing `dispatch_policy` runs FIREBEATS and logs a warning, as the earlier backend did. FIREBEATS only works with the default station roster.
- A missing `disable_ems` runs fire-only (`true`). EMS modelling needs `data/ems_stats/`.
- Dates may carry a time, such as `2024-06-01T05:00:00.000Z`; only the date is used, and the end date is included.
- An unknown field is rejected with 422.

### Where the logs are

| What | Where |
|---|---|
| API and worker | `sudo docker compose logs -f backend worker` |
| One job's simulator log, always at debug | `logs/job_<id>/sim.log` |
| One job's simulator console output | `logs/job_<id>/stdout.log` |
| OSRM and the web server | `sudo docker compose logs osrm web` |

### Your own frontend

Add your frontend's origin to `CORS_ALLOWED_ORIGINS`.
Set `COOKIE_SAMESITE=none` when it is on another site, and `COOKIE_SECURE=true` once the site is behind HTTPS.

## Operations

| Task | Command |
|---|---|
| Follow the logs | `sudo docker compose logs -f backend worker` |
| See one job's simulator output | `ls logs/job_<id>/` |
| Restart | `sudo docker compose restart` |
| Stop | `sudo docker compose down` |
| Update after `git pull` | `sudo docker compose build && sudo docker compose up -d --wait` |
| Change the OSRM region | set `OSRM_PBF_URL`, then `sudo docker compose build --no-cache osrm && sudo docker compose up -d --wait` |
| Back up users and jobs | copy `storage/` while the stack is stopped |
| Clear cached incident queries | `sudo rm -rf data/incidents/*/*/query` |

The containers run as root, so files they write in `storage/`, `logs/` and `data/incidents/**/query/` are owned by root.
A new OSRM region must still contain the fire stations and 36.16,-86.78.

## Checking an install

`scripts/smoke_test.sh` builds and starts a separate copy of the stack on ports 18000, 18081 and 18085.
It runs `core.check_data`, then checks the ONNX Runtime link, an OSRM route, the API, one `fire` and one `ems_fire` simulation, the rejected requests (an unknown field, EMS without its files), the simulator's exit code for a bad option, the web proxy and the worker log level.
It removes everything it made when all checks pass.

```bash
sudo scripts/smoke_test.sh
```

## Troubleshooting

| Symptom | Cause and fix |
|---|---|
| `port is already allocated` | Another program uses the port. Change `BACKEND_PORT`, `WEB_PORT` or `OSRM_HOST_PORT` in `.env`. |
| A job fails with a missing file | The data folder is incomplete. Compare it with `data/README.md`. |
| SSH or other connections to the server stop when Docker starts | Docker took an address range your network uses. Set `default-address-pools` in `/etc/docker/daemon.json` (see RHEL 8.10 host setup), reboot, and start Docker again. |
| The OSRM build is killed | The build ran out of memory. Use a smaller region or a host with more RAM. |
| `Permission denied` on mounted folders | SELinux is blocking the mount. The `:z` suffix in `docker-compose.yml` relabels the folders. Check `sudo ausearch -m avc -ts recent`. |
| `version 'VERS_1.22.1' not found` | The simulator found a different ONNX Runtime. The image sets `LD_LIBRARY_PATH=/opt/fire/lib`, so do not mount another ONNX Runtime over it. |
| Files in `data/` change their SELinux label | `:z` relabels the host folders it mounts. Do not point `DATA_PATH` at a system folder. |
| A FIREBEATS job is rejected with "needs the default station roster" | `beats.bin` lists stations by their position in the default roster, so FIREBEATS only works with the default stations. Use NEAREST for a custom or optimized layout. |

## When something fails

A job that fails shows its error in `GET /api/jobs/<id>` and in the UI.
When the simulator stops, the error gives its exit code, the end of its stderr and the end of its log `logs/job_<id>/sim.log`.

| Simulator exit code | Meaning |
|---|---|
| 2 | A setting or an input file is wrong. The `FATAL:` line names the setting, or the file and line. Fix the data or the request. |
| 3 | OSRM failed, or the simulation itself failed after it started. The `FATAL:` line has the cause, such as the OSRM URL and its answer. |

`logs/job_<id>/sim.log` always holds the simulator's debug lines, whatever `LOG_LEVEL` is.
`logs/job_<id>/stdout.log` holds the simulator's console output.
`LOG_LEVEL` sets what the backend, the worker and the simulator console print.
Set `LOG_LEVEL=debug` in `.env` and run `sudo docker compose up -d` to see every request and job step in `sudo docker compose logs -f backend worker`.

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

## Before production

- Set `SECRET_KEY` to a long random value.
- Keep `PORTAL_AUTH_ENABLED=false` unless a trusted portal sits in front of the API.
- Serve the UI over HTTPS and set `COOKIE_SECURE=true`.

## Known issues

- The UI's "Arc GIS" travel-time option is not supported by the API, which rejects it with HTTP 422.
- `MAX_ATTEMPTS` and the job `attempts` count never trigger a retry.
- `_persist_outputs` and `LocalStorage.copy_outputs` copy nothing.
- The summary by incident type keeps only the top 10 types.
- The models include pickle files, which can run code when loaded, so only use a data folder you trust.
- `ADMINER_PORT` and `API_PORT` in `backend/src/core/config.py` are unused.
- The simulator's `CURLOPT_CAINFO` path is fixed, which only matters for an HTTPS OSRM.
- Without `SECRET_KEY` the backend signs tokens with a fixed development key.
- Fire runs with INTERPOLATED travel times stop with an error naming zone 278, because `interpolation_fire/std_zone_travel_time_matrix.json` has no row for it ([#1](https://github.com/jptalusan/fire-response-sim/issues/1)).
- When the ML service-time model predicts a negative time, the simulator uses 45 minutes and logs one warning per run with the count ([#2](https://github.com/jptalusan/fire-response-sim/issues/2)).
- EMS runs with INTERPOLATED travel times stop before they start, naming four hospitals that lie outside every beat ([#3](https://github.com/jptalusan/fire-response-sim/issues/3)).
- ONNX Runtime 1.22.1 comes only from NuGet, because its GitHub release is gone ([#4](https://github.com/jptalusan/fire-response-sim/issues/4)).
- `simulator/src/models/processors.cpp` holds unused demo code, and the station available-count clamp in `simulator/src/objects/firestation.cpp` is never reached.

## Changes from the original code

These fixes change simulation results compared with the original code.

- The day-of-week model feature counts from Monday, as in training.
- Zone, category and incident-type features reach the model in the right columns.
- The interpolated travel-time cache tells apart points with the same longitude.
- INTERPOLATED stops with an error when an incident is in no zone, instead of using metres as seconds. A point on a beat's edge now belongs to that beat, as it does when incidents load.
- The incident added to end the run comes after the latest incident and stays out of the reports.
- Incidents with the same report time keep their file order on every platform.
- INTERPOLATED travel times follow `RANDOM_SEED`.
- INTERPOLATED keeps every part of a beat that has several parts.
- EMS hospital choice reads the incident's own beat.
- EMS hospital choice skips "Not Applicable" destinations. Their share goes to the nearest hospital, like the share of rare hospitals the file leaves out.
- Result tables take each incident's first station row whole, and report incidents with no incident row.
- The end date of a range is included.
- Synthetic incidents follow the seed.
- The UI sends Suppression Chief and EMS Chief separately, as the simulator and data do.

## Contributing

Run `pre-commit install` once after cloning. Every commit is then scanned for secrets with gitleaks.
`.env` holds your settings and possible secrets, so git and Docker both ignore it.

## Source

The simulator, backend and frontend derive from earlier internal code.
