#include <gtest/gtest.h>

#include <filesystem>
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
