#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "io/loaders.h"
#include "policy/firebeats_dispatch.h"
#include "test_helpers.h"
#include "utils/error.h"

namespace fs = std::filesystem;

namespace {

const fs::path kMinimal = fs::path(__FILE__).parent_path() / "fixtures" / "minimal";
const fs::path kDir = fs::temp_directory_path() / "fire_firebeats_test";

std::string writeBeats(const std::string& name, int width, int height, const std::vector<int>& cells) {
    fs::create_directories(kDir);
    fs::path p = kDir / name;
    std::ofstream out(p, std::ios::binary);
    out.write(reinterpret_cast<const char*>(&width), sizeof(int));
    out.write(reinterpret_cast<const char*>(&height), sizeof(int));
    out.write(reinterpret_cast<const char*>(cells.data()), static_cast<std::streamsize>(sizeof(int) * cells.size()));
    return p.string();
}

std::string writeText(const std::string& name, const std::string& content) {
    fs::create_directories(kDir);
    fs::path p = kDir / name;
    std::ofstream(p) << content;
    return p.string();
}

}  // namespace

class FireBeatsLoadTest : public ::testing::Test {
protected:
    std::vector<FireStation> stations;
    FixedTravelTimeModel travel;
    std::string zones = writeText("zones.csv", "ZoneID,Zone Name\n0,01\n1,10\n");

    void SetUp() override {
        initTestEnv({{"APPARATUS_CSV_PATH", (kMinimal / "stations_with_apparatus.csv").string()},
                     {"BOUNDS_GEOJSON_PATH", (kMinimal / "bounds.geojson").string()}});
        stations = loader::loadStationsFromCSV().first;
        ASSERT_EQ(stations.size(), 2u);
    }
    void TearDown() override { initTestEnv(); }

    std::string errorWith(const std::string& beats, const std::string& zoneMap) {
        try {
            FireBeatsDispatch policy(travel, beats, zoneMap, stations);
        } catch (const InputError& e) {
            return e.what();
        }
        return "";
    }
};

TEST_F(FireBeatsLoadTest, GoodMatrixLoads) {
    EXPECT_EQ(errorWith(writeBeats("good.bin", 2, 2, {0, 1, 1, -1}), zones), "");
}

TEST_F(FireBeatsLoadTest, ShortMatrixIsNamed) {
    std::string beats = writeBeats("short.bin", 2, 2, {0, 1, 1});
    EXPECT_EQ(errorWith(beats, zones), beats + ": expected 16 bytes, got 12");
}

TEST_F(FireBeatsLoadTest, StationIndexOutOfRangeIsNamed) {
    std::string beats = writeBeats("station.bin", 2, 2, {0, 1, 5, -1});
    EXPECT_EQ(errorWith(beats, zones),
              beats + ": row 1 zone 0 names station index 5, but APPARATUS_CSV_PATH has 2 stations");
}

TEST_F(FireBeatsLoadTest, ZoneBeyondMatrixWidthIsNamed) {
    std::string beats = writeBeats("narrow.bin", 1, 2, {0, 1});
    std::string err = errorWith(beats, zones);
    EXPECT_EQ(err, beats + ": has 1 zone columns but ZONE_MAP_PATH " + zones + " has zone 1 ('10')");
}

TEST_F(FireBeatsLoadTest, MissingZoneMapIsNamed) {
    EXPECT_EQ(errorWith(writeBeats("ok.bin", 2, 2, {0, 1, 1, -1}), "/no/such/zones.csv"),
              "Cannot open ZONE_MAP_PATH '/no/such/zones.csv'");
}

TEST_F(FireBeatsLoadTest, MissingMatrixIsNamed) {
    EXPECT_EQ(errorWith("/no/such/beats.bin", zones), "Cannot open FIREBEATS_MATRIX_PATH '/no/such/beats.bin'");
}

// The shipped matrix and zone map must load against the shipped roster. Runs when FIRE_DATA_DIR is set.
TEST_F(FireBeatsLoadTest, RealDataLoads) {
    const char* dir = std::getenv("FIRE_DATA_DIR");
    if (dir == nullptr) GTEST_SKIP() << "FIRE_DATA_DIR not set";
    std::string d(dir);
    initTestEnv({{"APPARATUS_CSV_PATH", d + "/stations_with_apparatus.csv"},
                 {"BOUNDS_GEOJSON_PATH", d + "/bounds.geojson"}});
    auto realStations = loader::loadStationsFromCSV().first;
    EXPECT_NO_THROW(FireBeatsDispatch(travel, d + "/beats.bin", d + "/zones.csv", realStations));
}
