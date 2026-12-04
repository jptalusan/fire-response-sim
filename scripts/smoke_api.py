"""End-to-end API smoke test. Runs inside the backend container with the standard library only.

Registers and logs in a random user, then runs one `fire` and one `ems_fire` simulation through
the job queue, the worker, the simulator and OSRM, and checks each job's sim.log. Then checks the
negative cases: an unknown payload field and disable_ems=false without ems_stats/ are both 422.
Prints SMOKE_USER, SMOKE_PASSWORD and one JOB_ID line per job for smoke_test.sh. Exits 1 naming
the first failed check.
"""

import json
import os
import secrets
import sys
import time
import urllib.error
import urllib.request

BASE = "http://127.0.0.1:8000"
LOGS_DIR = os.environ["LOGS_DIR"]
DATA_DIR = os.environ["DATA_DIR"]
POLL_SECONDS = 2
TIMEOUT_SECONDS = 900


def call(method, path, body=None, token=None):
    data = None if body is None else json.dumps(body).encode()
    req = urllib.request.Request(BASE + path, data=data, method=method)
    req.add_header("Content-Type", "application/json")
    if token:
        req.add_header("Authorization", f"Bearer {token}")
    try:
        with urllib.request.urlopen(req, timeout=30) as resp:
            return resp.status, json.loads(resp.read() or b"null")
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode(errors="replace")


def expect(status, wanted, what, body):
    if status != wanted:
        sys.exit(f"FAIL {what}: HTTP {status}, expected {wanted}: {body}")


def main():
    user = f"smoke_{secrets.token_hex(4)}"
    password = secrets.token_urlsafe(16)
    status, body = call("POST", "/auth/register", {"username": user, "password": password})
    expect(status, 201, "register", body)
    status, body = call("POST", "/auth/login", {"username": user, "password": password})
    expect(status, 200, "login", body)
    token = body["access_token"]
    print(f"SMOKE_USER={user}")
    print(f"SMOKE_PASSWORD={password}")

    for incident_type in ("fire", "ems_fire"):
        run_job(token, payload_for(incident_type), incident_type)

    # Negative cases: the API rejects these at submit time, before a job exists.
    bogus = {**payload_for("fire"), "bogus_field": 1}
    status, body = call("POST", "/api/jobs", {"kind": "run-simulation", "payload": bogus}, token)
    expect(status, 422, "payload with an unknown field", body)
    if "bogus_field" not in str(body):
        sys.exit(f"FAIL unknown-field 422 does not name bogus_field: {body}")
    print("PASS unknown payload field is 422 and named", flush=True)

    ems_on = {**payload_for("fire"), "disable_ems": False}
    if os.path.isdir(os.path.join(DATA_DIR, "ems_stats")):
        run_job(token, ems_on, "fire with EMS")
    else:
        status, body = call("POST", "/api/jobs", {"kind": "run-simulation", "payload": ems_on}, token)
        expect(status, 422, "disable_ems=false without ems_stats/", body)
        if "ems_stats" not in str(body):
            sys.exit(f"FAIL disable_ems=false 422 does not list ems_stats files: {body}")
        print("PASS disable_ems=false without ems_stats/ is 422 and lists the files", flush=True)


def payload_for(incident_type):
    return {
        "models": {"incident": "historical_incidents", "travelTime": "OSRM", "serviceTime": "ml_based"},
        "date_range": {"start_date": "2024-03-01", "end_date": "2024-03-03"},
        "incident_type": incident_type,
        "dispatch_policy": "nearest",
        "station_data": "default_stations",
        "disable_ems": True,
    }


def run_job(token, payload, label):
    """Submits a run-simulation job, waits for it, and checks its result and sim.log."""
    status, job = call("POST", "/api/jobs", {"kind": "run-simulation", "payload": payload}, token)
    expect(status, 201, f"create {label} job", job)
    job_id = job["id"]
    print(f"JOB_ID={job_id} {label}", flush=True)

    deadline = time.monotonic() + TIMEOUT_SECONDS
    while True:
        status, job = call("GET", f"/api/jobs/{job_id}", token=token)
        expect(status, 200, f"get job {job_id}", job)
        if job["status"] in ("done", "failed"):
            break
        if time.monotonic() > deadline:
            sys.exit(f"FAIL job {job_id} ({label}) still {job['status']} after {TIMEOUT_SECONDS} s")
        time.sleep(POLL_SECONDS)

    result = job.get("result") or {}
    if job["status"] != "done" or result.get("status") != "success":
        sys.exit(f"FAIL job {job_id} ({label}): {json.dumps(job, indent=2)}")

    # The simulator's own log keeps debug lines whatever LOG_LEVEL is, so progress lines are there.
    sim_log = os.path.join(LOGS_DIR, f"job_{job_id}", "sim.log")
    if not os.path.isfile(sim_log):
        sys.exit(f"FAIL job {job_id} ({label}): {sim_log} does not exist")
    with open(sim_log, encoding="utf-8", errors="replace") as f:
        if "is reported" not in f.read():
            sys.exit(f"FAIL job {job_id} ({label}): {sim_log} has no 'is reported' lines")
    print(f"PASS job {job_id} ({label}): {result.get('total_incidents')} incidents, sim.log has progress", flush=True)


if __name__ == "__main__":
    main()
