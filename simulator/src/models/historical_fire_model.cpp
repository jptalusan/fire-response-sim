#include "models/fire_model.h"
#include <random>
#include <fstream>
#include <sstream>
#include <algorithm>
#include "utils/logger.h"
#include "enums.h"
#include "utils/constants.h"
#include "utils/error.h"
#include "io/csv.h"

HistoricalFireModel::HistoricalFireModel(unsigned int seed, const std::string& csv_path, const std::string& resolution_stats_path)
    : rng_(seed), dist_(0.0, 1.0) {
    apparatus_requirements_ = loadApparatusRequirementsCsv(csv_path);
    for (const auto& [category, reqs] : apparatus_requirements_) {
        if (reqs.empty()) {
            throw IncidentRequirementsError(csv_path + ": no apparatus requirements for category: " + to_string(category));
        }
    }
    loadResolutionStats(resolution_stats_path);
}

// header=Enum,count,mean,std,min,25%,50%,75%,max; count is written as "190.0" and std is empty for count 1.
void HistoricalFireModel::loadResolutionStats(const std::string& csv_path) {
    CsvReader reader(csv_path, "RESOLUTION_STATS_CSV_PATH");
    CsvRow row;
    if (!reader.next(row)) throw InputError("RESOLUTION_STATS_CSV_PATH '" + csv_path + "' is empty");
    reader.requireColumns(row, 9);
    int totalCount = 0;
    while (reader.next(row)) {
        reader.requireColumns(row, 9);
        const auto& f = row.fields;
        const std::string where = csv_path + ":" + std::to_string(row.lineNo);
        IncidentCategory category = stringToIncidentCategory(f[0]);
        if (category == IncidentCategory::Invalid) {
            throw InputError(where + ": column 'Enum' value '" + f[0] + "' is not a known incident category");
        }
        if (resolution_stats_.count(category)) {
            throw InputError(where + ": category '" + f[0] + "' appears more than once");
        }
        ResolutionStats stats;
        stats.count = parseIntegralDouble(f[1], csv_path, row.lineNo, "count");
        stats.mean = parseDouble(f[2], csv_path, row.lineNo, "mean");
        double stddev = f[3].empty() ? 0.0 : parseDouble(f[3], csv_path, row.lineNo, "std");
        if (stats.count < 0 || stddev < 0) {
            throw InputError(where + ": count and std must be >= 0");
        }
        stats.variance = stddev * stddev;
        resolution_stats_[category] = stats;
        totalCount += stats.count;
    }
    if (totalCount == 0) {
        throw InputError("RESOLUTION_STATS_CSV_PATH '" + csv_path + "' has no rows with count > 0");
    }
    LOG_INFO("[HistoricalFireModel] Loaded resolution stats for {} categories from {}", resolution_stats_.size(),
             csv_path);
}

// Samples mean + std * z with z from N(0, 1). libstdc++'s normal_distribution(mean, std) returns the same
// value, so draws are unchanged, and a std of 0 gives the mean instead of an invalid distribution.
double HistoricalFireModel::computeResolutionTime(State& state, const Incident& incident) {
    state.getSystemTime();
    auto it = resolution_stats_.find(incident.category);
    if (it != resolution_stats_.end()) {
        std::normal_distribution<double> normal_dist(0.0, 1.0);
        double sampled_time = it->second.mean + std::sqrt(it->second.variance) * normal_dist(rng_);
        return std::max(sampled_time, 1.0);
    }

    // No stats for this category: sample from the count-weighted mean and variance of all categories.
    if (warnedMissingStats_.insert(incident.category).second) {
        LOG_WARN("[HistoricalFireModel] No resolution stats for category {}; using the weighted mean of all categories",
                 to_string(incident.category));
    }
    double weighted_mean_sum = 0.0;
    double weighted_variance_sum = 0.0;
    int total_count = 0;
    for (const auto& pair : resolution_stats_) {
        weighted_mean_sum += pair.second.mean * pair.second.count;
        weighted_variance_sum += pair.second.variance * pair.second.count;
        total_count += pair.second.count;
    }
    double weighted_mean = weighted_mean_sum / total_count;
    double weighted_variance = weighted_variance_sum / total_count;

    std::normal_distribution<double> fallback_dist(0.0, 1.0);
    double sampled_time = weighted_mean + std::sqrt(weighted_variance) * fallback_dist(rng_);
    return std::max(sampled_time, 1.0);
}

bool HistoricalFireModel::shouldResolveIncident(double probability) {
    double sample = dist_(rng_);
    sample = std::clamp(sample, 0.1, 1.0);
    return sample < probability;
}

std::unordered_map<ApparatusType, int> HistoricalFireModel::calculateApparatusCount(const Incident& incident) {
    return requiredApparatus(apparatus_requirements_, incident);
}