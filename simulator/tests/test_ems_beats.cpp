#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "io/loaders.h"
#include "models/ems_service_model.h"
#include "objects/geometry.h"
#include "simulator/state.h"
#include "test_helpers.h"
#include "utils/error.h"

namespace fs = std::filesystem;

namespace {

std::string writeTemp(const std::string& name, const std::string& content) {
    fs::path dir = fs::temp_directory_path() / "fire_ems_beats_test";
    fs::create_directories(dir);
    fs::path p = dir / name;
    std::ofstream(p) << content;
    return p.string();
}

std::string feature(const std::string& name, int zoneId) {
    return R"({"type":"Feature","properties":{"NAME":")" + name + R"(","ZONE_ID":)" + std::to_string(zoneId) +
           R"(},"geometry":{"type":"Polygon","coordinates":[[[0,0],[1,0],[1,1],[0,1],[0,0]]]}})";
}

std::string beatsFile(const std::string& name, const std::vector<std::string>& features) {
    std::string joined;
    for (const auto& f : features) joined += (joined.empty() ? "" : ",") + f;
    return writeTemp(name, R"({"type":"FeatureCollection","features":[)" + joined + "]}");
}

Incident incidentInZone(int zoneIndex) {
    Incident incident(0, 1, 36.16, -86.78, IncidentType::BuildingFire, IncidentLevel::Low, 1709251850,
                      IncidentCategory::Nine);
    incident.zoneIndex = zoneIndex;
    return incident;
}

const std::vector<Hospital> kHospitals = {Hospital(0, "H0", Location(36.15, -86.80), "Hospital A ED"),
                                          Hospital(1, "H1", Location(36.20, -86.70), "Hospital B ED")};

}  // namespace

// Names lose leading zeros and are upper-cased; every part of a beat gives the same name.
TEST(EmsBeatsTest, BeatNamesAreNormalised) {
    std::string path = beatsFile("names.geojson", {feature("01", 0), feature("40Ap", 5), feature("40Ap", 5)});
    EXPECT_EQ(loadZoneBeatNames(path), (std::unordered_map<int, std::string>{{0, "1"}, {5, "40AP"}}));
}

TEST(EmsBeatsTest, ZoneWithTwoNamesIsNamed) {
    std::string path = beatsFile("two_names.geojson", {feature("01", 0), feature("02", 0)});
    try {
        loadZoneBeatNames(path);
        FAIL() << "expected an InputError";
    } catch (const InputError& e) {
        EXPECT_EQ(std::string(e.what()), path + ": feature 1: ZONE_ID 0 has NAME \"02\", an earlier feature named it '1'");
    }
}

// ZONE_ID 1 is beat "10": its incidents pick hospitals from FireBeat "10", not FireBeat "1".
TEST(EmsBeatsTest, HospitalChoiceUsesTheBeatName) {
    initTestEnv();
    std::string probs = writeTemp("probs.csv", "FireBeat,Destination,count,zone_total,probability\n"
                                               "1,Hospital B ED,10,10,1.0\n"
                                               "10,Hospital A ED,10,10,1.0\n");
    HistoricalEMSServiceModel ems(42);
    ems.loadZoneHospitalProbs(probs, kHospitals);
    ems.setZoneBeatNames(loadZoneBeatNames(beatsFile("beat10.geojson", {feature("10", 1), feature("02", 2)})));
    State state;
    state.setHospitals(kHospitals);
    FixedTravelTimeModel travel;
    EXPECT_EQ(ems.selectHospital(incidentInZone(1), state, travel), 0);  // Hospital A

    // Beat "2" has no row and an incident in no zone has no beat. The terminal incident is not counted.
    Incident terminal = incidentInZone(2);
    terminal.isTerminal = true;
    EXPECT_EQ(ems.warnIncidentsWithoutHospitalRow({incidentInZone(1), incidentInZone(2), incidentInZone(-1), terminal}),
              2u);
}

// A feature without an integer ZONE_ID or without a NAME is an input error naming the feature.
TEST(EmsBeatsTest, MissingZoneIdOrNameIsNamed) {
    auto errorOf = [](const std::string& path) {
        try {
            loadZoneBeatNames(path);
        } catch (const InputError& e) {
            return std::string(e.what());
        }
        return std::string();
    };
    const std::string polygon = R"("geometry":{"type":"Polygon","coordinates":[[[0,0],[1,0],[1,1],[0,1],[0,0]]]}})";
    std::string noId = beatsFile("no_id.geojson", {feature("01", 0),
                                                   R"({"type":"Feature","properties":{"NAME":"02","ZONE_ID":"1"},)" + polygon});
    EXPECT_EQ(errorOf(noId), noId + ": feature 1: missing integer property ZONE_ID");
    std::string noName = beatsFile("no_name.geojson", {R"({"type":"Feature","properties":{"ZONE_ID":0},)" + polygon});
    EXPECT_EQ(errorOf(noName), noName + ": feature 0: missing beat name property NAME");
    std::string emptyName = beatsFile("empty_name.geojson", {feature("", 0)});
    EXPECT_EQ(errorOf(emptyName), emptyName + ": feature 0: missing beat name property NAME");
}

// The shipped hospital_zone_probs.csv loads, and the shipped beat names match its FireBeat rows.
TEST(EmsBeatsTest, RealDataBeatNamesMatchFireBeats) {
    const char* dir = std::getenv("FIRE_DATA_DIR");
    if (dir == nullptr) GTEST_SKIP() << "FIRE_DATA_DIR not set";
    std::string d(dir);
    initTestEnv();
    std::vector<Hospital> hospitals = loader::loadHospitalsFromCSV(d + "/ems_stats/hospital_locations.csv");
    HistoricalEMSServiceModel ems(42);
    ems.loadZoneHospitalProbs(d + "/ems_stats/hospital_zone_probs.csv", hospitals);
    std::unordered_map<int, std::string> names = loadZoneBeatNames(d + "/beats_shpfile.geojson");
    ems.setZoneBeatNames(names);
    std::vector<Incident> onePerZone;
    for (const auto& [zoneId, name] : names) onePerZone.push_back(incidentInZone(zoneId));
    size_t unmatched = ems.warnIncidentsWithoutHospitalRow(onePerZone);
    EXPECT_EQ(names.size(), 331u);
    EXPECT_GE(names.size() - unmatched, 321u) << unmatched << " beats have no FireBeat row";
}
