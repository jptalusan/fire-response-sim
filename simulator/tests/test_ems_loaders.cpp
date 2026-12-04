#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include "models/ems_service_model.h"
#include "objects/incident.h"
#include "simulator/state.h"
#include "test_helpers.h"
#include "utils/error.h"
#include "utils/logger.h"

#include <spdlog/sinks/ringbuffer_sink.h>

namespace fs = std::filesystem;

namespace {

std::string writeTemp(const std::string& name, const std::string& content) {
    fs::path dir = fs::temp_directory_path() / "fire_ems_test";
    fs::create_directories(dir);
    fs::path p = dir / name;
    std::ofstream(p) << content;
    return p.string();
}

std::string errorOf(const std::function<void()>& f) {
    try {
        f();
    } catch (const InputError& e) {
        return e.what();
    }
    return "";
}

const std::vector<Hospital> kHospitals = {Hospital(0, "H0", Location(36.15, -86.80), "Hospital A ED"),
                                          Hospital(1, "H1", Location(36.20, -86.70), "Hospital B ED")};

struct Loader {
    std::string name;
    std::string header;
    std::string goodRow;
    std::string badRow;  // a row whose numeric cell does not parse
    std::function<void(HistoricalEMSServiceModel&, const std::string&)> load;
};

const std::vector<Loader> kLoaders = {
    {"scene", "Category,mean,variance,std,min,count\n", "Medical,600,90000,300,60,40\n",
     "Medical,abc,90000,300,60,40\n",
     [](HistoricalEMSServiceModel& m, const std::string& p) { m.loadSceneTimeStats(p); }},
    {"transport", "Category,transport_probability,count\n", "Medical,0.45,100\n", "Medical,0.45,many\n",
     [](HistoricalEMSServiceModel& m, const std::string& p) { m.loadTransportStats(p); }},
    {"overall", "Category,mean,variance,std,count\n", "Overall,1270,360000,600,5000\n", "Overall,1270,360000,x,5000\n",
     [](HistoricalEMSServiceModel& m, const std::string& p) { m.loadHospitalTimeStats(p); }},
    {"zones", "FireBeat,Destination,count,zone_total,probability\n", "10,Hospital A ED,10,10,1.0\n",
     "10,Hospital A ED,10,10,high\n",
     [](HistoricalEMSServiceModel& m, const std::string& p) { m.loadZoneHospitalProbs(p, kHospitals); }},
    {"coupling", "parameter,value\n",
     "baseline_sec,495\nceiling_sec,937\nresidual_mean_sec,20\nresidual_std_sec,373\n", "baseline_sec,soon\n",
     [](HistoricalEMSServiceModel& m, const std::string& p) { m.loadSceneTimeCouplingParams(p); }},
    {"bydest", "Hospital,mean,variance,std,count\n", "Hospital A ED,1325,395000,628,900\n",
     "Hospital A ED,1325,395000,628,lots\n",
     [](HistoricalEMSServiceModel& m, const std::string& p) { m.loadHospitalTimeByDest(p); }},
    {"multimedic", "medic_count,transport_count,probability,sample_count\n", "1,0,0.5,10\n1,1,0.5,10\n",
     "1,zero,0.5,10\n", [](HistoricalEMSServiceModel& m, const std::string& p) { m.loadMultiMedicTransportDist(p); }},
};

// Keeps what the logger writes while it lives (the test logger runs at debug with its console sink off).
class LogCapture {
public:
    LogCapture() { utils::Logger::get()->sinks().push_back(sink_); }
    ~LogCapture() {
        auto& sinks = utils::Logger::get()->sinks();
        sinks.erase(std::remove(sinks.begin(), sinks.end(), sink_), sinks.end());
    }
    bool contains(const std::string& text) const {
        for (const std::string& line : sink_->last_formatted()) {
            if (line.find(text) != std::string::npos) return true;
        }
        return false;
    }

private:
    std::shared_ptr<spdlog::sinks::ringbuffer_sink_mt> sink_ = std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(50);
};

}  // namespace

