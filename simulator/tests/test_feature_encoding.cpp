#include <gtest/gtest.h>

#include <map>
#include <string>

#include "models/feature_encoding.h"

namespace {
// Encoder order, as in the features mapping file: text order would put "10.0" before "2.0".
const std::map<std::string, int> kZones = {{"1.0", 0}, {"2.0", 1}, {"10.0", 2}};
}  // namespace

TEST(FeatureEncodingTest, OneHotLandsOnItsOwnName) {
    std::map<std::string, float> features;
    fillOneHot(features, "ZONE_ID_", kZones, kZones.at("2.0"));
    EXPECT_EQ(features, (std::map<std::string, float>{{"ZONE_ID_2.0", 1.0f}, {"ZONE_ID_10.0", 0.0f}}));

    fillOneHot(features, "ZONE_ID_", kZones, kZones.at("10.0"));
    EXPECT_EQ(features, (std::map<std::string, float>{{"ZONE_ID_2.0", 0.0f}, {"ZONE_ID_10.0", 1.0f}}));
}

TEST(FeatureEncodingTest, DroppedOrUnknownValueIsAllZeros) {
    std::map<std::string, float> features;
    fillOneHot(features, "ZONE_ID_", kZones, 0);
    EXPECT_EQ(features, (std::map<std::string, float>{{"ZONE_ID_2.0", 0.0f}, {"ZONE_ID_10.0", 0.0f}}));
    fillOneHot(features, "ZONE_ID_", kZones, -1);
    EXPECT_EQ(features, (std::map<std::string, float>{{"ZONE_ID_2.0", 0.0f}, {"ZONE_ID_10.0", 0.0f}}));
}
