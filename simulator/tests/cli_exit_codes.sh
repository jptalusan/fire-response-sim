#!/usr/bin/env bash
# Exit-code contract of fire_simulator: 2 for bad configuration or input, 3 for OSRM failures and
# failures once the run has started.
# Each case must exit with its code and print one "FATAL:" line on stderr.
# Usage: cli_exit_codes.sh <fire_simulator binary> <tests/fixtures dir>
set -uo pipefail

bin="$1"
fixtures="$2"
min="$fixtures/minimal"
tmp="$(mktemp -d)"
python="$(command -v python3.12 || command -v python3)"
stub_pid=""
cleanup() { [ -n "$stub_pid" ] && kill "$stub_pid" 2>/dev/null; rm -rf "$tmp"; }
trap cleanup EXIT

"$python" "$fixtures/stub_osrm.py" "$tmp/port" &
stub_pid=$!
for _ in $(seq 50); do [ -s "$tmp/port" ] && break; sleep 0.1; done
[ -s "$tmp/port" ] || { echo "FAIL: stub OSRM did not start"; exit 1; }
stub_url="http://127.0.0.1:$(cat "$tmp/port")"

base_args=(
    "--BASE_OSRM_URL=$stub_url"
    "--INCIDENTS_CSV_PATH=$min/incidents.csv"
    "--APPARATUS_CSV_PATH=$min/stations_with_apparatus.csv"
    "--BOUNDS_GEOJSON_PATH=$min/bounds.geojson"
    "--BEATS_SHAPEFILE_PATH=$min/beats_shpfile.geojson"
    "--RESPONSE_PLAN_CSV_PATH=$min/ResponsePlan.csv"
    "--RESOLUTION_STATS_CSV_PATH=$min/response_time_summary2.csv"
    "--REPORT_CSV_PATH=$tmp/incident_report.csv"
    "--STATION_REPORT_CSV_PATH=$tmp/station_report.csv"
    "--LOGS_PATH=$tmp/sim.log"
    "--LOG_LEVEL=off"
)

failures=0
expect() {  # name expected-code extra-args...
    local name="$1" want="$2"
    shift 2
    "$bin" "${base_args[@]}" "$@" > "$tmp/out" 2> "$tmp/err"
    local got=$?
    if [ "$got" = "$want" ] && grep -q '^FATAL: ' "$tmp/err"; then
        echo "PASS: $name (exit $got)"
    else
        echo "FAIL: $name: exit $got, expected $want; stderr: $(head -c 400 "$tmp/err")"
        failures=$((failures + 1))
    fi
}

expect "unknown option" 2 --BOGUS=1
grep -q 'BOGUS' "$tmp/err" || { echo "FAIL: unknown option message does not name BOGUS"; failures=$((failures + 1)); }
expect "missing apparatus file" 2 "--APPARATUS_CSV_PATH=$tmp/missing.csv"
expect "bad LOG_LEVEL" 2 --LOG_LEVEL=loud
expect "empty incidents file" 2 "--INCIDENTS_CSV_PATH=$min/incidents_empty.csv"
expect "OSRM unreachable" 3 --BASE_OSRM_URL=http://127.0.0.1:9

# FIREBEATS whose zone map lacks zone 0, where both incidents are: every incident is skipped.
"$python" -c 'import struct,sys; open(sys.argv[1],"wb").write(struct.pack("<4i", 2, 1, 0, 0))' "$tmp/beats.bin"
printf 'ZoneID,Zone Name\n1,10\n' > "$tmp/zones.csv"
expect "every incident skipped" 3 --DISPATCH_POLICY=FIREBEATS "--FIREBEATS_MATRIX_PATH=$tmp/beats.bin" \
    "--ZONE_MAP_PATH=$tmp/zones.csv"
grep -q 'were skipped' "$tmp/err" || { echo "FAIL: all-skipped message missing"; failures=$((failures + 1)); }

# Every incident needs only a Medic, and DISABLE_EMS=true strips it: there is nothing to simulate.
printf '%s\n' "$(head -1 "$min/ResponsePlan.csv")" 'Nine,9,CATEGORY 9 - Test,,,,,,,1,,,,,,' > "$tmp/ems_only.csv"
expect "every incident EMS-only" 3 "--RESPONSE_PLAN_CSV_PATH=$tmp/ems_only.csv"
grep -q 'no incident was simulated' "$tmp/err" || { echo "FAIL: EMS-only message missing"; failures=$((failures + 1)); }

