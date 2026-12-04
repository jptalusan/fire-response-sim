#pragma once
#include <vector>
#include <algorithm>
#include <iomanip>
#include <sstream>
#include <ctime>
#include <string>
#include <queue>
#include <limits>
#include "objects/incident.h"

namespace utils {
// The first `limit` items (all by default) joined with `separator`.
inline std::string joinFirst(const std::vector<std::string>& items, const std::string& separator,
                             size_t limit = std::numeric_limits<size_t>::max()) {
    std::string joined;
    for (size_t i = 0; i < items.size() && i < limit; ++i) joined += (i ? separator : "") + items[i];
    return joined;
}

// Format a time_t as a human-readable string
inline std::string formatTime(std::time_t t) {
    std::ostringstream oss;
    std::tm tm = {};
    gmtime_r(&t, &tm);
    oss << std::put_time(&tm, "%Y-%m-%d %H:%M:%S");
    return oss.str();
}
} // namespace utils