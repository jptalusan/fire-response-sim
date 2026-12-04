#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "io/loaders.h"
#include "models/travel_time_model.h"
#include "test_helpers.h"
#include "utils/error.h"

namespace fs = std::filesystem;

namespace {

std::string writeTemp(const std::string& name, const std::string& content) {
    fs::path dir = fs::temp_directory_path() / "fire_interpolated_test";
    fs::create_directories(dir);
    fs::path p = dir / name;
    std::ofstream(p) << content;
    return p.string();
}

std::string box(int zoneId, double lon0, double lat0, double lon1, double lat1) {
    auto pt = [](double lon, double lat) { return "[" + std::to_string(lon) + "," + std::to_string(lat) + "]"; };
    return R"({"type":"Feature","properties":{"ZONE_ID":)" + std::to_string(zoneId) +
           R"(},"geometry":{"type":"Polygon","coordinates":[[)" + pt(lon0, lat0) + "," + pt(lon1, lat0) + "," +
           pt(lon1, lat1) + "," + pt(lon0, lat1) + "," + pt(lon0, lat0) + "]]}}";
}

// Zone 0 is south of zone 1 over the same longitudes; zone 2 has two parts, east of both.
// The only station is in zone 0 at (36.25, -86.5); it reaches zones 0, 1 and 2 in 100, 200 and 300 s.
const Location kStation(36.25, -86.5);

std::string beatsFile() {
    return writeTemp("beats.geojson", R"({"type":"FeatureCollection","features":[)" +
                                          box(0, -87, 36, -86, 36.5) + "," + box(1, -87, 36.5, -86, 37) + "," +
                                          box(2, -85, 36, -84.5, 36.5) + "," + box(2, -84, 36, -83.5, 36.5) + "]}");
}

std::string matrix(const std::string& name, double zone0, double zone1, double zone2) {
    return writeTemp(name, R"({"0":{"0":)" + std::to_string(zone0) + R"(,"1":)" + std::to_string(zone1) +
                               R"(,"2":)" + std::to_string(zone2) + "}}");
}

std::string zoneInfo() { return writeTemp("zone_info.json", R"({"0":{"lat":"36.25","lon":"-86.5"}})"); }

double travelTime(InterpolatedTravelTimeModel& model, const Location& to) {
    return model.getTravelTimeMatrix({kStation}, {to}).at(0).at(0);
}

}  // namespace

class InterpolatedModelTest : public ::testing::Test {
protected:
    void SetUp() override { initTestEnv({{"BEATS_SHAPEFILE_PATH", beatsFile()}}); }
    void TearDown() override { initTestEnv(); }

    // Standard deviation 0 makes every travel time its mean.
    InterpolatedTravelTimeModel exactModel() {
        return InterpolatedTravelTimeModel(matrix("mean.json", 100, 200, 300), matrix("std0.json", 0, 0, 0),
                                           zoneInfo(), 42);
    }
};

// Two points with the same longitude in different zones must not share a zone cache entry.
TEST_F(InterpolatedModelTest, SameLongitudeDifferentLatitudeFindsEachZone) {
    InterpolatedTravelTimeModel model = exactModel();
    EXPECT_DOUBLE_EQ(travelTime(model, Location(36.25, -86.6)), 100.0);
    EXPECT_DOUBLE_EQ(travelTime(model, Location(36.75, -86.6)), 200.0);
}

// A destination outside every zone has no travel time; main checks incidents before the run.
TEST_F(InterpolatedModelTest, DestinationOutsideEveryZoneThrows) {
    InterpolatedTravelTimeModel model = exactModel();
    EXPECT_THROW(travelTime(model, Location(40.0, -90.0)), std::logic_error);
}

