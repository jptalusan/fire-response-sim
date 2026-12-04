#include "policy/firebeats_dispatch.h"
#include "models/travel_time_model.h"
#include "services/chunks.h"
#include "utils/error.h"
#include "utils/logger.h"
#include <fstream>
#include <memory>
#include "io/csv.h"
#include <unordered_set>

// Firebeats naming convention is a bit confusing. and currently this is incomplete.
// Check the preprocess notebook for a list of beats that I have no idea what they mean (DSOP,BAR,HQ, etc.)
FireBeatsDispatch::FireBeatsDispatch(TravelTimeModel& travelTimeModel,
                                     const std::string& fireBeatsMatrixPath,
                                     const std::string& zoneIDToNameMapPath,
                                     std::vector<FireStation> fireStations)
    : DispatchPolicy(std::move(fireStations), travelTimeModel),
      fireBeatsMatrix_(nullptr)  {
        fireBeatsMatrix_ = getFireBeats(fireBeatsMatrixPath, fireBeatsHeight_, fireBeatsWidth_);
        beatsIndexToNameMap_ = readZoneIndexToNameMapCSV(zoneIDToNameMapPath);

        // Columns are zones and rows hold station indices (-1 = none), so check both against the inputs.
        for (const auto& [zoneIndex, name] : beatsIndexToNameMap_) {
            if (zoneIndex >= fireBeatsWidth_) {
                throw InputError(fireBeatsMatrixPath + ": has " + std::to_string(fireBeatsWidth_) +
                                 " zone columns but ZONE_MAP_PATH " + zoneIDToNameMapPath + " has zone " +
                                 std::to_string(zoneIndex) + " ('" + name + "')");
            }
        }
        for (int i = 0; i < fireBeatsWidth_ * fireBeatsHeight_; ++i) {
            int station = fireBeatsMatrix_[i];
            if (station < -1 || station >= static_cast<int>(fireStations_.size())) {
                throw InputError(fireBeatsMatrixPath + ": row " + std::to_string(i / fireBeatsWidth_) + " zone " +
                                 std::to_string(i % fireBeatsWidth_) + " names station index " +
                                 std::to_string(station) + ", but APPARATUS_CSV_PATH has " +
                                 std::to_string(fireStations_.size()) + " stations");
            }
        }
        LOG_INFO("FireBeats matrix loaded with dimensions: {}x{} from {}", fireBeatsWidth_, fireBeatsHeight_,
                 fireBeatsMatrixPath);
    }

FireBeatsDispatch::~FireBeatsDispatch() {
    delete[] fireBeatsMatrix_; // Clean up the fire beats data if it was allocated
}

// Relies on the preprocessed bin, if its not correct then the key suddenly has the string "Station", that means it failed.
/*
Essentially reading a row: run(station) x col: zones(beats) matrix.
signifying the order or stations for each fire beats. -1 means there is no more station allocated there.
[[ 0  8  8 ... 12  7  7]
 [23 25 25 ...  7 10  3]
 [ 1 18 18 ...  3  3 12]
*/
int* FireBeatsDispatch::getFireBeats(const std::string& filename, int& height, int& width) const {
    std::ifstream in(filename, std::ios::binary);
    if (!in) {
        throw InputError("Cannot open FIREBEATS_MATRIX_PATH '" + filename + "'");
    }
    in.read(reinterpret_cast<char*>(&width), sizeof(int));
    in.read(reinterpret_cast<char*>(&height), sizeof(int));
    if (in.gcount() != sizeof(int)) {
        throw InputError(filename + ": expected an 8-byte width and height header");
    }
    if (width <= 0 || height <= 0 || width > 10000 || height > 10000) {
        throw InputError(filename + ": invalid matrix dimensions " + std::to_string(width) + "x" +
                         std::to_string(height));
    }
    LOG_DEBUG("FireBeats matrix width: {}, height: {}", width, height);

    const std::streamsize expected = static_cast<std::streamsize>(sizeof(int)) * width * height;
    std::unique_ptr<int[]> data(new int[static_cast<size_t>(width) * height]);
    in.read(reinterpret_cast<char*>(data.get()), expected);
    if (in.gcount() != expected) {
        throw InputError(filename + ": expected " + std::to_string(expected) + " bytes, got " +
                         std::to_string(in.gcount()));
    }
    in.peek();
    if (!in.eof()) {
        throw InputError(filename + ": has bytes after the " + std::to_string(width) + "x" +
                         std::to_string(height) + " matrix");
    }
    return data.release();
}

 /**
 * @brief Determines the best station to dispatch to an unresolved incident.
 *
 * This function retrieves the next unresolved incident from the simulation state,
 * gathers the locations of all stations, and queries the OSRM service to obtain
 * travel times from each station to the incident location. It is designed to help
 * select the nearest available station for dispatching resources.
 *
 * Steps:
 * @note 1. Retrieve the next unresolved incident from the state.
 * @note 2. Collect all station locations from the state.
 * @note 3. (Planned) Select the station with the lowest travel time and available trucks.
 * @note 4. (Planned) Emit a station_action event for dispatch.
 *
 * @param state The current simulation state, containing incidents and stations.
 * @return The incident ID of the unresolved incident (placeholder; will return station ID in future).
 */
