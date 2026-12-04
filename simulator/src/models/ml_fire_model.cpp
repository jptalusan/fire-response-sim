#include "models/fire_model.h"
#include "models/feature_encoding.h"
#include "utils/constants.h"
#include "utils/error.h"
#include "utils/logger.h"
#include "enums.h"
#include <set>
#include <string>
#include <algorithm>
#include <fstream>

MLFireModel::MLFireModel([[maybe_unused]] unsigned int seed, const std::string& model_path, const std::string& config_path, const std::string& apparatus_csv_path){
    onnx_predictor_ = std::make_unique<ONNXPredictor>();
    loadFeatureConfig(config_path);  // first, for the expected input width
    loadONNXModel(model_path);
    apparatus_requirements_ = loadApparatusRequirementsCsv(apparatus_csv_path);
    LOG_INFO("[MLFireModel] Initialized with {} expected input features", expected_input_features_);
}

std::unordered_map<ApparatusType, int> MLFireModel::calculateApparatusCount(const Incident& incident) {
    return requiredApparatus(apparatus_requirements_, incident);
}

double MLFireModel::computeResolutionTime(State& state, const Incident& incident) {
    std::vector<float> features = extractFeatures(state, incident);
    float predicted_time = onnx_predictor_->predict(features);
    ++predictions_;
    if (predicted_time < 0) {
        // Kept from upstream: a negative prediction becomes 45 minutes, counted for logRunSummary.
        ++negativePredictions_;
        LOG_DEBUG("[MLFireModel] Negative prediction {:.2f} s for incident {} ({}), using 45 minutes",
                  predicted_time, incident.incident_id, to_string(incident.category));
        return 45 * constants::SECONDS_IN_MINUTE;
    }
    double response_time = static_cast<double>(predicted_time);
    LOG_DEBUG("[MLFireModel] Predicted response time: {:.2f} seconds for incident category: {}",
              response_time, to_string(incident.category));
    return response_time;
}

void MLFireModel::logRunSummary() const {
    if (negativePredictions_ > 0) {
        LOG_WARN("[MLFireModel] {} of {} predictions were negative and replaced by 45 minutes",
                 negativePredictions_, predictions_);
    }
}

void MLFireModel::loadONNXModel(const std::string& model_path) {
    onnx_predictor_->loadModel(model_path, static_cast<size_t>(expected_input_features_));
}