TEST(EmsLoadersTest, GoodFilesLoad) {
    for (const auto& l : kLoaders) {
        HistoricalEMSServiceModel model(42);
        std::string path = writeTemp(l.name + "_good.csv", l.header + l.goodRow);
        EXPECT_EQ(errorOf([&] { l.load(model, path); }), "") << l.name;
    }
}

TEST(EmsLoadersTest, MissingFileIsNamed) {
    for (const auto& l : kLoaders) {
        HistoricalEMSServiceModel model(42);
        std::string err = errorOf([&] { l.load(model, "/no/such/" + l.name + ".csv"); });
        EXPECT_NE(err.find("Cannot open"), std::string::npos) << l.name << ": " << err;
        EXPECT_NE(err.find("/no/such/" + l.name + ".csv"), std::string::npos) << l.name << ": " << err;
    }
}

TEST(EmsLoadersTest, BadRowIsNamed) {
    for (const auto& l : kLoaders) {
        HistoricalEMSServiceModel model(42);
        std::string path = writeTemp(l.name + "_bad.csv", l.header + l.badRow);
        std::string err = errorOf([&] { l.load(model, path); });
        EXPECT_EQ(err.rfind(path + ":2: column '", 0), 0u) << l.name << ": " << err;
    }
}

TEST(EmsLoadersTest, HeaderOnlyIsAnError) {
    for (const auto& l : kLoaders) {
        HistoricalEMSServiceModel model(42);
        std::string path = writeTemp(l.name + "_empty.csv", l.header);
        EXPECT_NE(errorOf([&] { l.load(model, path); }), "") << l.name;
    }
}

TEST(EmsLoadersTest, UnknownDestinationIsNamed) {
    HistoricalEMSServiceModel model(42);
    std::string path = writeTemp("zones_unknown.csv",
                                 "FireBeat,Destination,count,zone_total,probability\n10,Mystery Hospital,10,10,1.0\n");
    EXPECT_EQ(errorOf([&] { model.loadZoneHospitalProbs(path, kHospitals); }),
              path + ":2: Destination 'Mystery Hospital' is not a hospital in HOSPITALS_CSV_PATH");
}

// A beat may sum to less than 1 (rare destinations left out of the file): the missing share goes to the
// nearest hospital. More than 1 is an error.
TEST(EmsLoadersTest, ZoneProbabilitiesBelowOneLoad) {
    initTestEnv();
    LogCapture log;
    HistoricalEMSServiceModel model(42);
    std::string path = writeTemp("zones_short.csv",
                                 "FireBeat,Destination,count,zone_total,probability\n"
                                 "10,Hospital A ED,5,10,0.5\n10,Hospital B ED,3,10,0.3\n"
                                 "11,Hospital A ED,30,30,1.0\n");
    EXPECT_EQ(errorOf([&] { model.loadZoneHospitalProbs(path, kHospitals); }), "");
    EXPECT_TRUE(log.contains(path + ": 1 of 2 FireBeats have probabilities summing below 1; their missing share, "
                                    "5.0% of all transports (weighted by zone_total), goes to the nearest hospital"));
}

TEST(EmsLoadersTest, ZoneProbabilitiesAboveOneAreNamed) {
    HistoricalEMSServiceModel model(42);
    std::string path = writeTemp("zones_over.csv",
                                 "FireBeat,Destination,count,zone_total,probability\n"
                                 "10,Hospital A ED,6,10,0.6\n10,Hospital B ED,6,10,0.6\n");
    EXPECT_EQ(errorOf([&] { model.loadZoneHospitalProbs(path, kHospitals); }),
              path + ": probabilities for FireBeat '10' sum to 1.200000, more than 1");
}

