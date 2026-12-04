#include "config/cli.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "config/EnvLoader.h"
#include "utils/error.h"
#include "utils/logger.h"

using json = nlohmann::json;
namespace fs = std::filesystem;

json defaultConfig() {
    return {
        {"BASE_OSRM_URL", "http://localhost:8080"},
        {"DISPATCH_POLICY", "NEAREST"},
        {"FIRE_MODEL_TYPE", "HISTORICAL"},
        {"INCIDENT_MODEL_TYPE", "EMPIRICAL"},
        {"TRAVEL_TIME_MODEL_TYPE", "OSRM"},
        {"INCIDENTS_CSV_PATH", "../data/incidents_5000.csv"},
        {"APPARATUS_CSV_PATH", "../data/stations_with_apparatus.csv"},
        {"BOUNDS_GEOJSON_PATH", "../data/bounds.geojson"},
        {"RESPONSE_PLAN_CSV_PATH", "../data/ResponsePlan.csv"},
        {"RESOLUTION_STATS_CSV_PATH", "../data/response_time_summary.csv"},
        {"REPORT_CSV_PATH", "../logs/incident_report.csv"},
        {"MODEL_PATH", "../models/fire_incident_gb_model.onnx"},
        {"FEATURES_PATH", "../models/fire_model_features_mapping.json"},
        {"STATION_REPORT_CSV_PATH", "../logs/station_report.csv"},
        {"FIREBEATS_MATRIX_PATH", "../logs/beats.bin"},
        {"ZONE_MAP_PATH", "../data/zones.csv"},
        {"BEATS_SHAPEFILE_PATH", "../data/beats_shpfile.geojson"},
        {"MEAN_MATRIX_PATH", "../data/interpolation_data/mean_zone_travel_time_matrix.json"},
        {"STD_MATRIX_PATH", "../data/interpolation_data/std_zone_travel_time_matrix.json"},
        {"ZONE_INFO_PATH", "../data/interpolation_data/zone_fire_station_info.json"},
        {"HOSPITALS_CSV_PATH", "../data/ems_stats/hospital_locations.csv"},
        {"EMS_SCENE_TIME_STATS_PATH", "../data/ems_stats/scene_time_by_category.csv"},
        {"EMS_TRANSPORT_STATS_PATH", "../data/ems_stats/transport_prob_by_category.csv"},
        {"HOSPITAL_TIME_STATS_PATH", "../data/ems_stats/hospital_turnaround_overall.csv"},
        {"ZONE_HOSPITAL_PROBS_PATH", "../data/ems_stats/hospital_zone_probs.csv"},
        {"SCENE_TIME_COUPLING_PARAMS_PATH", "../data/ems_stats/scene_time_model_params.csv"},
        {"HOSPITAL_TIME_BY_DEST_PATH", "../data/ems_stats/hospital_turnaround_by_dest.csv"},
        {"MULTI_MEDIC_TRANSPORT_DIST_PATH", "../data/ems_stats/transport_multi_medic_dist.csv"},
        {"EMS_TRANSPORT_REPORT_PATH", "../logs/ems_transport_report.csv"},
        {"RANDOM_SEED", 42},
        {"PYTHON_PATH", "../../venvBOC/bin/python"},
        {"LOGS_PATH", "../logs/output.log"},
        {"LOG_LEVEL", "info"},
        {"DISABLE_EMS", "true"},
    };
}

namespace {

int parseSeed(const std::string& value) {
    size_t used = 0;
    int seed = 0;
    try {
        seed = std::stoi(value, &used);
    } catch (const std::exception&) {
        used = 0;
    }
    if (value.empty() || used != value.size()) {
        throw ConfigError("--RANDOM_SEED=" + value + ": not an integer");
    }
    return seed;
}

}  // namespace

