#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

#include "environment/environment_model.h"
#include "io/loaders.h"
#include "models/ems_service_model.h"
#include "models/fire_model.h"
#include "models/incident_model.h"
#include "policy/nearest_dispatch.h"
#include "simulator/simulator.h"
#include "test_helpers.h"

namespace fs = std::filesystem;

namespace {
const fs::path kMinimal = fs::path(__FILE__).parent_path() / "fixtures" / "minimal";
}  // namespace

TEST(SimulatorReportsTest, ReportInMissingFolderIsNamed) {
    std::string report = (fs::temp_directory_path() / "no_such_folder_for_reports" / "incident_report.csv").string();
    initTestEnv({{"APPARATUS_CSV_PATH", (kMinimal / "stations_with_apparatus.csv").string()},
                 {"INCIDENTS_CSV_PATH", (kMinimal / "incidents.csv").string()},
                 {"BOUNDS_GEOJSON_PATH", (kMinimal / "bounds.geojson").string()},
                 {"REPORT_CSV_PATH", report}});
    auto [stations, vehicles] = loader::loadStationsFromCSV();
    std::vector<Incident> incidents = loader::loadIncidentsFromCSV();

    State state;
    state.addStations(stations);
    state.setVehicleList(vehicles);
    HistoricalFireModel fireModel(42, (kMinimal / "ResponsePlan.csv").string(),
                                  (kMinimal / "response_time_summary2.csv").string());
    FixedTravelTimeModel travel;
    EmpiricalIncidentModel incidentModel(fireModel);
    incidentModel.setDisableEms(true);
    incidentModel.load(incidents);
    NearestDispatch policy(stations, travel);
    EnvironmentModel environment(fireModel);
    HistoricalEMSServiceModel ems(42);
    Simulator simulator(state, incidentModel, travel, environment, policy, ems);
    simulator.reset();
    ASSERT_TRUE(simulator.run(1000));

    try {
        simulator.writeIncidentReport();
        FAIL() << "expected the report write to fail";
    } catch (const std::runtime_error& e) {
        EXPECT_EQ(std::string(e.what()), "Cannot open report file '" + report + "' for writing");
    }
    initTestEnv();
}

// Times after 2038-01-19 03:14:07 UTC do not fit in 32 bits. The simulator keeps time in 64 bits, so
// incidents in June 2038 run and are written to the incident report like any others.
TEST(SimulatorReportsTest, IncidentsAfter2038AreReported) {
    fs::path incidentsCsv = fs::temp_directory_path() / "incidents_2038.csv";
    {
        std::ifstream in(kMinimal / "incidents.csv");
        std::ofstream out(incidentsCsv);
        std::string line;
        while (std::getline(in, line)) {
            size_t at = line.find("2024-03-01");
            if (at != std::string::npos) line.replace(at, 10, "2038-06-01");
            out << line << '\n';
        }
    }
    std::string report = (fs::temp_directory_path() / "incident_report_2038.csv").string();
    initTestEnv({{"APPARATUS_CSV_PATH", (kMinimal / "stations_with_apparatus.csv").string()},
                 {"INCIDENTS_CSV_PATH", incidentsCsv.string()},
                 {"BOUNDS_GEOJSON_PATH", (kMinimal / "bounds.geojson").string()},
                 {"REPORT_CSV_PATH", report}});
    auto [stations, vehicles] = loader::loadStationsFromCSV();
    std::vector<Incident> incidents = loader::loadIncidentsFromCSV();
    ASSERT_EQ(incidents.size(), 2u);
    for (const Incident& incident : incidents) ASSERT_GT(incident.reportTime, std::numeric_limits<int32_t>::max());
    loader::appendTerminalIncident(incidents);  // as main.cpp does, so the last real incident resolves

    State state;
    state.addStations(stations);
    state.setVehicleList(vehicles);
    HistoricalFireModel fireModel(42, (kMinimal / "ResponsePlan.csv").string(),
                                  (kMinimal / "response_time_summary2.csv").string());
    FixedTravelTimeModel travel;
    EmpiricalIncidentModel incidentModel(fireModel);
    incidentModel.setDisableEms(true);
    incidentModel.load(incidents);
    NearestDispatch policy(stations, travel);
    EnvironmentModel environment(fireModel);
    HistoricalEMSServiceModel ems(42);
    Simulator simulator(state, incidentModel, travel, environment, policy, ems);
    simulator.reset();
    ASSERT_TRUE(simulator.run(1000));

    ASSERT_NO_THROW(simulator.writeIncidentReport());
    std::ifstream file(report);
    std::string line;
    std::getline(file, line);  // header
    std::vector<std::string> resolved;
    while (std::getline(file, line)) {
        std::stringstream row(line);
        std::string cell;
        for (int i = 0; i <= 4; ++i) std::getline(row, cell, ',');  // IncidentIndex,IncidentID,Reported,Responded,Resolved
        resolved.push_back(cell);
    }
    ASSERT_EQ(resolved.size(), 2u);
    for (const std::string& time : resolved) EXPECT_EQ(time.substr(0, 10), "2038-06-01");
    initTestEnv();
}
