#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "config/EnvLoader.h"
#include "config/cli.h"
#include "test_helpers.h"
#include "utils/error.h"

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

json parse(std::vector<std::string> args) {
    args.insert(args.begin(), "fire_simulator");
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(a.data());
    return parseArguments(static_cast<int>(argv.size()), argv.data());
}

std::string configErrorOf(const std::vector<std::string>& args) {
    try {
        parse(args);
    } catch (const ConfigError& e) {
        return e.what();
    }
    return "";
}

// A configuration whose every input file exists, with outputs in a temporary folder.
class ValidateConfigTest : public ::testing::Test {
protected:
    fs::path dir;
    json config;

    void SetUp() override {
        dir = fs::temp_directory_path() / "fire_cli_test";
        fs::create_directories(dir);
        config = defaultConfig();
        for (const char* key : {"INCIDENTS_CSV_PATH", "APPARATUS_CSV_PATH", "BOUNDS_GEOJSON_PATH",
                                "RESPONSE_PLAN_CSV_PATH", "BEATS_SHAPEFILE_PATH", "RESOLUTION_STATS_CSV_PATH"}) {
            fs::path p = dir / key;
            std::ofstream(p) << "x\n";
            config[key] = p.string();
        }
        config["REPORT_CSV_PATH"] = (dir / "incident_report.csv").string();
        config["STATION_REPORT_CSV_PATH"] = (dir / "station_report.csv").string();
        config["LOGS_PATH"] = (dir / "sim.log").string();
        config["LOG_LEVEL"] = "off";
    }

    void TearDown() override { initTestEnv(); }

    std::string errorWith(const json& overrides) {
        json c = config;
        for (const auto& [key, value] : overrides.items()) c[key] = value;
        EnvLoader::init(c.dump(), "json");
        try {
            validateConfig(*EnvLoader::getInstance());
        } catch (const ConfigError& e) {
            return e.what();
        }
        return "";
    }
};

}  // namespace

TEST(CliTest, UnknownKeyIsNamed) {
    EXPECT_EQ(configErrorOf({"--BOGUS=1"}), "unknown option --BOGUS (see --help)");
}

TEST(CliTest, MissingEqualsIsRejected) {
    EXPECT_EQ(configErrorOf({"--LOG_LEVEL"}), "argument '--LOG_LEVEL': missing '=' (expected --KEY=VALUE)");
}

TEST(CliTest, BareArgumentIsRejected) {
    EXPECT_EQ(configErrorOf({"LOG_LEVEL=info"}), "argument 'LOG_LEVEL=info': expected --KEY=VALUE");
}

TEST(CliTest, NonIntegerSeedIsRejected) {
    EXPECT_EQ(configErrorOf({"--RANDOM_SEED=4x"}), "--RANDOM_SEED=4x: not an integer");
}

TEST(CliTest, SeedIsStoredAsInteger) {
    EXPECT_EQ(parse({"--RANDOM_SEED=7"})["RANDOM_SEED"], 7);
}

TEST(CliTest, EnvPathCannotBeCombined) {
    EXPECT_EQ(configErrorOf({"--ENV_PATH=a.env", "--LOG_LEVEL=info"}),
              "--ENV_PATH cannot be combined with other options");
}

TEST(CliTest, HelpThrowsHelpRequested) {
    EXPECT_THROW(parse({"--help"}), HelpRequested);
    EXPECT_THROW(parse({"-h"}), HelpRequested);
}

TEST(CliTest, RemovedKeysAreUnknown) {
    for (const char* key : {"OSRM_URL", "DURATION_MATRIX_PATH", "DISTANCE_MATRIX_PATH", "MATRIX_CSV_PATH",
                            "STATIONS_CSV_PATH", "CONSOLE_LOG_LEVEL"}) {
        EXPECT_NE(configErrorOf({std::string("--") + key + "=x"}), "") << key;
    }
}

TEST_F(ValidateConfigTest, DefaultsWithEmsDisabledPass) {
    EXPECT_EQ(errorWith({}), "");
}

TEST_F(ValidateConfigTest, BadLogLevelIsNamed) {
    EXPECT_EQ(errorWith({{"LOG_LEVEL", "loud"}}),
              "LOG_LEVEL=loud: must be one of trace|debug|info|warning|warn|error|critical|off");
}

TEST_F(ValidateConfigTest, DisableEmsMustBeTrueOrFalse) {
    EXPECT_EQ(errorWith({{"DISABLE_EMS", "maybe"}}), "DISABLE_EMS=maybe: must be one of true|false");
}

TEST_F(ValidateConfigTest, GisIsNotImplemented) {
    EXPECT_EQ(errorWith({{"TRAVEL_TIME_MODEL_TYPE", "GIS"}}), "TRAVEL_TIME_MODEL_TYPE=GIS is not implemented");
}

TEST_F(ValidateConfigTest, UnknownDispatchPolicyIsNamed) {
    EXPECT_EQ(errorWith({{"DISPATCH_POLICY", "CLOSEST"}}), "DISPATCH_POLICY=CLOSEST: must be one of NEAREST|FIREBEATS");
}

TEST_F(ValidateConfigTest, MissingInputFileIsNamed) {
    std::string missing = (dir / "nope.csv").string();
    EXPECT_EQ(errorWith({{"APPARATUS_CSV_PATH", missing}}), "APPARATUS_CSV_PATH=" + missing + ": not found");
}

TEST_F(ValidateConfigTest, FirebeatsNeedsItsMatrix) {
    std::string expected = "FIREBEATS_MATRIX_PATH=" + config["FIREBEATS_MATRIX_PATH"].get<std::string>() + ": not found";
    EXPECT_EQ(errorWith({{"DISPATCH_POLICY", "FIREBEATS"}}), expected);
}

TEST_F(ValidateConfigTest, EmsOnNeedsEmsFiles) {
    EXPECT_NE(errorWith({{"DISABLE_EMS", "false"}}).find("HOSPITALS_CSV_PATH="), std::string::npos);
}

TEST_F(ValidateConfigTest, MissingLogFolderIsNamed) {
    std::string path = (dir / "no_such_dir" / "sim.log").string();
    EXPECT_EQ(errorWith({{"LOGS_PATH", path}}),
              "LOGS_PATH=" + path + ": folder '" + (dir / "no_such_dir").string() + "' does not exist");
}

TEST_F(ValidateConfigTest, UnknownSettingFromEnvFileIsNamed) {
    EXPECT_EQ(errorWith({{"OSRM_URL", "x"}}), "unknown setting OSRM_URL");
}
