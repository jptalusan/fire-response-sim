#include "models/fire_model.h"
#include "simulator/simulator.h"
#include "policy/nearest_dispatch.h"
#include "policy/firebeats_dispatch.h"
#include "models/incident_model.h"
#include "models/travel_time_model.h"
#include "models/ems_service_model.h"
#include "objects/geometry.h"
#include "utils/constants.h"
#include "utils/logger.h"
#include "utils/helpers.h"
#include "io/loaders.h"
#include "config/cli.h"
#include "utils/error.h"
#include "services/chunks.h"
#include <memory>
#include <iostream>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <nlohmann/json.hpp>
#include "environment/environment_model.h"


using json = nlohmann::json;

// Builds the configuration, validates it, then runs the simulation. Sets phase to Running once
// the simulation loop starts, so main can pick the exit code.
static int run(int argc, char* argv[], Phase& phase) {
    auto start = std::chrono::steady_clock::now();
    // With no arguments the simulator reads ../.env, as it always has.
    json config = argc == 1 ? json{{"ENV_PATH", "../.env"}} : parseArguments(argc, argv);
    if (config.contains("ENV_PATH")) {
        std::string env_path = config["ENV_PATH"].get<std::string>();
        EnvLoader::init(env_path, "file");
        json merged = defaultConfig();
        for (const auto& [key, value] : EnvLoader::getInstance()->values()) merged[key] = value;
        config = merged;
    }
    EnvLoader::init(config.dump(), "json");
    std::shared_ptr<EnvLoader> env = EnvLoader::getInstance();
    validateConfig(*env);

    utils::Logger::init("fire_simulator");
    LOG_INFO("Starting Fire Simulator...");
    logResolvedConfig(*env);

    // Additional logic can be added here
    std::string incidents_path = env->get(constants::INCIDENTS_CSV_PATH);

    std::vector<Incident> incidents = {};
    std::vector<FireStation> stations = {};
    std::vector<Vehicle> vehicles = {};
    loader::preComputingMatrices(stations, incidents, vehicles);

    // INTERPOLATED has a travel time only to a point in a zone of BEATS_SHAPEFILE_PATH.
    if (env->get(constants::POLICY_TRAVEL_TIME_MODEL) == constants::POLICY_INTERPOLATED) {
        std::vector<std::string> outside;
        for (const Incident& incident : incidents) {
            if (incident.zoneIndex < 0) outside.push_back(std::to_string(incident.incident_id));
        }
        if (!outside.empty()) {
            std::string first = utils::joinFirst(outside, ", ", 5);
            throw InputError(std::to_string(outside.size()) + " incidents are in no zone of BEATS_SHAPEFILE_PATH " +
                             env->get(constants::BEATS_SHAPEFILE_PATH) + "; INTERPOLATED needs every incident in a zone (first: " +
                             first + ")");
        }
    }


    EventQueue events = loader::generateEvents(incidents);

    State initial_state;
    initial_state.addStations(stations);
    initial_state.setVehicleList(vehicles);

    std::string policy_name = env->get(constants::POLICY_DISPATCH);
    std::string fire_model_type = env->get(constants::POLICY_FIRE_MODEL);
    std::string incident_model_type = env->get(constants::POLICY_INCIDENT_MODEL);
    std::string travel_time_model_type = env->get(constants::POLICY_TRAVEL_TIME_MODEL);

    std::unique_ptr<DispatchPolicy> policy;
    std::unique_ptr<ServiceTimeAndApparatusModel> fireModel;
    std::unique_ptr<IncidentModel> incidentModel;
    std::unique_ptr<TravelTimeModel> travelTimeModel;

    int seed = std::stoi(env->get(constants::RANDOM_SEED));
    std::string plan_path = env->get(constants::RESPONSE_PLAN_CSV_PATH);
    if (fire_model_type == "HISTORICAL") {
        LOG_INFO("Using Historical Fire Model.");
        std::string resolution_stats_path = env->get(constants::RESOLUTION_STATS_CSV_PATH);
        fireModel = std::make_unique<HistoricalFireModel>(seed, plan_path, resolution_stats_path);
    } else if (fire_model_type == "ML") {
        LOG_INFO("Using ML Fire Model.");
        std::string model_path = env->get(constants::MODEL_PATH);
        std::string features_path = env->get(constants::FEATURES_PATH);
        fireModel = std::make_unique<MLFireModel>(seed, model_path, features_path, plan_path);
    } else {
        throw std::runtime_error("Only HISTORICAL or ML fire model supported");
    }

    if (travel_time_model_type == constants::POLICY_OSRM) {
        LOG_INFO("Using OSRM Travel Time Model.");
        travelTimeModel = std::make_unique<OSRMTravelTimeModel>(
            env->get("BASE_OSRM_URL")
        );
    } else if (travel_time_model_type == constants::POLICY_INTERPOLATED) {
        LOG_INFO("Using Interpolated Travel Time Model.");
        auto interpolated = std::make_unique<InterpolatedTravelTimeModel>(
            env->get("MEAN_MATRIX_PATH"),
            env->get("STD_MATRIX_PATH"),
            env->get("ZONE_INFO_PATH"),
            seed
        );
        // Vehicles return to their station, so every station needs a zone (fire and EMS runs alike).
        std::vector<std::pair<std::string, Location>> stationPlaces;
        for (const FireStation& station : stations) stationPlaces.emplace_back(station.getStationId(), station.getLocation());
        interpolated->requireInZones(stationPlaces, "station", "APPARATUS_CSV_PATH " + env->get("APPARATUS_CSV_PATH"));
        travelTimeModel = std::move(interpolated);
    } else {
        throw std::runtime_error("Only OSRM or INTERPOLATED travel time model supported");
    }

    if (incident_model_type == constants::POLICY_EMPIRICAL) {
        LOG_INFO("Using Empirical Incident Model.");
        incidentModel = std::make_unique<EmpiricalIncidentModel>(*fireModel);
        if (incidents.empty()) {
            throw InputError("No incidents loaded from " + env->get(constants::INCIDENTS_CSV_PATH) +
                             " (check its rows and BOUNDS_GEOJSON_PATH " + env->get("BOUNDS_GEOJSON_PATH") + ")");
        }
        // Every category must have a RESPONSE_PLAN_CSV_PATH row; check now so a gap is an input error (exit 2).
        for (const Incident& incident : incidents) {
            fireModel->calculateApparatusCount(incident);
        }
        loader::appendTerminalIncident(incidents);
        incidentModel->load(incidents);
    } else {
        throw std::runtime_error("Only EMPIRICAL incident model supported");
    }

    // Dispatch policy needs the fire stations and travel time model
    if (policy_name == constants::POLICY_NEAREST) {
        LOG_INFO("Using {} dispatching policy", policy_name);
        policy = std::make_unique<NearestDispatch>(stations, *travelTimeModel);
    } else if (policy_name == constants::POLICY_FIREBEATS) {
        LOG_INFO("Using {} dispatching policy", policy_name);
        policy = std::make_unique<FireBeatsDispatch>(
            *travelTimeModel,
            env->get(constants::FIREBEATS_MATRIX_PATH),
            env->get(constants::ZONE_MAP_PATH),
            stations
        );
    } else {
        throw std::runtime_error("Only FIREBEATS or NEAREST policy supported");
    }

    EnvironmentModel environment_model(*fireModel);

    // Check if EMS is disabled
    bool disableEms = env->get(constants::DISABLE_EMS) == "true";  // validateConfig allows only true|false
    if (disableEms) {
        LOG_INFO("EMS operations DISABLED - simulation will focus on non-medic apparatus only.");
    }

    // Tell the incident model to strip medic requirements when EMS is disabled
    if (auto* empiricalModel = dynamic_cast<EmpiricalIncidentModel*>(incidentModel.get())) {
        empiricalModel->setDisableEms(disableEms);
    }

    // Create and initialize EMS Service Model
    std::unique_ptr<EMSServiceModel> emsServiceModel;

    // Use HistoricalEMSServiceModel by default
    auto historicalEmsModel = std::make_unique<HistoricalEMSServiceModel>(seed);

    if (!disableEms) {
        // validateConfig has checked that every EMS file below is readable.
        std::string hospitals_path = env->get(constants::HOSPITALS_CSV_PATH);
        std::vector<Hospital> hospitals = loader::loadHospitalsFromCSV(hospitals_path);
        initial_state.setHospitals(hospitals);
        LOG_INFO("Loaded {} hospitals from {}", hospitals.size(), hospitals_path);
        if (auto* interpolated = dynamic_cast<InterpolatedTravelTimeModel*>(travelTimeModel.get())) {
            std::vector<std::pair<std::string, Location>> hospitalPlaces;
            for (const Hospital& hospital : hospitals) hospitalPlaces.emplace_back(hospital.getName(), hospital.getLocation());
            interpolated->requireInZones(hospitalPlaces, "hospital", "HOSPITALS_CSV_PATH " + hospitals_path);
        }

        historicalEmsModel->loadSceneTimeStats(env->get(constants::EMS_SCENE_TIME_STATS_PATH));
        historicalEmsModel->loadTransportStats(env->get(constants::EMS_TRANSPORT_STATS_PATH));
        historicalEmsModel->loadHospitalTimeStats(env->get(constants::HOSPITAL_TIME_STATS_PATH));
        historicalEmsModel->loadZoneHospitalProbs(env->get(constants::ZONE_HOSPITAL_PROBS_PATH), hospitals);
        historicalEmsModel->setZoneBeatNames(loadZoneBeatNames(env->get(constants::BEATS_SHAPEFILE_PATH)));
        historicalEmsModel->warnIncidentsWithoutHospitalRow(incidents);
        historicalEmsModel->loadSceneTimeCouplingParams(env->get(constants::SCENE_TIME_COUPLING_PARAMS_PATH));
        historicalEmsModel->loadHospitalTimeByDest(env->get(constants::HOSPITAL_TIME_BY_DEST_PATH));
        historicalEmsModel->loadMultiMedicTransportDist(env->get(constants::MULTI_MEDIC_TRANSPORT_DIST_PATH));
    }

    emsServiceModel = std::move(historicalEmsModel);

    Simulator simulator(initial_state, *incidentModel, *travelTimeModel, environment_model, *policy, *emsServiceModel);
    phase = Phase::Running;
    initial_state = simulator.reset();
    size_t max_steps = std::max<size_t>(25000, 50 * incidents.size());
    if (!simulator.run(max_steps)) {
        throw std::runtime_error("simulation stopped at step cap " + std::to_string(max_steps) + ": " +
                                 std::to_string(simulator.doneIncidents_.size()) + " of " +
                                 std::to_string(incidents.size()) + " incidents processed");
    }

    size_t emsOnlySkipped = incidentModel->emsOnlySkipped();
    if (simulator.doneIncidents_.empty()) {
        throw std::runtime_error("no incident was simulated: all " + std::to_string(incidents.size()) +
                                 " incidents were skipped (" + std::to_string(simulator.skippedIncidents()) +
                                 " in no FIREBEATS dispatch zone, " + std::to_string(emsOnlySkipped) +
                                 " EMS-only with DISABLE_EMS=true)");
    }
    if (simulator.skippedIncidents() > 0) {
        LOG_WARN("{} of {} incidents were skipped because they are in no FIREBEATS dispatch zone",
                 simulator.skippedIncidents(), incidents.size());
    }
    if (emsOnlySkipped > 0) {
        LOG_INFO("{} of {} incidents were skipped because they need only EMS units and DISABLE_EMS=true",
                 emsOnlySkipped, incidents.size());
    }
    fireModel->logRunSummary();
    simulator.writeIncidentReport();
    simulator.writeActionReport(initial_state);
    if (!disableEms) {
        simulator.writeEMSTransportReport();
    }
    // Too much data
    // simulator.writeVehicleReport();
    
    double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    LOG_INFO("Simulation completed successfully: {} incidents loaded, {} processed, {} skipped, {:.1f} s; reports {} and {}",
             incidents.size(), simulator.doneIncidents_.size(), simulator.skippedIncidents(), seconds,
             env->get("REPORT_CSV_PATH"), env->get("STATION_REPORT_CSV_PATH"));

    // No need to delete fireModel, unique_ptr handles it automatically

    // Call Python script after simulation finishes
    if (argc > 1 && std::string(argv[1]) == "--run-python") {
        std::string python_path = env->get("PYTHON_PATH");

        int status = std::system((python_path + " ../scripts/process_csv.py").c_str());

        if (status != 0) {
            throw std::runtime_error("--run-python: '" + python_path + " ../scripts/process_csv.py' exited with status " +
                                     std::to_string(status));
        }
        LOG_INFO("GeoJSON generated successfully.");
        return 0;
    } else {
        LOG_INFO("Skipping CSV generation as per command line argument.");
        return 0;
    }
}

int main(int argc, char* argv[]) {
    Phase phase = Phase::Setup;
    try {
        return run(argc, argv, phase);
    } catch (const HelpRequested&) {
        printUsage(argv[0]);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FATAL: " << e.what() << std::endl;
        if (spdlog::default_logger_raw() != nullptr) {
            try {
                spdlog::default_logger_raw()->critical("FATAL: {}", e.what());
            } catch (...) {
            }
        }
        spdlog::shutdown();
        return exitCodeFor(e, phase);
    } catch (...) {
        std::cerr << "FATAL: unknown exception" << std::endl;
        spdlog::shutdown();
        return 3;
    }
}
