// Write the job configs the UI sends, as produced by toSimIntent, to
// backend/tests/fixtures/frontend_payload_{default,custom,optimized}.json.
// backend/tests/unit/test_frontend_payload.py checks that the backend accepts
// them, so a UI change that breaks the strict payload fails a backend test.
//
// Run from the repo root: npx tsx frontend/scripts/capture_payloads.ts
import { mkdirSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';

import { toSimIntent } from '../src/services/simIntent';

const FIXTURES = join(dirname(fileURLToPath(import.meta.url)), '..', '..', 'backend', 'tests', 'fixtures');

// Shaped like the ControlPanel payloads: ISO-string dates (a local midnight in
// the service area is 05:00 UTC), the legacy fields toSimIntent drops, and
// apparatus lists with a zero count and both chief types.
const station = (id: string, name: string, lat: number, lon: number, serviceZone?: string) => ({
  id,
  name,
  lat,
  lon,
  apparatus: [
    { type: 'Engine', count: 1 },
    { type: 'Medic', count: 1 },
    { type: 'Truck', count: 0 },
    { type: 'Suppression_Chief', count: 1 },
    { type: 'EMS_Chief', count: 1 },
  ],
  serviceZone,
});

const common = {
  dateRange: { startDate: '2024-06-01T05:00:00.000Z', endDate: '2024-06-03T05:00:00.000Z' },
  selectedIncidentFile: '',
  selectedStationFile: 'stations_with_apparatus.csv',
  responseTime: 320,
  maxDistance: 10,
  options: { coverageAnalysis: true, responseTimeAnalysis: true, resourceOptimization: false },
};

const inputs: Record<string, any> = {
  default: {
    ...common,
    stationData: 'default_stations',
    incidentType: 'ems_fire',
    models: { incident: 'historical_incidents', travelTime: 'OSRM', serviceTime: 'ml_based', dispatch: 'firebeats' },
    dispatchPolicy: 'firebeats',
    selectedServiceZoneFile: 'beats_shpfile.geojson',
    stations: [
      station('0', 'Station 01', 36.2293898, -86.75674762, 'Z0'),
      station('1', 'Station 02', 36.1626638, -86.7815849, 'Z1'),
      station('2', 'Station 03', 36.1408186, -86.8158287, 'Z2'),
    ],
  },
  custom: {
    ...common,
    stationData: 'custom_stations',
    incidentType: 'fire',
    models: { incident: 'synthetic_incidents', travelTime: 'INTERPOLATED', serviceTime: 'ml_based', dispatch: 'nearest' },
    dispatchPolicy: 'nearest',
    stations: [
      station('0', 'Station 01', 36.2293898, -86.75674762),
      station('1', 'New Station 1', 36.05, -86.9),  // the UI renumbers stations 0..n-1 (reassignStationIds)
    ],
  },
  optimized: {
    ...common,
    stationData: 'optimized_stations',
    incidentType: 'ems_fire',
    models: { incident: 'historical_incidents', travelTime: 'OSRM', serviceTime: 'empirical_servicetimes', dispatch: 'nearest' },
    dispatchPolicy: 'nearest',
    stations: [
      station('0', 'Station 01', 36.2293898, -86.75674762),
      station('1', 'Station 02', 36.1626638, -86.7815849),
    ],
  },
};

mkdirSync(FIXTURES, { recursive: true });
for (const [name, input] of Object.entries(inputs)) {
  const path = join(FIXTURES, `frontend_payload_${name}.json`);
  writeFileSync(path, JSON.stringify(toSimIntent(input), null, 2) + '\n');
  console.log(`wrote ${path}`);
}