// TODO: This function is gigantic!!!
const std::vector<Action> FireBeatsDispatch::getAction(const State& state) const {
    std::vector<Action> actions = {};
    if (!state.newIncident_.has_value()) {
        return actions;
    }
    const Incident& incident = state.newIncident_.value();

    // Maybe this is expensive
    std::vector<Location> emsVehicleLocations;
    std::vector<Vehicle> emsVehicles;

    for (const auto& station : fireStations_) {
        std::vector<int> _emsVehicleIds = station.getAvailableApparatus(ApparatusType::Medic);
        
        // Add vehicles from this station to the overall collection
        for (const auto& vehicleId : _emsVehicleIds) {
            // std::cout << "Found EMS Vehicle ID: " << vehicleId << " at Station: " << station.getStationId() << std::endl;
            const Vehicle& vehicle = state.getConstVehicleList().at(vehicleId);
            if (vehicle.getStatus() != ApparatusStatus::Available) {
                continue; // Skip non-available vehicles
            }
            emsVehicles.push_back(vehicle);
            emsVehicleLocations.push_back(vehicle.getCurrentLocation());
        }
    }

    int zoneIndex = incident.zoneIndex;
    // Check if the zone index is valid
    if (beatsIndexToNameMap_.find(zoneIndex) == beatsIndexToNameMap_.end()) {
        LOG_DEBUG("Invalid zone index: {} for incident {}. Skipping incident.", zoneIndex, incident.incident_id);
        // Return a special "skip" action to indicate this incident should be skipped
        Action skipAction = Action::createDoNothingAction();
        skipAction.shouldSkipIncident = true;
        return std::vector<Action>{skipAction};
    }

    // Given the zoneIndex (or beats ID like 38R4, find the column for that which is the order of first to last station in the beats)
    std::vector<int> beatStationIndices = getColumn(fireBeatsMatrix_, fireBeatsWidth_, fireBeatsHeight_, zoneIndex);

    std::unordered_map<ApparatusType, int> remainingNeeded = getRemainingApparatusNeeded(incident);
    
    // TODO: Check if this matches.
    std::vector<std::vector<double>> tableMatrix = 
        travelTimeModel_.getTravelTimeMatrix(fireStationLocations_, 
                                             std::vector{incident.getLocation()});
    const std::vector<double> durationColumn = getColumn(tableMatrix, size_t(0));

    std::vector<std::vector<double>> emsMatrix = 
        travelTimeModel_.getTravelTimeMatrix(emsVehicleLocations, 
                                             std::vector{incident.getLocation()});
    const std::vector<double> emsDurationColumn = getColumn(emsMatrix, size_t(0));
    std::vector<int> emsSortedIndices = getSortedIndicesByDuration(emsDurationColumn);

    // Track dispatched vehicles to prevent double-dispatch (actions are batched,
    // so vehicle status isn't updated until takeActions() processes them)
    std::unordered_set<int> dispatchedVehicleIds;

    for (const auto& [type, neededCount] : remainingNeeded) {
        int dispatchedCount = 0;
        bool enoughDispatched = false;
        if (type == ApparatusType::Medic) { // For EMS
            for (int index : emsSortedIndices) {
                if (index < 0) {
                    LOG_DEBUG("[{}] No more available {}, Dispatched {}, needed {}", utils::formatTime(state.getSystemTime()), to_string(type), dispatchedCount, neededCount);
                    continue;
                }

                const Vehicle& vehicle = emsVehicles.at(index);
                if (vehicle.getStatus() != ApparatusStatus::Available) {
                    continue; // Skip non-available vehicles
                }
                if (dispatchedVehicleIds.count(vehicle.getVehicleId())) {
                    continue; // Already dispatched this vehicle in this round
                }
                // Dispatch this vehicle
                Action action = Action::createDispatchAction(vehicle.getStationIndex(),
                                                             incident.incidentIndex,
                                                             vehicle.getVehicleId(),
                                                             type, 1, emsDurationColumn[index]);
                actions.push_back(action);
                dispatchedVehicleIds.insert(vehicle.getVehicleId());
                dispatchedCount++;
                if (dispatchedCount >= neededCount) {
                    break; // Already dispatched enough of this type
                }
            }
        } else { // Fire apparatus
            for (const auto& index : beatStationIndices) {

                if (index < 0) {
                    LOG_DEBUG("[{}] No more available {}, Dispatched {}, needed {}", utils::formatTime(state.getSystemTime()), to_string(type), dispatchedCount, neededCount);
                    continue;
                }
                const FireStation& station = state.getAllStations().at(index);

                std::vector<int> vehicleIds = station.getAvailableApparatus(type);
                // Add vehicles from this station to the overall collection
                for (const auto& vehicleId : vehicleIds) {
                    if (dispatchedVehicleIds.count(vehicleId)) {
                        continue; // Already dispatched this vehicle in this round
                    }
                    const Vehicle& vehicle = state.getConstVehicleList().at(vehicleId);
                    if (vehicle.getStatus() != ApparatusStatus::Available) {
                        continue; // Skip non-available vehicles
                    }
                    // Dispatch this vehicle
                    Action action = Action::createDispatchAction(vehicle.getStationIndex(),
                                                                incident.incidentIndex,
                                                                vehicle.getVehicleId(),
                                                                type, 1, durationColumn[index]);
                    actions.push_back(action);
                    dispatchedVehicleIds.insert(vehicleId);
                    dispatchedCount++;
                    if (dispatchedCount >= neededCount) {
                        enoughDispatched = true;
                        break; // Already dispatched enough of this type
                    }
                }

                if (enoughDispatched) {
                    break; // Already dispatched enough of this type
                }
            }
        }
    }

    return actions;
}