void MLFireModel::loadFeatureConfig(const std::string& config_path) {
    LOG_INFO("[MLFireModel] Loading feature configuration from: {}", config_path);
    config_path_ = config_path;
    std::ifstream config_file(config_path);
    if (!config_file.is_open()) {
        throw ConfigError("FEATURES_PATH=" + config_path + ": cannot open");
    }
    feature_config_ = nlohmann::json::parse(config_file, nullptr, false);
    if (feature_config_.is_discarded() || !feature_config_.is_object()) {
        throw ConfigError("FEATURES_PATH=" + config_path + ": not a JSON object");
    }
    auto require = [&](bool ok, const std::string& what) {
        if (!ok) throw ConfigError("FEATURES_PATH=" + config_path + ": " + what);
    };
    const auto& c = feature_config_;
    require(c.contains("model_info") && c["model_info"].is_object() && c["model_info"].contains("input_features") &&
                c["model_info"]["input_features"].is_number_integer() && c["model_info"]["input_features"].get<int>() > 0,
            "missing model_info.input_features (a positive integer)");
    require(c.contains("feature_order") && c["feature_order"].is_array(), "missing feature_order (a list of names)");
    require(c.contains("numerical_features") && c["numerical_features"].is_object(), "missing numerical_features");
    require(c.contains("categorical_features") && c["categorical_features"].is_object(),
            "missing categorical_features");
    const auto& scaler = c["numerical_features"].value("scaler_params", nlohmann::json::object());
    size_t nNumerical = c["numerical_features"].value("names", nlohmann::json::array()).size();
    require(scaler.value("mean", nlohmann::json::array()).size() == nNumerical &&
                scaler.value("scale", nlohmann::json::array()).size() == nNumerical,
            "numerical_features.scaler_params mean and scale must have one value per name");
    for (const auto& scale : scaler.value("scale", nlohmann::json::array())) {
        require(scale.is_number() && scale.get<double>() != 0.0, "numerical_features.scaler_params.scale has a 0");
    }

    try {
        // Extract model info
        auto model_info = feature_config_["model_info"];
        expected_input_features_ = model_info["input_features"].get<int>();
        model_type_ = model_info.value("model_type", "unknown");

        // Extract numerical features and scaling parameters
        if (feature_config_.contains("numerical_features")) {
            auto numerical_config = feature_config_["numerical_features"];
            numerical_features_ = numerical_config.value("names", std::vector<std::string>());
            
            if (numerical_config.contains("scaler_params")) {
                auto scaler_params = numerical_config["scaler_params"];
                auto means = scaler_params.value("mean", std::vector<double>());
                auto scales = scaler_params.value("scale", std::vector<double>());
                
                for (size_t i = 0; i < numerical_features_.size() && i < means.size() && i < scales.size(); ++i) {
                    numerical_scaling_[numerical_features_[i]] = {means[i], scales[i]};
                }
            }
        }
        
        // Extract categorical features and encodings
        if (feature_config_.contains("categorical_features")) {
            auto categorical_config = feature_config_["categorical_features"];
            categorical_features_ = categorical_config.value("original_names", std::vector<std::string>());
            
            if (categorical_config.contains("categories")) {
                auto categories = categorical_config["categories"];
                for (auto& [feature_name, category_info] : categories.items()) {
                    std::map<std::string, int> feature_mapping;
                    
                if (category_info.contains("encoded_categories")) {
                    auto encoded_categories = category_info["encoded_categories"];
                    for (size_t i = 0; i < encoded_categories.size(); ++i) {
                        std::string category_value;
                        if (encoded_categories[i].is_string()) {
                            category_value = encoded_categories[i].get<std::string>();
                        } else {
                            // Convert numeric values to string with .0 format to match runtime usage
                            double val = encoded_categories[i].get<double>();
                            category_value = std::to_string(static_cast<int>(val)) + ".0";
                        }
                        
                        // Handle NaN special case
                        if (encoded_categories[i].is_null() || 
                            (encoded_categories[i].is_string() && encoded_categories[i] == "NaN")) {
                            category_value = "nan";
                        }
                        
                        feature_mapping[category_value] = static_cast<int>(i + 1); // +1 because first is dropped
                    }
                }
                
                // Add dropped category as 0 (all zeros in one-hot)
                if (category_info.contains("dropped_category")) {
                    std::string dropped_value;
                    auto dropped_category = category_info["dropped_category"];
                    
                    if (dropped_category.is_string()) {
                        dropped_value = dropped_category.get<std::string>();
                    } else if (dropped_category.is_number()) {
                        // Convert numeric values to string with .0 format to match runtime usage
                        double val = dropped_category.get<double>();
                        dropped_value = std::to_string(static_cast<int>(val)) + ".0";
                    } else if (dropped_category.is_null()) {
                        dropped_value = "nan";
                    }
                    
                    feature_mapping[dropped_value] = 0;
                }
                    
                    categorical_mappings_[feature_name] = feature_mapping;
                }
            }
        }
        
        // The exact feature order the model was trained with.
        feature_order_ = feature_config_["feature_order"].get<std::vector<std::string>>();
        LOG_INFO("[MLFireModel] Loaded feature order with {} features", feature_order_.size());
        
        LOG_INFO("[MLFireModel] Loaded feature config - {} numerical, {} categorical features", 
                numerical_features_.size(), categorical_features_.size());
        LOG_INFO("[MLFireModel] Expected input features: {}", expected_input_features_);
        
        // Log first few features in the order for debugging
        if (!feature_order_.empty()) {
            LOG_DEBUG("[MLFireModel] First 20 features in order:");
            for (size_t i = 0; i < std::min(static_cast<size_t>(20), feature_order_.size()); ++i) {
                LOG_DEBUG("  [{}] {}", i, feature_order_[i]);
            }
        }
        
    } catch (const nlohmann::json::exception& e) {
        throw ConfigError("FEATURES_PATH=" + config_path + ": " + e.what());
    }
    if (feature_order_.size() != static_cast<size_t>(expected_input_features_)) {
        throw ConfigError("FEATURES_PATH=" + config_path + ": feature_order has " +
                          std::to_string(feature_order_.size()) + " names, model_info.input_features is " +
                          std::to_string(expected_input_features_));
    }
}