// Two models with the same seed sample the same travel times.
TEST_F(InterpolatedModelTest, SameSeedGivesSameSamples) {
    auto samples = [](unsigned int seed) {
        InterpolatedTravelTimeModel model(matrix("mean.json", 100, 200, 300), matrix("std50.json", 50, 50, 50),
                                          zoneInfo(), seed);
        std::vector<double> times;
        for (int i = 0; i < 5; ++i) times.push_back(travelTime(model, Location(36.25, -86.6)));
        return times;
    };
    EXPECT_EQ(samples(7), samples(7));
    EXPECT_NE(samples(7), samples(8));
}

// A beat drawn as several polygons keeps every part: a point in the first part is in zone 2.
TEST_F(InterpolatedModelTest, EveryPartOfAMultiPartZoneMatches) {
    InterpolatedTravelTimeModel model = exactModel();
    EXPECT_DOUBLE_EQ(travelTime(model, Location(36.25, -84.75)), 300.0);
    EXPECT_DOUBLE_EQ(travelTime(model, Location(36.25, -83.75)), 300.0);
}

// A zone with a mean but no standard deviation is an input error naming the file and the zone.
TEST_F(InterpolatedModelTest, ZoneWithoutStdIsNamed) {
    std::string mean = writeTemp("mean278.json", R"({"0":{"0":100},"278":{"0":100}})");
    std::string stdPath = writeTemp("std278.json", R"({"0":{"0":10}})");
    try {
        InterpolatedTravelTimeModel(mean, stdPath, zoneInfo(), 42);
        FAIL() << "expected an InputError";
    } catch (const InputError& e) {
        EXPECT_EQ(std::string(e.what()), "STD_MATRIX_PATH " + stdPath + " has no value for 1 zone pairs that "
                                         "MEAN_MATRIX_PATH " + mean + " has (first: zone '278' to zone '0')");
    }
}

// The shipped fire matrices lack standard deviations for zone 278 (decision 48): loading them must fail.
TEST(InterpolatedModelRealDataTest, RealDataFireMatricesNameZone278) {
    const char* dir = std::getenv("FIRE_DATA_DIR");
    if (dir == nullptr) GTEST_SKIP() << "FIRE_DATA_DIR not set";
    std::string d = std::string(dir) + "/interpolation_fire/";
    initTestEnv({{"BEATS_SHAPEFILE_PATH", std::string(dir) + "/beats_shpfile.geojson"}});
    try {
        InterpolatedTravelTimeModel(d + "mean_zone_travel_time_matrix.json", d + "std_zone_travel_time_matrix.json",
                                    d + "zone_fire_station_info.json", 42);
        ADD_FAILURE() << "expected an InputError";
    } catch (const InputError& e) {
        EXPECT_NE(std::string(e.what()).find("first: zone '278'"), std::string::npos) << e.what();
    }
    initTestEnv();
}

// A hospital outside every zone is named with its location; one inside a zone (even on its edge) passes.
TEST_F(InterpolatedModelTest, HospitalOutsideEveryZoneIsNamed) {
    InterpolatedTravelTimeModel model = exactModel();
    std::vector<std::pair<std::string, Location>> hospitals = {{"Inside", Location(36.25, -86.6)},
                                                               {"On Edge", Location(36.0, -86.5)},
                                                               {"Far Away", Location(40.0, -90.0)}};
    try {
        model.requireInZones(hospitals, "hospital", "HOSPITALS_CSV_PATH hospitals.csv");
        FAIL() << "expected an InputError";
    } catch (const InputError& e) {
        EXPECT_EQ(std::string(e.what()), "1 hospitals in HOSPITALS_CSV_PATH hospitals.csv are in no zone of "
                                         "BEATS_SHAPEFILE_PATH " + beatsFile() +
                                         "; INTERPOLATED needs every hospital in a zone: Far Away (40.000000,-90.000000)");
    }
    hospitals.pop_back();
    EXPECT_NO_THROW(model.requireInZones(hospitals, "hospital", "HOSPITALS_CSV_PATH hospitals.csv"));
}

