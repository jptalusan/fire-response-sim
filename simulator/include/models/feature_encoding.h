#ifndef FEATURE_ENCODING_H
#define FEATURE_ENCODING_H

#include <map>
#include <string>

// One-hot encoding with the first category dropped: sets features[prefix + name] to 1 for the name whose
// index is valueIndex and 0 for every other name with index > 0. A valueIndex of -1 (unknown value) or 0
// (the dropped category) leaves them all 0.
void fillOneHot(std::map<std::string, float>& features, const std::string& prefix,
                const std::map<std::string, int>& mapping, int valueIndex);

#endif  // FEATURE_ENCODING_H
