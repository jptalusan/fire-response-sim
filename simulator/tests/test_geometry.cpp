#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include "objects/geometry.h"
#include "utils/error.h"

namespace fs = std::filesystem;

namespace {

const std::string kSquare = "[[[-87.1,35.9],[-86.5,35.9],[-86.5,36.4],[-87.1,36.4],[-87.1,35.9]]]";

std::string writeTemp(const std::string& name, const std::string& content) {
    fs::path dir = fs::temp_directory_path() / "fire_geometry_test";
    fs::create_directories(dir);
    fs::path p = dir / name;
    std::ofstream(p) << content;
    return p.string();
}

std::string zone(int id, const std::string& coordinates) {
    return R"({"type":"Feature","properties":{"ZONE_ID":)" + std::to_string(id) +
           R"(},"geometry":{"type":"Polygon","coordinates":)" + coordinates + "}}";
}

std::string collection(const std::string& features) {
    return R"({"type":"FeatureCollection","features":[)" + features + "]}";
}

template <typename F>
std::string inputErrorOf(F f) {
    try {
        f();
    } catch (const InputError& e) {
        return e.what();
    }
    return "";
}

}  // namespace

TEST(GeometryTest, MissingBoundsFileIsAnError) {
    EXPECT_EQ(inputErrorOf([] { loadPolygonFromGeoJSON("/no/such/bounds.geojson"); }),
              "Cannot open GeoJSON '/no/such/bounds.geojson'");
}

TEST(GeometryTest, UnparsableBoundsFileIsAnError) {
    std::string path = writeTemp("broken.geojson", "{not json");
    EXPECT_EQ(inputErrorOf([&] { loadPolygonFromGeoJSON(path); }), path + ": not valid JSON");
}

TEST(GeometryTest, ThreePointPolygonIsAnError) {
    std::string path = writeTemp("tri.geojson", collection(zone(0, "[[[-87.1,35.9],[-86.5,35.9],[-87.1,35.9]]]")));
    EXPECT_EQ(inputErrorOf([&] { loadPolygonFromGeoJSON(path); }),
              path + ": feature 0: ring has 3 points, a closed polygon needs at least 4");
}

TEST(GeometryTest, BoundsPolygonLoads) {
    std::string path = writeTemp("square.geojson", collection(zone(0, kSquare)));
    auto polygon = loadPolygonFromGeoJSON(path);
    ASSERT_EQ(polygon.size(), 5u);
    EXPECT_TRUE(isPointInPolygon(polygon, Location(36.16, -86.78)));
    EXPECT_FALSE(isPointInPolygon(polygon, Location(40.0, -86.78)));
}

// A beat drawn as several polygons keeps one ZONE_ID on each part.
TEST(GeometryTest, RepeatedZoneIdIsKept) {
    std::string path = writeTemp("zones.geojson", collection(zone(4, kSquare) + "," + zone(4, kSquare)));
    auto zones = loadServiceZonesFromGeojson(path);
    ASSERT_EQ(zones.size(), 2u);
    EXPECT_EQ(zones[1].first, 4);
}

TEST(GeometryTest, MultiPolygonZoneIsNamed) {
    std::string feature = R"({"type":"Feature","properties":{"ZONE_ID":1},"geometry":{"type":"MultiPolygon","coordinates":[)" +
                          kSquare + "]}}";
    std::string path = writeTemp("multi.geojson", collection(zone(0, kSquare) + "," + feature));
    EXPECT_EQ(inputErrorOf([&] { loadServiceZonesFromGeojson(path); }),
              path + ": feature 1: geometry is not a Polygon (service zones must be Polygons)");
}

TEST(GeometryTest, MissingZoneIdIsNamed) {
    std::string feature = R"({"type":"Feature","properties":{},"geometry":{"type":"Polygon","coordinates":)" +
                          kSquare + "}}";
    std::string path = writeTemp("noid.geojson", collection(feature));
    EXPECT_EQ(inputErrorOf([&] { loadServiceZonesFromGeojson(path); }), path + ": feature 0: missing property ZONE_ID");
}

// The shipped beats file has self-intersecting parts, so an invalid zone is kept (and warned about).
TEST(GeometryTest, SelfIntersectingZoneIsKept) {
    std::string bowtie = "[[[0,0],[1,1],[1,0],[0,1],[0,0]]]";
    std::string path = writeTemp("bowtie.geojson", collection(zone(7, bowtie)));
    auto zones = loadServiceZonesFromGeojson(path);
    ASSERT_EQ(zones.size(), 1u);
    EXPECT_EQ(zones[0].first, 7);
}

// The shipped beats and bounds files must load. Runs when FIRE_DATA_DIR points at a data folder.
TEST(GeometryTest, RealDataLoads) {
    const char* dir = std::getenv("FIRE_DATA_DIR");
    if (dir == nullptr) GTEST_SKIP() << "FIRE_DATA_DIR not set";
    EXPECT_GE(loadPolygonFromGeoJSON(std::string(dir) + "/bounds.geojson").size(), 4u);
    EXPECT_GT(loadServiceZonesFromGeojson(std::string(dir) + "/beats_shpfile.geojson").size(), 0u);
}