// The shipped hospital list has exactly four hospitals outside every beat.
TEST(InterpolatedModelRealDataTest, RealDataHospitalsOutsideBeats) {
    const char* dir = std::getenv("FIRE_DATA_DIR");
    if (dir == nullptr) GTEST_SKIP() << "FIRE_DATA_DIR not set";
    std::string d(dir);
    initTestEnv({{"BEATS_SHAPEFILE_PATH", d + "/beats_shpfile.geojson"}});
    std::string i = d + "/interpolation_data/";
    InterpolatedTravelTimeModel model(i + "mean_zone_travel_time_matrix.json", i + "std_zone_travel_time_matrix.json",
                                      i + "zone_fire_station_info.json", 42);
    std::string hospitalsPath = d + "/ems_stats/hospital_locations.csv";
    try {
        std::vector<std::pair<std::string, Location>> hospitals;
        for (const Hospital& h : loader::loadHospitalsFromCSV(hospitalsPath)) hospitals.emplace_back(h.getName(), h.getLocation());
        model.requireInZones(hospitals, "hospital", "HOSPITALS_CSV_PATH " + hospitalsPath);
        ADD_FAILURE() << "expected an InputError";
    } catch (const InputError& e) {
        std::string message = e.what();
        EXPECT_EQ(message.rfind("4 hospitals in HOSPITALS_CSV_PATH", 0), 0u) << message;
        // The list after "in a zone: " is "<name> (<lat>,<lon>)" items joined by "; ".
        const std::string marker = "in a zone: ";
        size_t start = message.find(marker);
        EXPECT_NE(start, std::string::npos) << message;
        std::string list = start == std::string::npos ? "" : message.substr(start + marker.size());
        size_t separators = 0;
        for (size_t at = list.find("; "); at != std::string::npos; at = list.find("; ", at + 1)) ++separators;
        EXPECT_EQ(separators + 1, 4u) << "expected 4 hospitals listed in: " << message;
    }
    initTestEnv();
}

// Vehicles return to their station: a station outside every zone is named with its location.
TEST_F(InterpolatedModelTest, StationOutsideEveryZoneIsNamed) {
    InterpolatedTravelTimeModel model = exactModel();
    try {
        model.requireInZones({{"Station 01", Location(36.25, -86.5)}, {"Station 99", Location(35.5, -86.5)}},
                             "station", "APPARATUS_CSV_PATH stations.csv");
        FAIL() << "expected an InputError";
    } catch (const InputError& e) {
        EXPECT_EQ(std::string(e.what()), "1 stations in APPARATUS_CSV_PATH stations.csv are in no zone of "
                                         "BEATS_SHAPEFILE_PATH " + beatsFile() +
                                         "; INTERPOLATED needs every station in a zone: Station 99 (35.500000,-86.500000)");
    }
}

// Every station of the shipped default roster is in a beat.
TEST(InterpolatedModelRealDataTest, RealDataStationsAreInBeats) {
    const char* dir = std::getenv("FIRE_DATA_DIR");
    if (dir == nullptr) GTEST_SKIP() << "FIRE_DATA_DIR not set";
    std::string d(dir);
    initTestEnv({{"BEATS_SHAPEFILE_PATH", d + "/beats_shpfile.geojson"},
                 {"APPARATUS_CSV_PATH", d + "/stations_with_apparatus.csv"},
                 {"BOUNDS_GEOJSON_PATH", d + "/bounds.geojson"}});
    std::string i = d + "/interpolation_data/";
    InterpolatedTravelTimeModel model(i + "mean_zone_travel_time_matrix.json", i + "std_zone_travel_time_matrix.json",
                                      i + "zone_fire_station_info.json", 42);
    std::vector<std::pair<std::string, Location>> stations;
    for (const FireStation& s : loader::loadStationsFromCSV().first) stations.emplace_back(s.getStationId(), s.getLocation());
    EXPECT_EQ(stations.size(), 40u);
    EXPECT_NO_THROW(model.requireInZones(stations, "station", "APPARATUS_CSV_PATH"));
    initTestEnv();
}
