#!/usr/bin/env bash
# Builds and starts a separate copy of the stack (project fire_response_smoke, its own ports and
# temporary storage and logs folders), checks every part end to end, and removes it all on success.
# On failure the stack stays up for inspection. Run from the repo root with .env and data/ in place.
set -euo pipefail

cd "$(dirname "$0")/.."
[ -f .env ] || { echo "FAIL: .env not found in $(pwd); copy .env.example to .env first" >&2; exit 1; }

TENNESSEE_PBF=https://download.geofabrik.de/north-america/us/tennessee-latest.osm.pbf
ROCKY_IMAGE=rockylinux/rockylinux:8.10@sha256:e8a49c5403b687db05d4d67333fa45808fbe74f36e683cec7abb1f7d0f2338c6

export COMPOSE_PROJECT_NAME=fire_response_smoke
export BACKEND_PORT="${SMOKE_BACKEND_PORT:-18000}"
export WEB_PORT="${SMOKE_WEB_PORT:-18081}"
export OSRM_HOST_PORT="${SMOKE_OSRM_PORT:-18085}"
STORAGE_PATH="$(mktemp -d)"
LOGS_PATH="$(mktemp -d)"
export STORAGE_PATH LOGS_PATH

failures=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; failures=$((failures + 1)); }
dc() { docker compose "$@"; }

# LOG_LEVEL from the shell wins over .env, as in docker compose.
log_level="${LOG_LEVEL:-$(grep -E '^LOG_LEVEL=' .env | tail -1 | cut -d= -f2-)}"
log_level="${log_level:-info}"

echo "Building and starting $COMPOSE_PROJECT_NAME (backend :$BACKEND_PORT, web :$WEB_PORT, osrm :$OSRM_HOST_PORT, LOG_LEVEL=$log_level)"
dc build

# 0. Every required data file is present and no required CSV has Windows line endings.
if dc run --rm --no-deps -T backend python -m core.check_data; then
    pass "check_data"
else
    echo "FAIL: check_data (output above); fix data/ before starting the stack" >&2
    dc down --remove-orphans
    exit 1
fi

if ! dc up -d --wait --wait-timeout 900; then
    fail "the stack did not become healthy within 900 s"
fi

# 1. The simulator in the app image uses ONNX Runtime 1.22.1 from /opt/fire/lib.
if dc exec -T backend bash -c '
    bin=/opt/fire/bin/fire_simulator
    grep -qa VERS_1.22.1 "$bin" || { echo "no VERS_1.22.1 symbols in $bin"; exit 1; }
    ldd "$bin" | grep -q "libonnxruntime.so.1 => /opt/fire/lib/" || { echo "libonnxruntime.so.1 not from /opt/fire/lib"; exit 1; }
    ! ldd "$bin" | grep "not found"'; then
    pass "simulator links ONNX Runtime 1.22.1 from /opt/fire/lib"
else
    fail "simulator ONNX Runtime check (output above)"
fi

# 2. OSRM answers a service-area route from inside the backend container.
pbf_url="$(grep -E '^OSRM_PBF_URL=' .env | tail -1 | cut -d= -f2-)"
if [ "$pbf_url" != "$TENNESSEE_PBF" ]; then
    echo "SKIP: OSRM service-area route check, OSRM_PBF_URL is not the Tennessee default"
elif dc exec -T backend python - <<'PY'
import json, sys, urllib.request
url = "http://osrm:8085/route/v1/driving/-86.78,36.16;-86.77,36.17"
body = json.load(urllib.request.urlopen(url, timeout=10))
if body.get("code") != "Ok":
    sys.exit(f"OSRM answered {body.get('code')}: {body.get('message')}")
PY
then
    pass "OSRM routes in the service area"
else
    fail "OSRM route check (output above)"
fi

# 3. Backend health from the host.
if curl -fsS -o /dev/null "http://127.0.0.1:$BACKEND_PORT/health"; then
    pass "backend /health on port $BACKEND_PORT"
else
    fail "backend /health on port $BACKEND_PORT"
fi