// Every hospital is 500 s away except Hospital A (index 0), 50 s away.
class HospitalANearest : public FixedTravelTimeModel {
public:
    std::pair<float, std::vector<Location>> getTravelTimeAndRoute(const Location&, const Location& to) override {
        return {to.lat == kHospitals[0].getLocation().lat ? 50.0f : 500.0f, {}};
    }
};

// A draw past the beat's cumulative probability (its missing share) goes to the nearest hospital.
TEST(EmsLoadersTest, MissingShareGoesToNearestHospital) {
    initTestEnv();
    HistoricalEMSServiceModel model(42);
    std::string path = writeTemp("zones_tiny.csv",
                                 "FireBeat,Destination,count,zone_total,probability\n"
                                 "10,Hospital B ED,1,10000,0.0001\n");
    ASSERT_EQ(errorOf([&] { model.loadZoneHospitalProbs(path, kHospitals); }), "");
    model.setZoneBeatNames({{0, "10"}});
    Incident incident(0, 1, 36.16, -86.78, IncidentType::BuildingFire, IncidentLevel::Low, 1709251850,
                      IncidentCategory::Nine);
    incident.zoneIndex = 0;
    State state;
    state.setHospitals(kHospitals);
    HospitalANearest travel;
    for (int i = 0; i < 20; ++i) EXPECT_EQ(model.selectHospital(incident, state, travel), 0);
}

// "Not Applicable" rows are skipped without rescaling: their share joins the missing share, which goes to
// the nearest hospital.
TEST(EmsLoadersTest, NotApplicableShareGoesToNearestHospital) {
    initTestEnv();
    LogCapture log;
    HistoricalEMSServiceModel model(42);
    std::string path = writeTemp("zones_na.csv",
                                 "FireBeat,Destination,count,zone_total,probability\n"
                                 "10,Hospital A ED,6,10,0.6\n10,Not Applicable,1,10,0.1\n"
                                 "10,Hospital B ED,3,10,0.3\n"
                                 "11,Not Applicable,9999,10000,0.9999\n11,Hospital B ED,1,10000,0.0001\n");
    ASSERT_EQ(errorOf([&] { model.loadZoneHospitalProbs(path, kHospitals); }), "");
    EXPECT_TRUE(log.contains(path + ": skipped 2 rows with Destination 'Not Applicable' (FireBeats 10, 11); "
                                    "their share goes to the nearest hospital"));

    // Beat 11 keeps Hospital B at 0.0001; nearly every draw is in the missing share and goes to Hospital A.
    model.setZoneBeatNames({{0, "11"}});
    Incident incident(0, 1, 36.16, -86.78, IncidentType::BuildingFire, IncidentLevel::Low, 1709251850,
                      IncidentCategory::Nine);
    incident.zoneIndex = 0;
    State state;
    state.setHospitals(kHospitals);
    HospitalANearest travel;
    for (int i = 0; i < 20; ++i) EXPECT_EQ(model.selectHospital(incident, state, travel), 0);
}

TEST(EmsLoadersTest, BeatWithOnlyNotApplicableIsNamed) {
    HistoricalEMSServiceModel model(42);
    std::string path = writeTemp("zones_only_na.csv",
                                 "FireBeat,Destination,count,zone_total,probability\n"
                                 "10,Hospital A ED,10,10,1.0\n33L1,Not Applicable,4,4,1.0\n");
    EXPECT_EQ(errorOf([&] { model.loadZoneHospitalProbs(path, kHospitals); }),
              path + ": FireBeat '33L1' has only 'Not Applicable' destinations");
}

TEST(EmsLoadersTest, CouplingNeedsAllFourParameters) {
    HistoricalEMSServiceModel model(42);
    std::string path = writeTemp("coupling_short.csv", "parameter,value\nbaseline_sec,495\nceiling_sec,937\n");
    std::string err = errorOf([&] { model.loadSceneTimeCouplingParams(path); });
    EXPECT_EQ(err.rfind(path + ": missing parameter 'residual_", 0), 0u) << err;
}