std::vector<float> MLFireModel:: extractFeatures([[maybe_unused]]const State& state, const Incident& incident) {
    std::vector<float> all_features;
    
    // Create a map of all possible features
    std::map<std::string, float> feature_map;
    
    // Extract all individual features and store them in the map
    
    // 1. Extract temporal features
    int hour = extractHour(incident.reportTime);
    int day_of_week = extractDayOfWeek(incident.reportTime);
    int month = extractMonth(incident.reportTime);
    int quarter = extractQuarter(incident.reportTime);
    int day_of_year = extractDayOfYear(incident.reportTime);
    bool is_weekend = (day_of_week == 5 || day_of_week == 6);
    bool is_night = (hour >= 22 || hour <= 6);
    bool is_rush_hour = ((hour >= 7 && hour <= 9) || (hour >= 16 && hour <= 18));
    bool is_business_hours = (hour >= 9 && hour <= 17 && day_of_week < 5);
    
    // Store numerical features
    feature_map["hour"] = scaleNumericalFeature("hour", static_cast<float>(hour));
    feature_map["day_of_week"] = scaleNumericalFeature("day_of_week", static_cast<float>(day_of_week));
    feature_map["month"] = scaleNumericalFeature("month", static_cast<float>(month));
    feature_map["quarter"] = scaleNumericalFeature("quarter", static_cast<float>(quarter));
    feature_map["day_of_year"] = scaleNumericalFeature("day_of_year", static_cast<float>(day_of_year));
    feature_map["is_weekend"] = scaleNumericalFeature("is_weekend", is_weekend ? 1.0f : 0.0f);
    feature_map["is_night"] = scaleNumericalFeature("is_night", is_night ? 1.0f : 0.0f);
    feature_map["is_rush_hour"] = scaleNumericalFeature("is_rush_hour", is_rush_hour ? 1.0f : 0.0f);
    feature_map["is_business_hours"] = scaleNumericalFeature("is_business_hours", is_business_hours ? 1.0f : 0.0f);
    
    // 2. Extract geographic features
    feature_map["lat"] = scaleNumericalFeature("lat", static_cast<float>(incident.lat));
    feature_map["lon"] = scaleNumericalFeature("lon", static_cast<float>(incident.lon));
    
    // ISSUE Don't hard code this.
    double city_center_lat = 36.1627;
    double city_center_lon = -86.7816;
    double distance = calculateDistanceFromCenter(incident.lat, incident.lon, city_center_lat, city_center_lon);
    feature_map["distance_from_center"] = scaleNumericalFeature("distance_from_center", static_cast<float>(distance));
    
    // 3. Extract categorical features and create one-hot encodings
    
    // Shift
    std::string shift;
    if (hour >= 6 && hour < 14) {
        shift = "Day";
    } else if (hour >= 14 && hour < 22) {
        shift = "Evening";  
    } else {
        shift = "Night";
    }
    auto shift_encoded = encodeCategoricalFeature("shift", shift);
    
    // Season
    std::string season;
    if (month == 12 || month == 1 || month == 2) {
        season = "Winter";
    } else if (month >= 3 && month <= 5) {
        season = "Spring";
    } else if (month >= 6 && month <= 8) {
        season = "Summer";
    } else {
        season = "Fall";
    }
    auto season_encoded = encodeCategoricalFeature("season", season);
    
    // Category
    std::string category_str = to_string(incident.category);
    
    // Zone ID
    std::string zone_id;
    if (incident.zoneIndex >= 0) {
        zone_id = std::to_string(incident.zoneIndex) + ".0"; // Use integer conversion, not float
    } else {
        zone_id = "nan";
    }
    
    // Incident type - use original CSV string if available, fall back to enum to_string
    std::string incident_type = incident.incident_type_str.empty()
        ? to_string(incident.incident_type) : incident.incident_type_str;

    // Store categorical features in the map
    // For categorical features, we need to store each one-hot encoded feature separately
    
    // Shift features
    if (shift_encoded.size() >= 1) feature_map["shift_Evening"] = shift_encoded[0];
    if (shift_encoded.size() >= 2) feature_map["shift_Night"] = shift_encoded[1];
    
    // Season features  
    if (season_encoded.size() >= 1) feature_map["season_Spring"] = season_encoded[0];
    if (season_encoded.size() >= 2) feature_map["season_Summer"] = season_encoded[1];
    if (season_encoded.size() >= 3) feature_map["season_Winter"] = season_encoded[2];
    
    // Category, ZONE_ID and incident type: each name's column gets its own value, whatever the text order.
    auto oneHot = [&](const std::string& feature, const std::string& value) {
        auto mapping = categorical_mappings_.find(feature);
        if (mapping == categorical_mappings_.end()) return;  // a feature this model was not trained on
        auto found = mapping->second.find(value);
        if (found == mapping->second.end()) encodeCategoricalFeature(feature, value);  // logs the unknown value once
        fillOneHot(feature_map, feature + "_", mapping->second,
                   found == mapping->second.end() ? -1 : found->second);
    };
    oneHot("category", category_str);
    oneHot("ZONE_ID", zone_id);
    oneHot("incident_type", incident_type);
    
    // 4. Build the feature vector in the exact order from the feature config.
    all_features.reserve(feature_order_.size());
    for (const std::string& feature_name : feature_order_) {
        auto it = feature_map.find(feature_name);
        if (it == feature_map.end()) {
            throw std::runtime_error("[MLFireModel] incident " + std::to_string(incident.incident_id) + " (" +
                                     to_string(incident.category) + "): feature '" + feature_name +
                                     "' from FEATURES_PATH " + config_path_ + " was not computed");
        }
        all_features.push_back(it->second);
    }
    LOG_DEBUG("[MLFireModel] Extracted {} features", all_features.size());

    return all_features;
}

