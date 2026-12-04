// Translate the UI's camelCase payload into the snake_case config that
// POST /api/jobs validates (backend/src/backend/schemas/sim.py SimConfig).
// The backend rejects unknown fields, so only the fields it reads are sent.

const day = (d: unknown): string | undefined => (d ? String(d).slice(0, 10) : undefined);

export function toSimIntent(p: any): any {
  const start = day(p.dateRange?.startDate);
  const end = day(p.dateRange?.endDate);
  return {
    models: {
      incident: p.models?.incident,
      travelTime: p.models?.travelTime,
      serviceTime: p.models?.serviceTime,
    },
    // The callers pass ISO strings (Date.toISOString()), so this is the UTC date.
    date_range: start && end ? { start_date: start, end_date: end } : undefined,
    incident_type: p.incidentType,
    dispatch_policy: p.dispatchPolicy,
    station_data: p.stationData,
    stations: p.stations?.map((s: any) => ({
      id: String(s.id),
      name: s.name,
      lat: s.lat,
      lon: s.lon,
      apparatus: (s.apparatus ?? []).filter((a: any) => a.count > 0),
      serviceZone: s.serviceZone,
    })),
    disable_ems: p.disable_ems ?? true,
  };
}