json parseArguments(int argc, char* argv[]) {
    json config = defaultConfig();
    bool sawEnvPath = false;
    int settings = 0;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") throw HelpRequested{};
        if (arg == "--run-python") continue;  // main reads it from argv
        if (arg.rfind("--", 0) != 0) throw ConfigError("argument '" + arg + "': expected --KEY=VALUE");
        size_t eq = arg.find('=');
        if (eq == std::string::npos) throw ConfigError("argument '" + arg + "': missing '=' (expected --KEY=VALUE)");
        std::string key = arg.substr(2, eq - 2);
        std::string value = arg.substr(eq + 1);
        if (key == "ENV_PATH") {
            sawEnvPath = true;
            config = json{{"ENV_PATH", value}};
            continue;
        }
        ++settings;
        if (!defaultConfig().contains(key)) throw ConfigError("unknown option --" + key + " (see --help)");
        if (key == "RANDOM_SEED") {
            config[key] = parseSeed(value);
        } else {
            config[key] = value;
        }
    }
    if (sawEnvPath && settings > 0) throw ConfigError("--ENV_PATH cannot be combined with other options");
    return config;
}

void printUsage(const char* programName) {
    std::cout << "Usage: " << programName << " [--KEY=VALUE ...] | --ENV_PATH=PATH\n\n"
              << "Every option has a default (shown by name below); an unknown option is an error.\n\n"
              << "  --DISPATCH_POLICY=NEAREST|FIREBEATS\n"
              << "  --FIRE_MODEL_TYPE=HISTORICAL|ML\n"
              << "  --INCIDENT_MODEL_TYPE=EMPIRICAL\n"
              << "  --TRAVEL_TIME_MODEL_TYPE=OSRM|INTERPOLATED\n"
              << "  --BASE_OSRM_URL=URL                 OSRM server; its region must contain 36.16,-86.78\n"
              << "  --INCIDENTS_CSV_PATH, --APPARATUS_CSV_PATH, --BOUNDS_GEOJSON_PATH, --RESPONSE_PLAN_CSV_PATH,\n"
              << "  --BEATS_SHAPEFILE_PATH                    inputs for every run\n"
              << "  --RESOLUTION_STATS_CSV_PATH               FIRE_MODEL_TYPE=HISTORICAL\n"
              << "  --MODEL_PATH, --FEATURES_PATH             FIRE_MODEL_TYPE=ML\n"
              << "  --FIREBEATS_MATRIX_PATH, --ZONE_MAP_PATH  DISPATCH_POLICY=FIREBEATS\n"
              << "  --MEAN_MATRIX_PATH, --STD_MATRIX_PATH, --ZONE_INFO_PATH   TRAVEL_TIME_MODEL_TYPE=INTERPOLATED\n"
              << "  --DISABLE_EMS=true|false              false needs the eight EMS files below\n"
              << "  --HOSPITALS_CSV_PATH, --EMS_SCENE_TIME_STATS_PATH, --EMS_TRANSPORT_STATS_PATH,\n"
              << "  --HOSPITAL_TIME_STATS_PATH, --ZONE_HOSPITAL_PROBS_PATH, --SCENE_TIME_COUPLING_PARAMS_PATH,\n"
              << "  --HOSPITAL_TIME_BY_DEST_PATH, --MULTI_MEDIC_TRANSPORT_DIST_PATH\n"
              << "  --REPORT_CSV_PATH, --STATION_REPORT_CSV_PATH, --EMS_TRANSPORT_REPORT_PATH   outputs\n"
              << "  --LOGS_PATH=PATH                      debug log file (empty: no file)\n"
              << "  --LOG_LEVEL=trace|debug|info|warning|error|critical|off   console level (default info)\n"
              << "  --RANDOM_SEED=INTEGER                 default 42\n"
              << "  --PYTHON_PATH=PATH                    used with --run-python\n"
              << "  --run-python                          run ../scripts/process_csv.py after the simulation\n"
              << "  --ENV_PATH=PATH                       read KEY=VALUE lines from a file instead\n"
              << "  --help                                show this message\n\n"
              << "Exit codes: 0 success, 2 bad configuration or input, 3 OSRM or simulation failure.\n";
}

namespace {

void requireOneOf(const EnvLoader& env, const std::string& key, const std::vector<std::string>& options) {
    std::string value = env.get(key);
    for (const auto& o : options) {
        if (value == o) return;
    }
    std::string list;
    for (const auto& o : options) list += (list.empty() ? "" : "|") + o;
    throw ConfigError(key + "=" + value + ": must be one of " + list);
}

void requireReadable(const EnvLoader& env, const std::string& key) {
    std::string path = env.get(key);
    if (path.empty()) throw ConfigError(key + " is empty");
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) throw ConfigError(key + "=" + path + ": not found");
    if (!std::ifstream(path).good()) throw ConfigError(key + "=" + path + ": not readable");
}

