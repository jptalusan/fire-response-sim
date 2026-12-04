#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include "models/fire_model.h"
#include "simulator/state.h"
#include "utils/error.h"

namespace fs = std::filesystem;

namespace {

const std::string kPlanHeader =
    "Enum,Category,Description,Engine_ID,Truck,Rescue,Hazard,Squad,FAST,Medic,Brush,Boat,UTV,REACH,"
    "Suppression_Chief,EMS_Chief\n";
const std::string kStatsHeader = "Enum,count,mean,std,min,25%,50%,75%,max\n";

std::string writeTemp(const std::string& name, const std::string& content) {
    fs::path dir = fs::temp_directory_path() / "fire_models_test";
    fs::create_directories(dir);
    fs::path p = dir / name;
    std::ofstream(p) << content;
    return p.string();
}

template <typename E, typename F>
std::string errorOf(F f) {
    try {
        f();
    } catch (const E& e) {
        return e.what();
    }
    return "";
}

Incident incidentOf(IncidentCategory category) {
    return Incident(0, 7, 36.16, -86.78, IncidentType::BuildingFire, IncidentLevel::Low, 1709251850, category);
}

}  // namespace

// A row whose last cells are empty (written as trailing commas) leaves those apparatus out.
TEST(ModelsInputTest, TrailingEmptyCellsLeaveChiefAbsent) {
    std::string path = writeTemp("plan.csv", kPlanHeader + "Nine,9,CATEGORY 9 - Test,1,,,,,,,,,,,,\n");
    auto reqs = loadApparatusRequirementsCsv(path);
    ASSERT_EQ(reqs.count(IncidentCategory::Nine), 1u);
    const auto& nine = reqs.at(IncidentCategory::Nine);
    EXPECT_EQ(nine.size(), 1u);
    EXPECT_EQ(nine.at(ApparatusType::Engine), 1);
    EXPECT_EQ(nine.count(ApparatusType::SuppressionChief), 0u);
}

TEST(ModelsInputTest, UnknownEnumIsNamed) {
    std::string path = writeTemp("plan_bad.csv", kPlanHeader + "Ninety,9,x,1,,,,,,,,,,,,\n");
    EXPECT_EQ(errorOf<InputError>([&] { loadApparatusRequirementsCsv(path); }),
              path + ":2: column 'Enum' value 'Ninety' is not a known incident category");
}

TEST(ModelsInputTest, RepeatedEnumIsNamed) {
    std::string path = writeTemp("plan_dup.csv", kPlanHeader + "Nine,9,x,1,,,,,,,,,,,,\nNine,9,x,2,,,,,,,,,,,,\n");
    EXPECT_EQ(errorOf<InputError>([&] { loadApparatusRequirementsCsv(path); }),
              path + ":3: category 'Nine' appears more than once");
}

// Real stats rows write count as "190.0" and leave std empty when count is 1; std 0 samples the mean.
TEST(ModelsInputTest, RealFormatStatsRowsParse) {
    std::string plan = writeTemp("plan_ok.csv", kPlanHeader + "Nine,9,x,1,,,,,,,,,,,,\nFourM,4,x,1,,,,,,,,,,,,\n");
    std::string stats = writeTemp("stats.csv", kStatsHeader + "Nine,190.0,401.5,392.4,1.0,138.75,268.0,540.75,2011.0\n" +
                                                   "FourM,1.0,2606.0,,2606.0,2606.0,2606.0,2606.0,2606.0\n");
    HistoricalFireModel model(42, plan, stats);
    State state;
    EXPECT_DOUBLE_EQ(model.computeResolutionTime(state, incidentOf(IncidentCategory::FourM)), 2606.0);
}

TEST(ModelsInputTest, CategoryWithoutPlanRowIsNamed) {
    std::string plan = writeTemp("plan_one.csv", kPlanHeader + "Nine,9,x,1,,,,,,,,,,,,\n");
    std::string stats = writeTemp("stats_one.csv", kStatsHeader + "Nine,190.0,401.5,392.4,1.0,138.75,268.0,540.75,2011.0\n");
    HistoricalFireModel model(42, plan, stats);
    EXPECT_EQ(errorOf<InputError>([&] { model.calculateApparatusCount(incidentOf(IncidentCategory::FourM)); }),
              "incident 7 has category " + to_string(IncidentCategory::FourM) +
                  ", which has no row in RESPONSE_PLAN_CSV_PATH");
}

TEST(ModelsInputTest, FractionalCountIsNamed) {
    std::string plan = writeTemp("plan_ok2.csv", kPlanHeader + "Nine,9,x,1,,,,,,,,,,,,\n");
    std::string stats = writeTemp("stats_bad.csv", kStatsHeader + "Nine,1.5,401.5,392.4,1.0,1,1,1,1\n");
    EXPECT_EQ(errorOf<InputError>([&] { HistoricalFireModel(42, plan, stats); }),
              stats + ":2: column 'count' value '1.5' is not a whole number");
}

TEST(ModelsInputTest, FeatureConfigWithoutFeatureOrderIsNamed) {
    std::string plan = writeTemp("plan_ml.csv", kPlanHeader + "Nine,9,x,1,,,,,,,,,,,,\n");
    std::string config = writeTemp("features.json", R"({"model_info":{"input_features":1},
        "numerical_features":{"names":["hour"],"scaler_params":{"mean":[0],"scale":[1]}},
        "categorical_features":{}})");
    EXPECT_EQ(errorOf<ConfigError>([&] { MLFireModel(42, "/no/such/model.onnx", config, plan); }),
              "FEATURES_PATH=" + config + ": missing feature_order (a list of names)");
}

TEST(ModelsInputTest, MissingOnnxFileIsNamed) {
    std::string plan = writeTemp("plan_ml2.csv", kPlanHeader + "Nine,9,x,1,,,,,,,,,,,,\n");
    std::string config = writeTemp("features_ok.json", R"({"model_info":{"input_features":1},
        "feature_order":["hour"],
        "numerical_features":{"names":["hour"],"scaler_params":{"mean":[0],"scale":[1]}},
        "categorical_features":{}})");
    std::string err = errorOf<InputError>([&] { MLFireModel(42, "/no/such/model.onnx", config, plan); });
    EXPECT_EQ(err.rfind("cannot load ONNX model /no/such/model.onnx: ", 0), 0u) << err;
}

// The shipped models and stats must pass the load checks. Runs when FIRE_DATA_DIR points at a data folder.
TEST(ModelsInputTest, RealDataLoads) {
    const char* dir = std::getenv("FIRE_DATA_DIR");
    if (dir == nullptr) GTEST_SKIP() << "FIRE_DATA_DIR not set";
    std::string d(dir);
    EXPECT_NO_THROW(HistoricalFireModel(42, d + "/ResponsePlan.csv", d + "/response_time_summary2.csv"));
    for (const char* m : {"models", "models/ems_model", "models/apparatus_clear_model"}) {
        EXPECT_NO_THROW(MLFireModel(42, d + "/" + m + "/fire_incident_gb_model.onnx",
                                    d + "/" + m + "/fire_model_features_mapping.json", d + "/ResponsePlan.csv"))
            << m;
    }
}
