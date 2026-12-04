#include <algorithm>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <vector>
#include <fstream>
#include <sstream>
#include <ctime>
#include <iomanip>
#include "io/loaders.h"
#include "enums.h"
#include "config/EnvLoader.h"
#include "objects/geometry.h"
#include "utils/error.h"
#include "utils/logger.h"
#include "utils/constants.h"
#include "objects/vehicle.h"
#include "objects/hospital.h"
#include "services/queries.h"
#include "services/chunks.h"
#include "objects/firestation.h"
#include "io/csv.h"

namespace loader {
EventQueue generateEvents(const std::vector<Incident>& incidents) {
    std::vector<Event> container;
    container.reserve(incidents.size());  // Preallocate memory for efficiency
    EventQueue events(std::greater<Event>(), std::move(container));

    for (size_t i = 0; i < incidents.size(); ++i) {
        int incidentIndex = incidents[i].incidentIndex;
        time_t reportTime = incidents[i].reportTime;
        Event incidentEvent = Event::createIncidentEvent(reportTime, incidentIndex);
        events.push(incidentEvent);
    }

    return events;
}

std::pair<std::vector<FireStation>, std::vector<Vehicle>> loadStationsFromCSV() {
    std::string filename = EnvLoader::getInstance()->get("APPARATUS_CSV_PATH");
    std::string bounds_path = EnvLoader::getInstance()->get("BOUNDS_GEOJSON_PATH");

    LOG_INFO("Loading stations from {} within bounds {}", filename, bounds_path);
    std::vector<Location> polygon = loadPolygonFromGeoJSON(bounds_path);

    std::vector<FireStation> stations;
    std::vector<Vehicle> vehicles;
    // StationID, Stations, lat, lon, address, then one count column per apparatus type.
    static const std::vector<std::string> kCountColumns = {
        "Engine_ID", "Truck", "Rescue", "Hazard", "Squad", "FAST", "Medic",
        "Brush", "Boat", "UTV", "REACH", "Suppression_Chief", "EMS_Chief"};
    const size_t kColumns = 5 + kCountColumns.size();

    CsvReader reader(filename, "APPARATUS_CSV_PATH");
    CsvRow row;
    if (!reader.next(row)) throw InputError("APPARATUS_CSV_PATH '" + filename + "' is empty");
    reader.requireColumns(row, kColumns);

    int vehicleIndex = 0;
    int _stationIndex = 0;
    while (reader.next(row)) {
        reader.requireColumns(row, kColumns);
        const auto& f = row.fields;
        int stationIndex = parseInt(f[0], filename, row.lineNo, "StationID");
        if (stationIndex != _stationIndex) {
            throw InvalidStationError(filename + ":" + std::to_string(row.lineNo) + ": StationID " + f[0] +
                                      ", expected " + std::to_string(_stationIndex));
        }
        std::string stationId = f[1];
        Location location;
        location.lat = parseDouble(f[2], filename, row.lineNo, "lat");
        location.lon = parseDouble(f[3], filename, row.lineNo, "lon");
        if (!isPointInPolygon(polygon, location)) {
            throw InputError(filename + ":" + std::to_string(row.lineNo) + ": station '" + stationId + "' at (" +
                             f[2] + "," + f[3] + ") is outside BOUNDS_GEOJSON_PATH " + bounds_path);
        }
        std::vector<int> counts;
        for (size_t c = 0; c < kCountColumns.size(); ++c) {
            counts.push_back(parseCount(f[5 + c], filename, row.lineNo, kCountColumns[c]));
        }
        int engine_count = counts[0], truck_count = counts[1], rescue_count = counts[2], hazard_count = counts[3],
            squad_count = counts[4], fast_count = counts[5], medic_count = counts[6], brush_count = counts[7],
            boat_count = counts[8], utv_count = counts[9], reach_count = counts[10],
            suppression_chief_count = counts[11], ems_chief_count = counts[12];

        std::vector<Vehicle> fireEngines = {};
        std::vector<Vehicle> trucks = {};
        std::vector<Vehicle> rescues = {};
        std::vector<Vehicle> hazards = {};
        std::vector<Vehicle> squads = {};
        std::vector<Vehicle> fasts = {};
        std::vector<Vehicle> brushes = {};
        std::vector<Vehicle> boats = {};
        std::vector<Vehicle> utvs = {};
        std::vector<Vehicle> reaches = {};
        std::vector<Vehicle> suppressionChiefs = {};
        std::vector<Vehicle> emsChiefs = {};

        std::vector<Vehicle> medics = {};

        // EMS are special case
        for (int i = 0; i < medic_count; i++) {
            Vehicle a = Vehicle(stationIndex, stationId,
                                  vehicleIndex++, location,
                                ApparatusType::Medic, 
                                  ApparatusStatus::Available);
            medics.emplace_back(a);
            vehicles.emplace_back(a);
        }

        // Loop through each apparatus type and create instances
        for (int i = 0; i < engine_count; i++) {
            Vehicle a = Vehicle(stationIndex, stationId,
                                vehicleIndex++, location,
                                ApparatusType::Engine, 
                                ApparatusStatus::Available);
            fireEngines.push_back(a);
            vehicles.emplace_back(a);
        }

        for (int i = 0; i < truck_count; i++) {
            Vehicle a = Vehicle(stationIndex, stationId,
                                vehicleIndex++, location,
                                ApparatusType::Truck, 
                                ApparatusStatus::Available);
            trucks.push_back(a);
            vehicles.emplace_back(a);
        }

        for (int i = 0; i < rescue_count; i++) {
            Vehicle a = Vehicle(stationIndex, stationId,
                                vehicleIndex++, location,
                                ApparatusType::Rescue, 
                                ApparatusStatus::Available);
            rescues.push_back(a);
            vehicles.emplace_back(a);
        }

        for (int i = 0; i < hazard_count; i++) {
            Vehicle a = Vehicle(stationIndex, stationId,
                                vehicleIndex++, location,
                                ApparatusType::Hazard, 
                                ApparatusStatus::Available);
            hazards.push_back(a);
            vehicles.emplace_back(a);
        }

        for (int i = 0; i < squad_count; i++) {
            Vehicle a = Vehicle(stationIndex, stationId,
                                vehicleIndex++, location,
                                ApparatusType::Squad, ApparatusStatus::Available);
            squads.push_back(a);
            vehicles.emplace_back(a);
        }

        for (int i = 0; i < fast_count; i++) {
            Vehicle a = Vehicle(stationIndex, stationId,
                                vehicleIndex++, location,
                                ApparatusType::Fast, 
                                ApparatusStatus::Available);
            fasts.push_back(a);
            vehicles.emplace_back(a);
        }

        for (int i = 0; i < brush_count; i++) {
            Vehicle a = Vehicle(stationIndex, stationId,
                                vehicleIndex++, location,
                                ApparatusType::Brush, 
                                ApparatusStatus::Available);
            brushes.push_back(a);
            vehicles.emplace_back(a);
        }

        for (int i = 0; i < boat_count; i++) {
            Vehicle a = Vehicle(stationIndex, stationId,
                                vehicleIndex++, location,
                                ApparatusType::Boat, 
                                ApparatusStatus::Available);
            boats.push_back(a);
            vehicles.emplace_back(a);
        }

        for (int i = 0; i < utv_count; i++) {
            Vehicle a = Vehicle(stationIndex, stationId,
                                vehicleIndex++, location,
                                ApparatusType::UTV, 
                                ApparatusStatus::Available);
            utvs.push_back(a);
            vehicles.emplace_back(a);
        }

        for (int i = 0; i < reach_count; i++) {
            Vehicle a = Vehicle(stationIndex, stationId,
                                vehicleIndex++, location,
                                ApparatusType::Reach, 
                                ApparatusStatus::Available);
            reaches.push_back(a);
            vehicles.emplace_back(a);
        }

        for (int i = 0; i < suppression_chief_count; i++) {
            Vehicle a = Vehicle(stationIndex, stationId,
                                vehicleIndex++, location,
                                ApparatusType::SuppressionChief,
                                ApparatusStatus::Available);
            suppressionChiefs.push_back(a);
            vehicles.emplace_back(a);
        }

        for (int i = 0; i < ems_chief_count; i++) {
            Vehicle a = Vehicle(stationIndex, stationId,
                                vehicleIndex++, location,
                                ApparatusType::EMSChief,
                                ApparatusStatus::Available);
            emsChiefs.push_back(a);
            vehicles.emplace_back(a);
        }

        FireStation fireStation(stationId,
                        stationIndex,
                        location);
        // station.setFacilityName(name);
        fireStation.addApparatusToMap(ApparatusType::Engine, fireEngines);
        fireStation.addApparatusToMap(ApparatusType::Truck, trucks);
        fireStation.addApparatusToMap(ApparatusType::Rescue, rescues);
        fireStation.addApparatusToMap(ApparatusType::Hazard, hazards);
        fireStation.addApparatusToMap(ApparatusType::Squad, squads);
        fireStation.addApparatusToMap(ApparatusType::Fast, fasts);
        fireStation.addApparatusToMap(ApparatusType::Brush, brushes);
        fireStation.addApparatusToMap(ApparatusType::Boat, boats);
        fireStation.addApparatusToMap(ApparatusType::UTV, utvs);
        fireStation.addApparatusToMap(ApparatusType::Reach, reaches);
        fireStation.addApparatusToMap(ApparatusType::SuppressionChief, suppressionChiefs);
        fireStation.addApparatusToMap(ApparatusType::EMSChief, emsChiefs);

        fireStation.addApparatusToMap(ApparatusType::Medic, medics);
        fireStation.updateApparatusCounts();
        stations.emplace_back(fireStation);
        LOG_DEBUG("Loaded station: {}", stationId);
        _stationIndex++;
    }

    if (stations.empty()) throw InputError("APPARATUS_CSV_PATH '" + filename + "' has no station rows");
    LOG_INFO("Loaded {} stations with {} vehicles from {}", stations.size(), vehicles.size(), filename);

    return std::make_pair(stations, vehicles);
}

IncidentCategory stringToIncidentCategory(const std::string& str) {
    if (str == "One") return IncidentCategory::One;
    if (str == "OneB") return IncidentCategory::OneB;
    if (str == "OneBM") return IncidentCategory::OneBM;
    if (str == "OneC") return IncidentCategory::OneC;
    if (str == "OneD") return IncidentCategory::OneD;
    if (str == "OneE") return IncidentCategory::OneE;
    if (str == "OneEM") return IncidentCategory::OneEM;
    if (str == "OneF") return IncidentCategory::OneF;
    if (str == "OneG") return IncidentCategory::OneG;
    if (str == "OneH") return IncidentCategory::OneH;
    if (str == "OneJ") return IncidentCategory::OneJ;
    if (str == "Two") return IncidentCategory::Two;
    if (str == "TwoM") return IncidentCategory::TwoM;
    if (str == "TwoMF") return IncidentCategory::TwoMF;
    if (str == "TwoA") return IncidentCategory::TwoA;
    if (str == "TwoB") return IncidentCategory::TwoB;
    if (str == "TwoC") return IncidentCategory::TwoC;
    if (str == "Three") return IncidentCategory::Three;
    if (str == "ThreeF") return IncidentCategory::ThreeF;
    if (str == "ThreeM") return IncidentCategory::ThreeM;
    if (str == "ThreeA") return IncidentCategory::ThreeA;
    if (str == "ThreeB") return IncidentCategory::ThreeB;
    if (str == "ThreeC") return IncidentCategory::ThreeC;
    if (str == "ThreeCM") return IncidentCategory::ThreeCM;
    if (str == "ThreeD") return IncidentCategory::ThreeD;
    if (str == "Four") return IncidentCategory::Four;
    if (str == "FourM") return IncidentCategory::FourM;
    if (str == "FourA") return IncidentCategory::FourA;
    if (str == "FourB") return IncidentCategory::FourB;
    if (str == "FourC") return IncidentCategory::FourC;
    if (str == "Five") return IncidentCategory::Five;
    if (str == "FiveA") return IncidentCategory::FiveA;
    if (str == "Six") return IncidentCategory::Six;
    if (str == "Seven") return IncidentCategory::Seven;
    if (str == "SevenB") return IncidentCategory::SevenB;
    if (str == "SevenBM") return IncidentCategory::SevenBM;
    if (str == "Eight") return IncidentCategory::Eight;
    if (str == "EightA") return IncidentCategory::EightA;
    if (str == "EightB") return IncidentCategory::EightB;
    if (str == "EightC") return IncidentCategory::EightC;
    if (str == "EightD") return IncidentCategory::EightD;
    if (str == "EightE") return IncidentCategory::EightE;
    if (str == "EightF") return IncidentCategory::EightF;
    if (str == "EightG") return IncidentCategory::EightG;
    if (str == "Nine") return IncidentCategory::Nine;
    if (str == "Ten") return IncidentCategory::Ten;
    if (str == "Eleven") return IncidentCategory::Eleven;
    if (str == "ElevenA") return IncidentCategory::ElevenA;
    if (str == "ElevenB") return IncidentCategory::ElevenB;
    if (str == "Thirteen") return IncidentCategory::Thirteen;
    if (str == "Fourteen") return IncidentCategory::Fourteen;
    if (str == "Fifteen") return IncidentCategory::Fifteen;
    if (str == "Sixteen") return IncidentCategory::Sixteen;
    if (str == "Eighteen") return IncidentCategory::Eighteen;
    return IncidentCategory::Invalid;
}

std::vector<Incident> loadIncidentsFromCSV() {
    std::string filename = EnvLoader::getInstance()->get("INCIDENTS_CSV_PATH");
    std::string bounds_path = EnvLoader::getInstance()->get("BOUNDS_GEOJSON_PATH");
    LOG_INFO("Loading incidents from {} within bounds {}", filename, bounds_path);
    std::vector<Location> polygon = loadPolygonFromGeoJSON(bounds_path);
    std::vector<Incident> incidents;

    // incident_id, lat, lon, incident_type, incident_level, datetime, category
    CsvReader reader(filename, "INCIDENTS_CSV_PATH");
    CsvRow row;
    if (!reader.next(row)) throw InputError("INCIDENTS_CSV_PATH '" + filename + "' is empty");
    reader.requireColumns(row, 7);

    std::unordered_set<int> seenIDs;
    std::vector<int> duplicateIds;
    int outOfBounds = 0;
    int index = 0;
    while (reader.next(row)) {
        reader.requireColumns(row, 7);
        const auto& f = row.fields;
        std::string where = filename + ":" + std::to_string(row.lineNo);
        int id = parseInt(f[0], filename, row.lineNo, "incident_id");
        Location location;
        location.lat = parseDouble(f[1], filename, row.lineNo, "lat");
        location.lon = parseDouble(f[2], filename, row.lineNo, "lon");
        const std::string& type = f[3];
        const std::string& level = f[4];
        const std::string& datetime_str = f[5];
        const std::string& category = f[6];

        // The datetime is UTC; parsing it back must give the same fields (rejects 2024-02-30).
        std::tm tm = {};
        std::istringstream datetime_ss(datetime_str);
        datetime_ss >> std::get_time(&tm, "%Y-%m-%d %H:%M:%S");
        std::tm parsed = tm;
        time_t unix_time = timegm(&tm);
        std::tm back = {};
        if (datetime_ss.fail() || !(datetime_ss >> std::ws).eof() || gmtime_r(&unix_time, &back) == nullptr ||
            back.tm_year != parsed.tm_year || back.tm_mon != parsed.tm_mon || back.tm_mday != parsed.tm_mday ||
            back.tm_hour != parsed.tm_hour || back.tm_min != parsed.tm_min || back.tm_sec != parsed.tm_sec) {
            throw InputError(where + ": bad datetime '" + datetime_str + "' (expected YYYY-MM-DD HH:MM:SS)");
        }

        IncidentCategory icategory = stringToIncidentCategory(category);
        if (icategory == IncidentCategory::Invalid) {
            throw InputError(where + ": column 'category' value '" + category + "' is not a known incident category");
        }

        IncidentLevel ilevel;
        if (level == constants::INCIDENT_LEVEL_LOW) {
            ilevel = IncidentLevel::Low;
        } else if (level == constants::INCIDENT_LEVEL_MODERATE) {
            ilevel = IncidentLevel::Moderate;
        } else if (level == constants::INCIDENT_LEVEL_HIGH) {
            ilevel = IncidentLevel::High;
        } else if (level == constants::INCIDENT_LEVEL_CRITICAL) {
            ilevel = IncidentLevel::Critical;
        } else {
            throw InputError(where + ": column 'incident_level' value '" + level +
                             "' is not one of Low|Moderate|High|Critical");
        }

        if (!isPointInPolygon(polygon, location)) {
            outOfBounds++;
            continue;
        }
        if (!seenIDs.insert(id).second) {
            duplicateIds.push_back(id);
            continue;
        }

        IncidentType itype = mapIncidentType(type);
        incidents.emplace_back(index, id, location.lat, location.lon, itype, ilevel, unix_time, icategory);
        incidents.back().incident_type_str = type;
        index++;
    }

    LOG_INFO("Loaded {} incidents from {}", incidents.size(), filename);
    if (outOfBounds > 0) {
        LOG_WARN("Ignored {} incidents outside BOUNDS_GEOJSON_PATH {}", outOfBounds, bounds_path);
    } else {
        LOG_INFO("Ignored 0 incidents outside the bounds");
    }
    if (!duplicateIds.empty()) {
        std::string first;
        for (size_t k = 0; k < duplicateIds.size() && k < 5; ++k) first += (k ? ", " : "") + std::to_string(duplicateIds[k]);
        LOG_WARN("Ignored {} rows with a duplicate incident_id (first: {})", duplicateIds.size(), first);
    }
    return incidents;
}

void appendTerminalIncident(std::vector<Incident>& incidents) {
    if (incidents.empty()) throw std::logic_error("appendTerminalIncident: no incidents");
    auto byReportTime = [](const Incident& a, const Incident& b) { return a.reportTime < b.reportTime; };
    auto byId = [](const Incident& a, const Incident& b) { return a.incident_id < b.incident_id; };
    Incident terminal = *std::max_element(incidents.begin(), incidents.end(), byReportTime);
    terminal.originalReportTime += 86400;  // one day later
    terminal.reportTime += 86400;
    terminal.incident_id = std::max_element(incidents.begin(), incidents.end(), byId)->incident_id + 1;
    terminal.incidentIndex = static_cast<int>(incidents.size());
    terminal.isTerminal = true;
    incidents.push_back(terminal);
}

// TODO: Add checking if the binary files already exist, if so, load them instead of generating them again.
void preComputingMatrices(std::vector<FireStation>& stations, 
                          std::vector<Incident>& incidents,
                          std::vector<Vehicle>& vehicles) {
    LOG_INFO("Starting Precomputation...");
    //spdlog::stopwatch sw;
    // Additional logic can be added here
    std::shared_ptr<EnvLoader> env = EnvLoader::getInstance();
    std::string beats_shapefile_path = env->get(constants::BEATS_SHAPEFILE_PATH);
    std::string osrmUrl_ = env->get("BASE_OSRM_URL");

    std::string cause = checkOSRM(osrmUrl_);
    if (!cause.empty()) {
        throw OSRMError("OSRM health check failed for BASE_OSRM_URL=" + osrmUrl_ +
                        " (route between -86.7844,36.1659 and -86.8005,36.1447; the OSRM region must contain "
                        "them): " + cause);
    }
    LOG_INFO("OSRM at {} is reachable", osrmUrl_);

    auto [_stations, _vehicles] = loadStationsFromCSV();
    stations = std::move(_stations);
    // Note: Type conversion may be needed here if Vehicle != Apparatus
    vehicles = std::move(_vehicles);

    incidents = loadIncidentsFromCSV();

    // START Adding zones per incident (maybe costly?)
    std::vector<std::pair<int, Polygon>> polygonWithZoneID = loadServiceZonesFromGeojson(beats_shapefile_path);
    std::vector<Polygon> polygons;
    polygons.reserve(polygonWithZoneID.size());
    for (const auto& pair : polygonWithZoneID) {
        polygons.emplace_back(pair.second);
    }
    std::vector<Point> points;
    points.reserve(incidents.size());  // Preallocate memory for efficiency
    for (auto& incident : incidents) {
        points.emplace_back(Point(incident.lon, incident.lat));
    }
    auto results = getPointToPolygonIndices(points, polygons);
    int notThere = 0;
    for (size_t i = 0; i < results.size(); ++i) {
        if (results[i]) {
            int zoneIndex = polygonWithZoneID.at(*results[i]).first;
            incidents.at(i).zoneIndex = zoneIndex;
        } else {    
            notThere++;
        }
    }
    LOG_INFO("{} incidents are in a service zone and {} are in none", results.size() - notThere, notThere);
    // END Adding zones per incident (maybe costly?)

    std::vector<Location> sources;
    sources.reserve(stations.size());  // Preallocate memory for efficiency
    for (const auto& station : stations) {
        sources.emplace_back(station.getLocation());
    }
    std::vector<Location> destinations;
    destinations.reserve(incidents.size());  // Preallocate memory for efficiency
    for (const auto& incident : incidents) {
        destinations.emplace_back(incident.getLocation());
    }
}

std::vector<Hospital> loadHospitalsFromCSV(const std::string& path) {
    std::string filename = path.empty()
        ? EnvLoader::getInstance()->get(constants::HOSPITALS_CSV_PATH)
        : path;
    std::vector<Hospital> hospitals;

    // Index, ID, Name, lat, lon, visit_count
    CsvReader reader(filename, "HOSPITALS_CSV_PATH");
    CsvRow row;
    if (!reader.next(row)) throw InputError("HOSPITALS_CSV_PATH '" + filename + "' is empty");
    reader.requireColumns(row, 6);
    while (reader.next(row)) {
        reader.requireColumns(row, 6);
        const auto& f = row.fields;
        int index = parseInt(f[0], filename, row.lineNo, "Index");
        if (index != static_cast<int>(hospitals.size())) {
            throw InputError(filename + ":" + std::to_string(row.lineNo) + ": Index " + f[0] + ", expected " +
                             std::to_string(hospitals.size()));
        }
        Location location(parseDouble(f[3], filename, row.lineNo, "lat"),
                          parseDouble(f[4], filename, row.lineNo, "lon"));
        int visitCount = parseCount(f[5], filename, row.lineNo, "visit_count");
        hospitals.emplace_back(index, f[1], location, f[2], visitCount);
    }
    if (hospitals.empty()) throw InputError("HOSPITALS_CSV_PATH '" + filename + "' has no hospital rows");

    LOG_INFO("Loaded {} hospitals", hospitals.size());
    return hospitals;
}

} // namespace loader

