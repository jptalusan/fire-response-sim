#include "models/feature_encoding.h"

void fillOneHot(std::map<std::string, float>& features, const std::string& prefix,
                const std::map<std::string, int>& mapping, int valueIndex) {
    for (const auto& [name, index] : mapping) {
        if (index > 0) features[prefix + name] = (index == valueIndex) ? 1.0f : 0.0f;
    }
}
