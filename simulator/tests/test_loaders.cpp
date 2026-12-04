#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

#include "io/loaders.h"
#include "test_helpers.h"
#include "utils/error.h"

namespace fs = std::filesystem;

namespace {

const fs::path kMinimal = fs::path(__FILE__).parent_path() / "fixtures" / "minimal";

const std::string kStationHeader =
    "StationID,Stations,lat,lon,Address,Engine_ID,Truck,Rescue,Hazard,Squad,FAST,Medic,"
    "Brush,Boat,UTV,REACH,Suppression_Chief,EMS_Chief\n";
const std::string kIncidentHeader = "incident_id,lat,lon,incident_type,incident_level,datetime,category\n";

// Writes content to a fresh file in a temporary folder and returns its path.
std::string writeTemp(const std::string& name, const std::string& content) {
    fs::path dir = fs::temp_directory_path() / "fire_loader_test";
    fs::create_directories(dir);
    fs::path p = dir / name;
    std::ofstream(p) << content;
    return p.string();
}

template <typename F>
std::string inputErrorOf(F f) {
    try {
        f();
    } catch (const std::runtime_error& e) {
        return e.what();
    }
    return "";
}

}  // namespace

class LoaderTest : public ::testing::Test {
protected:
    std::string bounds = (kMinimal / "bounds.geojson").string();
    void TearDown() override { initTestEnv(); }

    std::string stationsError(const std::string& csv) {
        std::string path = writeTemp("stations.csv", csv);
        initTestEnv({{"APPARATUS_CSV_PATH", path}, {"BOUNDS_GEOJSON_PATH", bounds}});
        return inputErrorOf([] { loader::loadStationsFromCSV(); });
    }

    std::string incidentsError(const std::string& csv) {
        std::string path = writeTemp("incidents.csv", csv);
        initTestEnv({{"INCIDENTS_CSV_PATH", path}, {"BOUNDS_GEOJSON_PATH", bounds}});
        return inputErrorOf([] { loader::loadIncidentsFromCSV(); });
    }
};

TEST_F(LoaderTest, StationOutsideBoundsIsNamed) {
    std::string err = stationsError(kStationHeader + "0,Station 01,40.0,-86.75,addr,1,,,,,,,,,,,,0\n");
    EXPECT_NE(err.find(":2: station 'Station 01' at (40.0,-86.75) is outside BOUNDS_GEOJSON_PATH " + bounds),
              std::string::npos)
        << err;
}

TEST_F(LoaderTest, StationIdGapIsNamed) {
    std::string err = stationsError(kStationHeader + "0,Station 01,36.2,-86.75,addr,1,,,,,,,,,,,,0\n" +
                                    "2,Station 03,36.2,-86.75,addr,1,,,,,,,,,,,,0\n");
    EXPECT_NE(err.find(":3: StationID 2, expected 1"), std::string::npos) << err;
}

TEST_F(LoaderTest, TruncatedStationRowIsNamed) {
    std::string err = stationsError(kStationHeader + "0,Station 01,36.2,-86.75,addr,1\n");
    EXPECT_NE(err.find(":2: expected 18 columns, got 6"), std::string::npos) << err;
}

TEST_F(LoaderTest, MissingStationsFileIsNamed) {
    initTestEnv({{"APPARATUS_CSV_PATH", "/no/such/stations.csv"}, {"BOUNDS_GEOJSON_PATH", bounds}});
    EXPECT_EQ(inputErrorOf([] { loader::loadStationsFromCSV(); }),
              "Cannot open APPARATUS_CSV_PATH '/no/such/stations.csv'");
}

TEST_F(LoaderTest, BadDatetimeIsNamed) {
    std::string err = incidentsError(kIncidentHeader + "0,36.16,-86.78,Fire,Low,2024-02-30 00:10:50,Nine\n");
    EXPECT_NE(err.find(":2: bad datetime '2024-02-30 00:10:50' (expected YYYY-MM-DD HH:MM:SS)"),
              std::string::npos)
        << err;
}

TEST_F(LoaderTest, UnknownCategoryIsNamed) {
    std::string err = incidentsError(kIncidentHeader + "0,36.16,-86.78,Fire,Low,2024-03-01 00:10:50,Ninety\n");
    EXPECT_NE(err.find(":2: column 'category' value 'Ninety' is not a known incident category"), std::string::npos)
        << err;
}

TEST_F(LoaderTest, UnknownIncidentLevelIsNamed) {
    std::string err = incidentsError(kIncidentHeader + "0,36.16,-86.78,Fire,Severe,2024-03-01 00:10:50,Nine\n");
    EXPECT_NE(err.find(":2: column 'incident_level' value 'Severe' is not one of Low|Moderate|High|Critical"),
              std::string::npos)
        << err;
}

// A row outside the bounds is still checked before it is dropped.
TEST_F(LoaderTest, UnknownIncidentLevelOutsideBoundsIsNamed) {
    std::string err = incidentsError(kIncidentHeader + "0,0.0,0.0,Fire,Severe,2024-03-01 00:10:50,Nine\n");
    EXPECT_NE(err.find(":2: column 'incident_level' value 'Severe'"), std::string::npos) << err;
}

TEST_F(LoaderTest, IncidentTimesAreUtc) {
    initTestEnv({{"INCIDENTS_CSV_PATH", (kMinimal / "incidents.csv").string()}, {"BOUNDS_GEOJSON_PATH", bounds}});
    auto incidents = loader::loadIncidentsFromCSV();
    ASSERT_EQ(incidents.size(), 2u);
    EXPECT_EQ(incidents[0].reportTime, 1709251850);  // 2024-03-01 00:10:50 UTC
}