/*
Reads a CSV with the following format.
ZoneID,Zone Name
0,01
1,10
2,10A
3,10B
4,10C
5,10D
6,10E
7,10F
8,11
9,11B
10,11C
11,11D
12,11E
*/
std::unordered_map<int, std::string> FireBeatsDispatch::readZoneIndexToNameMapCSV(const std::string &filename) const {
    std::unordered_map<int, std::string> zoneMap;
    CsvReader reader(filename, "ZONE_MAP_PATH");
    CsvRow row;
    if (!reader.next(row)) throw InputError("ZONE_MAP_PATH '" + filename + "' is empty");
    reader.requireColumns(row, 2);
    while (reader.next(row)) {
        reader.requireColumns(row, 2);
        int zoneID = parseInt(row.fields[0], filename, row.lineNo, "ZoneID");
        if (zoneID < 0) {
            throw InputError(filename + ":" + std::to_string(row.lineNo) + ": ZoneID " + row.fields[0] + " is negative");
        }
        if (!zoneMap.emplace(zoneID, row.fields[1]).second) {
            throw InputError(filename + ":" + std::to_string(row.lineNo) + ": ZoneID " + row.fields[0] +
                             " appears more than once");
        }
    }
    if (zoneMap.empty()) throw InputError("ZONE_MAP_PATH '" + filename + "' has no rows");
    LOG_DEBUG("Loaded {} zone names from {}", zoneMap.size(), filename);
    return zoneMap;
}