void requireParentDir(const EnvLoader& env, const std::string& key) {
    std::string path = env.get(key);
    if (path.empty()) throw ConfigError(key + " is empty");
    fs::path parent = fs::path(path).parent_path();
    if (parent.empty()) return;  // current directory
    std::error_code ec;
    if (!fs::is_directory(parent, ec)) {
        throw ConfigError(key + "=" + path + ": folder '" + parent.string() + "' does not exist");
    }
}

}  // namespace

void validateConfig(const EnvLoader& env) {
    for (const auto& [key, value] : env.values()) {
        (void)value;
        if (!defaultConfig().contains(key)) throw ConfigError("unknown setting " + key);
    }
    requireOneOf(env, "DISPATCH_POLICY", {"NEAREST", "FIREBEATS"});
    requireOneOf(env, "FIRE_MODEL_TYPE", {"HISTORICAL", "ML"});
    requireOneOf(env, "INCIDENT_MODEL_TYPE", {"EMPIRICAL"});
    if (env.get("TRAVEL_TIME_MODEL_TYPE") == "GIS") {
        throw ConfigError("TRAVEL_TIME_MODEL_TYPE=GIS is not implemented");
    }
    requireOneOf(env, "TRAVEL_TIME_MODEL_TYPE", {"OSRM", "INTERPOLATED"});
    requireOneOf(env, "LOG_LEVEL", {"trace", "debug", "info", "warning", "warn", "error", "critical", "off"});
    requireOneOf(env, "DISABLE_EMS", {"true", "false"});
    parseSeed(env.get("RANDOM_SEED"));

    for (const char* key : {"INCIDENTS_CSV_PATH", "APPARATUS_CSV_PATH", "BOUNDS_GEOJSON_PATH",
                            "RESPONSE_PLAN_CSV_PATH", "BEATS_SHAPEFILE_PATH"}) {
        requireReadable(env, key);
    }
    if (env.get("FIRE_MODEL_TYPE") == "HISTORICAL") {
        requireReadable(env, "RESOLUTION_STATS_CSV_PATH");
    } else {
        requireReadable(env, "MODEL_PATH");
        requireReadable(env, "FEATURES_PATH");
    }
    if (env.get("DISPATCH_POLICY") == "FIREBEATS") {
        requireReadable(env, "FIREBEATS_MATRIX_PATH");
        requireReadable(env, "ZONE_MAP_PATH");
    }
    if (env.get("TRAVEL_TIME_MODEL_TYPE") == "INTERPOLATED") {
        for (const char* key : {"MEAN_MATRIX_PATH", "STD_MATRIX_PATH", "ZONE_INFO_PATH"}) requireReadable(env, key);
    }
    bool emsOn = env.get("DISABLE_EMS") == "false";
    if (emsOn) {
        for (const char* key : {"HOSPITALS_CSV_PATH", "EMS_SCENE_TIME_STATS_PATH", "EMS_TRANSPORT_STATS_PATH",
                                "HOSPITAL_TIME_STATS_PATH", "ZONE_HOSPITAL_PROBS_PATH",
                                "SCENE_TIME_COUPLING_PARAMS_PATH", "HOSPITAL_TIME_BY_DEST_PATH",
                                "MULTI_MEDIC_TRANSPORT_DIST_PATH"}) {
            requireReadable(env, key);
        }
        requireParentDir(env, "EMS_TRANSPORT_REPORT_PATH");
    }
    if (!env.get("LOGS_PATH").empty()) requireParentDir(env, "LOGS_PATH");
    requireParentDir(env, "REPORT_CSV_PATH");
    requireParentDir(env, "STATION_REPORT_CSV_PATH");
}

void logResolvedConfig(const EnvLoader& env) {
    std::map<std::string, std::string> sorted(env.values().begin(), env.values().end());
    LOG_INFO("Settings ({}):", sorted.size());
    for (const auto& [key, value] : sorted) LOG_INFO("  {}={}", key, value);
}
