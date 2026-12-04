# Data folder

This folder ships empty. The data comes in one file, `fire_response_data.zip`.
It holds fire department incident records covered by a data-sharing agreement, so it is not in this repository and its link is not written here.
Get the download link from the project maintainer, and share the file only with people covered by the agreement.

From the repository folder, download the file, unzip it and check every file against its checksum:

```bash
curl -fL -o fire_response_data.zip '<link from the maintainer>'
unzip -q fire_response_data.zip
(cd data && sha256sum -c SHA256SUMS --quiet)
```

For a Dropbox link, change `dl=0` at its end to `dl=1`, or curl saves the preview page instead of the file.
The unzip adds the files next to this README. The check prints nothing when every file is intact.
The bundle released on 2026-12-04 has SHA-256 `5a891241a513aec25e49817155c5b280a99a8c2eb6fe76076eac9174f31c5939`. `sha256sum fire_response_data.zip` shows yours.
`data/CHANGES.md`, inside the bundle, lists how it differs from the previous data package and the gaps the simulator reports.

docker compose mounts this folder into the backend, the worker and the web container (`DATA_PATH` in `.env` moves it).
Every file must be world-readable, because nginx serves the UI files from it.

## Always required

- `ResponsePlan.csv`
- `response_time_summary2.csv`
- `stations_with_apparatus.csv`
- `zones.csv`
- `bounds.geojson`
- `beats_shpfile.geojson`
- `incidents_export_apparatus.csv`
- `incidents_export_apparatus_fire.csv`
- `models/fire_incident_gb_model.onnx`
- `models/fire_model_features_mapping.json`
- `models/ems_model/fire_incident_gb_model.onnx`
- `models/ems_model/fire_model_features_mapping.json`

The apparatus columns of `ResponsePlan.csv` and `stations_with_apparatus.csv` end with `REACH,Suppression_Chief,EMS_Chief`.
The simulator reads these columns by position.

## UI

nginx serves these to the browser. A missing one breaks part of the map but not the simulations.

- `stations.csv`
- `beats_shpfile_merged.geojson`

## Needed by one feature

- FIREBEATS dispatch policy: `beats.bin`
- INTERPOLATED travel time: `interpolation_data/` and `interpolation_fire/`, each with `mean_zone_travel_time_matrix.json`, `std_zone_travel_time_matrix.json` and `zone_fire_station_info.json`
- EMS modelling (`disable_ems` false): `ems_stats/` with `hospital_locations.csv`, `scene_time_by_category.csv`, `transport_prob_by_category.csv`, `hospital_turnaround_overall.csv`, `hospital_zone_probs.csv`, `scene_time_model_params.csv`, `hospital_turnaround_by_dest.csv` and `transport_multi_medic_dist.csv`
- Synthetic incidents in a simulation: `models/growth_poisson_v1/` (`growth_poisson_v1.pkl`, `cell_features_yearly.csv`, `cluster_type_marginal.json`, `clustering_data.csv`, `fire_incident_types.json`, `grid.geojson`)
- The generate-incidents API (`POST /api/incidents/generate-incidents`): `models/incident_prediction_system/` and `models/incident_prediction_system_fire/`, each with `config.json`, `survival_model.pkl`, `scaler.pkl`, `incident_probabilities.pkl`, `grid_geometry.geojson` and `clustering_data.csv`

`backend/src/core/inputs.py` holds the lists for simulation runs, and each job checks its own before it starts.
The generate-incidents files are not in those lists; a missing one makes that route fail when it loads the model.
`python -m core.check_data` checks the always-required files.

## Optional, UI only

- `custom_grid.geojson`
- `grids_05miles.geojson`
- `grids_1miles.geojson`
- `optimized_firestations/grid_0.5/`
- `optimized_firestations/grid_1/`

## Written by the backend

The backend caches incident queries under `incidents/**/query/`, so this folder must stay writable.
These files are caches and can be deleted at any time.

`models/apparatus_clear_model/` is in some bundles but nothing reads it.
