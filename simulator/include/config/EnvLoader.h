#ifndef ENVLOADER_H
#define ENVLOADER_H

#include <stdexcept>
#include <string>
#include <unordered_map>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <iostream>
#include <memory>
#include <nlohmann/json.hpp>
#include "utils/error.h"

using json = nlohmann::json;

class EnvLoader {
public:
    // Singleton pattern: get the shared instance
    static std::shared_ptr<EnvLoader> getInstance() {
        return instance;
    }
    
    // Initialize the singleton instance once with JSON string
    static void init(const std::string& json_config, const std::string& type = "json") {
        if (type == "json") {
            instance = std::shared_ptr<EnvLoader>(new EnvLoader(json_config, true));
        } else if (type == "file") {
            instance = std::shared_ptr<EnvLoader>(new EnvLoader(json_config, false));
        } else {
            throw ConfigError("EnvLoader::init: invalid type '" + type + "' (use 'json' or 'file')");
        }
    }

    // Backward compatibility: initialize with .env file (old behavior)
    static void initFromFile(const std::string& filename = ".env") {
        instance = std::shared_ptr<EnvLoader>(new EnvLoader(filename, false));
    }

    // Every setting has a value: defaultConfig() fills the ones the caller did not give.
    std::string get(const std::string& key) const {
        auto it = env_map.find(key);
        if (it == env_map.end()) {
            throw std::logic_error("setting " + key + " is not set (it must be in defaultConfig())");
        }
        return it->second;
    }

    // Every loaded key and value.
    const std::unordered_map<std::string, std::string>& values() const { return env_map; }

    // Optional: explicit cleanup method (for tests)
    static void cleanup() {
        instance.reset();  // This will delete the object if it's the last reference
    }

private:
    // Private constructor for singleton pattern - supports both JSON and file input
    explicit EnvLoader(const std::string& input, bool is_json = true) {
        if (is_json) {
            // Parse JSON configuration
            try {
                auto json_data = json::parse(input);
                
                // Iterate through JSON object and populate env_map
                for (auto& [key, value] : json_data.items()) {
                    if (value.is_string()) {
                        env_map[key] = value.get<std::string>();
                    } else if (value.is_number_integer()) {
                        env_map[key] = std::to_string(value.get<long long>());
                    } else if (value.is_number()) {
                        env_map[key] = std::to_string(value.get<double>());
                    } else if (value.is_boolean()) {
                        env_map[key] = value.get<bool>() ? "true" : "false";
                    } else {
                        // For other types, convert to string representation
                        env_map[key] = value.dump();
                    }
                }
            } catch (const json::exception& e) {
                throw ConfigError(std::string("cannot parse JSON configuration: ") + e.what());
            }
        } else {
            // Parse .env file (original functionality)
            std::ifstream file(input);
            if (!file.is_open()) {
                throw ConfigError("cannot open ENV_PATH file '" + input + "'");
            }
            std::string line;
            while (std::getline(file, line)) {
                // Remove whitespace
                line.erase(std::remove_if(line.begin(), line.end(), ::isspace), line.end());

                // Skip comments and empty lines
                if (line.empty() || line[0] == '#') continue;

                auto delimiterPos = line.find('=');
                if (delimiterPos == std::string::npos) continue;

                std::string key = line.substr(0, delimiterPos);
                std::string value = line.substr(delimiterPos + 1);

                env_map[key] = value;
            }
        }
    }

    std::unordered_map<std::string, std::string> env_map;
    inline static std::shared_ptr<EnvLoader> instance = nullptr;
};

#endif // ENVLOADER_H
