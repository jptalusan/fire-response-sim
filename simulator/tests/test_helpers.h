#pragma once

#include <nlohmann/json.hpp>

#include "config/EnvLoader.h"
#include "config/cli.h"
#include "utils/logger.h"
#include "models/travel_time_model.h"

// Initialises EnvLoader with defaultConfig() plus quiet logging and the overrides, then the logger.
inline void initTestEnv(const nlohmann::json& overrides = nlohmann::json::object()) {
    nlohmann::json config = defaultConfig();
    config["LOG_LEVEL"] = "off";
    config["LOGS_PATH"] = "";
    for (const auto& [key, value] : overrides.items()) config[key] = value;
    EnvLoader::init(config.dump(), "json");
    utils::Logger::init("test");
}

// Every source reaches every destination in 100 s.
class FixedTravelTimeModel : public TravelTimeModel {
public:
    std::pair<float, std::vector<Location>> getTravelTimeAndRoute(const Location&, const Location&) override {
        return {100.0f, {}};
    }
    std::vector<std::vector<double>> getTravelTimeMatrix(const std::vector<Location>& sources,
                                                         const std::vector<Location>& destinations) override {
        return std::vector<std::vector<double>>(sources.size(), std::vector<double>(destinations.size(), 100.0));
    }
};
