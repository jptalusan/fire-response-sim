#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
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

// The cells of one column of a CSV file, header excluded.
std::vector<std::string> column(const std::string& path, size_t index) {
    std::ifstream file(path);
    std::string line;
    std::getline(file, line);
    std::vector<std::string> cells;
    while (std::getline(file, line)) {
        std::stringstream row(line);
        std::string cell;
        for (size_t i = 0; i <= index && std::getline(row, cell, ','); ++i) {
        }
        cells.push_back(cell);
    }
    return cells;
}

Incident incidentAt(int index, int id, time_t reportTime) {
    return Incident(index, id, 36.16, -86.78, IncidentType::BuildingFire, IncidentLevel::Low, reportTime,
                    IncidentCategory::Nine);
}

}  // namespace

// The terminal incident copies the latest incident a day later, with an id above every other id.
TEST(TerminalIncidentTest, CopiesLatestIncidentWithNewIdAndIndex) {
    std::vector<Incident> incidents = {incidentAt(0, 50, 2000), incidentAt(1, 7, 3000), incidentAt(2, 9, 1000)};
    loader::appendTerminalIncident(incidents);
    ASSERT_EQ(incidents.size(), 4u);
    const Incident& terminal = incidents.back();
    EXPECT_TRUE(terminal.isTerminal);
    EXPECT_EQ(terminal.reportTime, 3000 + 86400);
    EXPECT_EQ(terminal.incident_id, 51);
    EXPECT_EQ(terminal.incidentIndex, 3);
    for (size_t i = 0; i < 3; ++i) EXPECT_FALSE(incidents[i].isTerminal);

    std::vector<Incident> none;
    EXPECT_THROW(loader::appendTerminalIncident(none), std::logic_error);
}

// A terminal incident is never reported. Here it lands between the two incidents, as the old copy of the
// file's last row could, so it is dispatched and resolved like any other.
TEST(TerminalIncidentTest, AbsentFromBothReports) {
    std::string incidentReport = (fs::temp_directory_path() / "terminal_incident_report.csv").string();
    std::string actionReport = (fs::temp_directory_path() / "terminal_station_report.csv").string();
    initTestEnv({{"APPARATUS_CSV_PATH", (kMinimal / "stations_with_apparatus.csv").string()},
                 {"INCIDENTS_CSV_PATH", (kMinimal / "incidents.csv").string()},
                 {"BOUNDS_GEOJSON_PATH", (kMinimal / "bounds.geojson").string()},
                 {"REPORT_CSV_PATH", incidentReport},
                 {"STATION_REPORT_CSV_PATH", actionReport}});
    auto [stations, vehicles] = loader::loadStationsFromCSV();
    std::vector<Incident> incidents = loader::loadIncidentsFromCSV();
    ASSERT_EQ(incidents.size(), 2u);
    loader::appendTerminalIncident(incidents);
    incidents.back().reportTime = incidents.back().originalReportTime = incidents[0].reportTime + 60;
    const Incident terminal = incidents.back();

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

    simulator.writeIncidentReport();
    simulator.writeActionReport(state);
    std::vector<std::string> reportedIds = column(incidentReport, 1);  // IncidentID
    std::vector<std::string> dispatchedTo = column(actionReport, 5);  // IncidentID, which holds the index
    EXPECT_FALSE(reportedIds.empty());
    EXPECT_FALSE(dispatchedTo.empty());
    for (const std::string& id : reportedIds) EXPECT_NE(id, std::to_string(terminal.incident_id));
    for (const std::string& index : dispatchedTo) EXPECT_NE(index, std::to_string(terminal.incidentIndex));
    initTestEnv();
}