# 4. Register, log in, run one fire and one ems_fire simulation through the API, and check the
#    negative cases (unknown payload field, disable_ems=false without ems_stats/).
api_out="$(mktemp)"
if dc exec -T backend python - < scripts/smoke_api.py | tee "$api_out"; then
    pass "API simulations and negative cases"
else
    fail "API simulations (output above)"
fi
smoke_user="$(sed -n 's/^SMOKE_USER=//p' "$api_out")"
smoke_password="$(sed -n 's/^SMOKE_PASSWORD=//p' "$api_out")"
rm -f "$api_out"

# 5. The web container serves the UI, proxies the API and serves only the UI data files.
web="http://127.0.0.1:$WEB_PORT"
check_status() {  # url expected-status description
    local got
    got="$(curl -s -o /dev/null -w '%{http_code}' "$1" || true)"
    if [ "$got" = "$2" ]; then pass "$3"; else fail "$3: HTTP $got, expected $2"; fi
}
if grep -q 'id="root"' <<<"$(curl -fsS "$web/" || true)"; then pass "web serves the UI"; else fail "web / has no id=\"root\""; fi
check_status "$web/health" 200 "web proxies /health"
if [ -n "$smoke_user" ]; then
    login_status="$(curl -s -o /dev/null -w '%{http_code}' -H 'Content-Type: application/json' \
        -d "{\"username\":\"$smoke_user\",\"password\":\"$smoke_password\"}" "$web/auth/login" || true)"
    if [ "$login_status" = 200 ]; then pass "login through the web proxy"; else fail "login through the web proxy: HTTP $login_status"; fi
else
    fail "login through the web proxy: no smoke user from check 4"
fi
check_status "$web/data/stations.csv" 200 "web serves /data/stations.csv"
check_status "$web/data/stations_with_apparatus.csv" 200 "web serves /data/stations_with_apparatus.csv"
check_status "$web/data/models/fire_incident_gb_model.onnx" 404 "web hides /data/models/"

# 6. A bad simulator option exits 2 with one FATAL line naming it.
sim_err="$(mktemp)"
set +e
dc exec -T backend /opt/fire/bin/fire_simulator --BOGUS=1 >/dev/null 2>"$sim_err"
sim_code=$?
set -e
if [ "$sim_code" = 2 ] && grep -q 'FATAL:' "$sim_err" && grep -q 'BOGUS' "$sim_err"; then
    pass "fire_simulator --BOGUS=1 exits 2 with FATAL naming BOGUS"
else
    fail "fire_simulator --BOGUS=1: exit $sim_code, stderr: $(cat "$sim_err")"
fi
rm -f "$sim_err"

# 7. Log hygiene: at info the worker logs each job's end and no per-incident lines; at debug it
#    shows debug lines.
worker_log="$(dc logs --no-color worker 2>&1 || true)"
if [ "$log_level" = debug ]; then
    if grep -q ' DEBUG ' <<<"$worker_log"; then pass "worker logs debug lines at LOG_LEVEL=debug"
    else fail "worker logs have no DEBUG lines at LOG_LEVEL=debug"; fi
else
    if grep -qE 'job [0-9]+ done in' <<<"$worker_log"; then pass "worker logs job end lines"
    else fail "worker logs have no 'job N done in' lines"; fi
    if grep -q 'is reported' <<<"$worker_log"; then fail "worker logs contain per-incident 'is reported' lines at LOG_LEVEL=$log_level"
    else pass "worker logs have no per-incident lines at LOG_LEVEL=$log_level"; fi
fi

if [ "$failures" -gt 0 ]; then
    echo
    echo "$failures check(s) failed. The stack is still up for inspection:"
    echo "  docker compose -p $COMPOSE_PROJECT_NAME logs"
    echo "  storage: $STORAGE_PATH"
    echo "  logs:    $LOGS_PATH"
    exit 1
fi

echo "All checks passed; removing the smoke stack and its temporary folders"
dc down --rmi all --remove-orphans
for dir in "$STORAGE_PATH" "$LOGS_PATH"; do
    # The containers write as root, so empty the folder from a container.
    docker run --rm -v "$dir:/d:z" "$ROCKY_IMAGE" sh -c 'rm -rf /d/* /d/.[!.]*'
    rmdir "$dir"
done
exit 0
