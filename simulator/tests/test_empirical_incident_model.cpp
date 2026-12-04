#include <gtest/gtest.h>

#include <filesystem>
#include <vector>

#include "models/fire_model.h"
#include "models/incident_model.h"
#include "test_helpers.h"

namespace fs = std::filesystem;

namespace {
const fs::path kMinimal = fs::path(__FILE__).parent_path() / "fixtures" / "minimal";
}  // namespace

// Incidents reported at the same time keep file order, so every platform runs them in the same order.
TEST(EmpiricalIncidentModelTest, TiesKeepFileOrder) {
    initTestEnv();
    HistoricalFireModel fireModel(42, (kMinimal / "ResponsePlan.csv").string(),
                                  (kMinimal / "response_time_summary2.csv").string());
    std::vector<Incident> incidents;
    for (int i = 0; i < 100; ++i) {
        // Every third incident is a second later, the rest tie at the start time.
        incidents.emplace_back(i, 1000 + i, 36.16, -86.78, IncidentType::BuildingFire, IncidentLevel::Low,
                               1709251850 + (i % 3 == 0 ? 1 : 0), IncidentCategory::Nine);
    }
    EmpiricalIncidentModel model(fireModel);
    model.load(incidents);

    std::vector<int> order;
    while (auto incident = model.getNextIncident(0)) {
        order.push_back(incident->incidentIndex);
        model.currentIncidentIdx_++;
    }
    std::vector<int> expected;
    for (int i = 0; i < 100; ++i) if (i % 3 != 0) expected.push_back(i);
    for (int i = 0; i < 100; ++i) if (i % 3 == 0) expected.push_back(i);
    EXPECT_EQ(order, expected);
}