void MLFireModel::validateFeatureOrder() const {
    if (feature_order_.empty()) {
        LOG_ERROR("[MLFireModel] No feature order loaded from JSON!");
        return;
    }
    
    if (static_cast<int>(feature_order_.size()) != expected_input_features_) {
        LOG_ERROR("[MLFireModel] Feature order size ({}) doesn't match expected features ({})", 
                  feature_order_.size(), expected_input_features_);
        return;
    }
    
    // Verify that all numerical features come first
    size_t numerical_count = numerical_features_.size();
    bool found_categorical = false;
    
    for (size_t i = 0; i < feature_order_.size(); ++i) {
        const std::string& feature_name = feature_order_[i];
        
        // Check if this is a numerical feature
        bool is_numerical = std::find(numerical_features_.begin(), numerical_features_.end(), feature_name) != numerical_features_.end();
        
        if (is_numerical && found_categorical) {
            LOG_ERROR("[MLFireModel] Numerical feature '{}' found after categorical features at position {}", feature_name, i);
        }
        
        if (!is_numerical && i < numerical_count) {
            found_categorical = true;
        }
    }
    
    LOG_INFO("[MLFireModel] Feature order validation completed");
}

void MLFireModel::printFeatureOrder(size_t max_features) const {
    if (feature_order_.empty()) {
        LOG_INFO("[MLFireModel] No feature order available");
        return;
    }
    
    LOG_INFO("[MLFireModel] Feature Order (showing first {} of {} features):", 
             std::min(max_features, feature_order_.size()), feature_order_.size());
    
    for (size_t i = 0; i < std::min(max_features, feature_order_.size()); ++i) {
        // Determine if this is numerical or categorical
        std::string type = "categorical";
        if (std::find(numerical_features_.begin(), numerical_features_.end(), feature_order_[i]) != numerical_features_.end()) {
            type = "numerical";
        }
        
        LOG_INFO("  [{:3}] {} ({})", i, feature_order_[i], type);
    }
}

float MLFireModel::scaleNumericalFeature(const std::string& feature_name, float value) {
    auto it = numerical_scaling_.find(feature_name);
    if (it != numerical_scaling_.end()) {
        double mean = it->second.first;
        double scale = it->second.second;
        return static_cast<float>((value - mean) / scale);
    }
    
    static std::set<std::string> warned_features;
    if (warned_features.insert(feature_name).second) {
        LOG_WARN("[MLFireModel] No scaling parameters found for feature: {}", feature_name);
    }
    return value; // Return unscaled if no parameters found
}

std::vector<float> MLFireModel::encodeCategoricalFeature(const std::string& feature_name, const std::string& value) {
    std::vector<float> encoded_features;
    
    auto feature_mapping = categorical_mappings_.find(feature_name);
    if (feature_mapping != categorical_mappings_.end()) {
        auto value_mapping = feature_mapping->second.find(value);
        
        if (value_mapping != feature_mapping->second.end()) {
            int category_index = value_mapping->second;
            
            // Create one-hot encoding (excluding the dropped category which is all zeros)
            int num_categories = feature_mapping->second.size() - 1; // -1 for dropped category
            
            for (int i = 1; i <= num_categories; ++i) { // Start from 1 to skip dropped
                encoded_features.push_back(category_index == i ? 1.0f : 0.0f);
            }
        } else {
            static std::set<std::string> warned_categories;
            std::string key = feature_name + "::" + value;
            if (warned_categories.insert(key).second) {
                LOG_WARN("[MLFireModel] Unknown category '{}' for feature '{}', using all zeros", value, feature_name);
            }
            // Handle unknown categories (all zeros for drop='first' encoding)
            int num_categories = feature_mapping->second.size() - 1;
            encoded_features.assign(num_categories, 0.0f);
        }
    } else {
        // Expected for features this model was not trained on (e.g. ZONE_ID); the value is never used.
        LOG_DEBUG("[MLFireModel] No encoding found for categorical feature: {}", feature_name);
        encoded_features.push_back(0.0f); // Default single feature
    }
    
    return encoded_features;
}