# The incidents' category (Nine) has no row in this ResponsePlan file: an input error before the run.
printf '%s\n' "$(head -1 "$min/ResponsePlan.csv")" 'FourM,4,CATEGORY 4 - Test,1,,,,,,,,,,,,' > "$tmp/plan_no_nine.csv"
expect "category without a response plan row" 2 "--RESPONSE_PLAN_CSV_PATH=$tmp/plan_no_nine.csv"
grep -q 'no row in RESPONSE_PLAN_CSV_PATH' "$tmp/err" || { echo "FAIL: missing-category message missing"; failures=$((failures + 1)); }

# INTERPOLATED with a beat around incident 0 only: incident 1 is in no zone, an input error before the run.
printf '%s' '{"type":"FeatureCollection","features":[{"type":"Feature","properties":{"NAME":"01","ZONE_ID":0},' \
    '"geometry":{"type":"Polygon","coordinates":[[[-86.79,36.15],[-86.775,36.15],[-86.775,36.165],[-86.79,36.165],[-86.79,36.15]]]}}]}' \
    > "$tmp/one_beat.geojson"
echo '{}' > "$tmp/empty.json"
expect "incident outside every zone with INTERPOLATED" 2 --TRAVEL_TIME_MODEL_TYPE=INTERPOLATED \
    "--BEATS_SHAPEFILE_PATH=$tmp/one_beat.geojson" "--MEAN_MATRIX_PATH=$tmp/empty.json" \
    "--STD_MATRIX_PATH=$tmp/empty.json" "--ZONE_INFO_PATH=$tmp/empty.json"
grep -qF "1 incidents are in no zone of BEATS_SHAPEFILE_PATH $tmp/one_beat.geojson; INTERPOLATED needs every incident in a zone (first: 1)" "$tmp/err" \
    || { echo "FAIL: incidents-outside-zones message missing"; failures=$((failures + 1)); }

# EMS with INTERPOLATED and a hospital outside every zone: an input error before the run. The check runs
# before the EMS stats load, so the hospitals file stands in for each of them (they need only be readable).
printf 'Index,ID,Name,lat,lon,visit_count\n0,H0,Inside Hospital,36.16,-86.78,10\n1,H1,Far Hospital,40,-80,10\n' \
    > "$tmp/hospitals.csv"
ems_args=()
for key in HOSPITALS_CSV_PATH EMS_SCENE_TIME_STATS_PATH EMS_TRANSPORT_STATS_PATH HOSPITAL_TIME_STATS_PATH \
    ZONE_HOSPITAL_PROBS_PATH SCENE_TIME_COUPLING_PARAMS_PATH HOSPITAL_TIME_BY_DEST_PATH MULTI_MEDIC_TRANSPORT_DIST_PATH; do
    ems_args+=("--$key=$tmp/hospitals.csv")
done
expect "hospital outside every zone with EMS and INTERPOLATED" 2 --DISABLE_EMS=false --TRAVEL_TIME_MODEL_TYPE=INTERPOLATED \
    "--MEAN_MATRIX_PATH=$tmp/empty.json" "--STD_MATRIX_PATH=$tmp/empty.json" "--ZONE_INFO_PATH=$tmp/empty.json" \
    "--EMS_TRANSPORT_REPORT_PATH=$tmp/ems_transport.csv" "${ems_args[@]}"
grep -qF "INTERPOLATED needs every hospital in a zone: Far Hospital (40.000000,-80.000000)" "$tmp/err" \
    || { echo "FAIL: hospitals-outside-zones message missing"; failures=$((failures + 1)); }

# INTERPOLATED with a beat around both incidents and Station 03 but not Station 01: an input error before
# the run, since vehicles return to their station.
printf '%s' '{"type":"FeatureCollection","features":[{"type":"Feature","properties":{"NAME":"01","ZONE_ID":0},' \
    '"geometry":{"type":"Polygon","coordinates":[[[-86.79,36.15],[-86.76,36.15],[-86.76,36.2],[-86.79,36.2],[-86.79,36.15]]]}}]}' \
    > "$tmp/no_station_01.geojson"
expect "station outside every zone with INTERPOLATED" 2 --TRAVEL_TIME_MODEL_TYPE=INTERPOLATED \
    "--BEATS_SHAPEFILE_PATH=$tmp/no_station_01.geojson" "--MEAN_MATRIX_PATH=$tmp/empty.json" \
    "--STD_MATRIX_PATH=$tmp/empty.json" "--ZONE_INFO_PATH=$tmp/empty.json"
grep -qF "INTERPOLATED needs every station in a zone: Station 01 (36.229390,-86.756748)" "$tmp/err" \
    || { echo "FAIL: stations-outside-zones message missing"; failures=$((failures + 1)); }

exit "$failures"
