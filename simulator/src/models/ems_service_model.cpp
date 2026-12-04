#include "models/ems_service_model.h"
#include "objects/incident.h"
#include "simulator/state.h"
#include "models/travel_time_model.h"
#include "utils/logger.h"
#include "utils/helpers.h"
#include "utils/error.h"
#include "io/csv.h"
#include <cmath>
#include <map>
#include <set>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <limits>

HistoricalEMSServiceModel::HistoricalEMSServiceModel(unsigned int seed)
    : rng_(seed), uniformDist_(0.0, 1.0) {
}

namespace {
// Opens an EMS stats CSV, checks its header has n columns, and returns the reader positioned at the first row.
CsvReader openStats(const std::string& path, const std::string& key, size_t n) {
    CsvReader reader(path, key);
    CsvRow header;
    if (!reader.next(header)) throw InputError(key + " '" + path + "' is empty");
    reader.requireColumns(header, n);
    return reader;
}

std::string at(const std::string& path, const CsvRow& row) {
    return path + ":" + std::to_string(row.lineNo);
}

double parsePositive(const std::string& field, const std::string& path, const CsvRow& row, const std::string& column) {
    double v = parseDouble(field, path, row.lineNo, column);
    if (!(v > 0)) throw InputError(at(path, row) + ": column '" + column + "' value '" + field + "' must be > 0");
    return v;
}

double parseProbability(const std::string& field, const std::string& path, const CsvRow& row,
                        const std::string& column) {
    double v = parseDouble(field, path, row.lineNo, column);
    if (v < 0 || v > 1) {
        throw InputError(at(path, row) + ": column '" + column + "' value '" + field + "' is not in [0, 1]");
    }
    return v;
}
}  // namespace

// Category,mean,variance,std,min,count
void HistoricalEMSServiceModel::loadSceneTimeStats(const std::string& csvPath) {
    CsvReader reader = openStats(csvPath, "EMS_SCENE_TIME_STATS_PATH", 6);
    CsvRow row;
    while (reader.next(row)) {
        reader.requireColumns(row, 6);
        const auto& f = row.fields;
        EMSSceneTimeStats stats;
        stats.mean = parseDouble(f[1], csvPath, row.lineNo, "mean");
        stats.variance = parseDouble(f[2], csvPath, row.lineNo, "variance");
        stats.std = parsePositive(f[3], csvPath, row, "std");
        stats.min = parseDouble(f[4], csvPath, row.lineNo, "min");
        stats.count = parseIntegralDouble(f[5], csvPath, row.lineNo, "count");
        if (!sceneTimeStats_.emplace(f[0], stats).second) {
            throw InputError(at(csvPath, row) + ": category '" + f[0] + "' appears more than once");
        }
    }
    if (sceneTimeStats_.empty()) throw InputError("EMS_SCENE_TIME_STATS_PATH '" + csvPath + "' has no rows");
    LOG_INFO("Loaded EMS scene time stats for {} categories from {}", sceneTimeStats_.size(), csvPath);
}

// Category,transport_probability,count
void HistoricalEMSServiceModel::loadTransportStats(const std::string& csvPath) {
    CsvReader reader = openStats(csvPath, "EMS_TRANSPORT_STATS_PATH", 3);
    CsvRow row;
    while (reader.next(row)) {
        reader.requireColumns(row, 3);
        const auto& f = row.fields;
        EMSTransportStats stats;
        stats.transportProbability = parseProbability(f[1], csvPath, row, "transport_probability");
        stats.count = parseIntegralDouble(f[2], csvPath, row.lineNo, "count");
        if (!transportStats_.emplace(f[0], stats).second) {
            throw InputError(at(csvPath, row) + ": category '" + f[0] + "' appears more than once");
        }
    }
    if (transportStats_.empty()) throw InputError("EMS_TRANSPORT_STATS_PATH '" + csvPath + "' has no rows");
    LOG_INFO("Loaded EMS transport stats for {} categories from {}", transportStats_.size(), csvPath);
}

// Category,mean,variance,std,count with one row (Overall)
void HistoricalEMSServiceModel::loadHospitalTimeStats(const std::string& csvPath) {
    CsvReader reader = openStats(csvPath, "HOSPITAL_TIME_STATS_PATH", 5);
    CsvRow row;
    if (!reader.next(row)) throw InputError("HOSPITAL_TIME_STATS_PATH '" + csvPath + "' has no rows");
    reader.requireColumns(row, 5);
    const auto& f = row.fields;
    hospitalTimeStats_.mean = parseDouble(f[1], csvPath, row.lineNo, "mean");
    hospitalTimeStats_.variance = parseDouble(f[2], csvPath, row.lineNo, "variance");
    hospitalTimeStats_.std = parsePositive(f[3], csvPath, row, "std");
    hospitalTimeStats_.count = parseIntegralDouble(f[4], csvPath, row.lineNo, "count");
    if (reader.next(row)) {
        throw InputError(at(csvPath, row) + ": expected one row (the overall stats), found more");
    }
    LOG_INFO("Loaded hospital time stats: mean={:.1f}s, std={:.1f}s from {}",
             hospitalTimeStats_.mean, hospitalTimeStats_.std, csvPath);
}

std::string HistoricalEMSServiceModel::getCategoryKey(const Incident& incident) const {
    // Use the original incident type string from CSV (matches EMS stats keys)
    if (!incident.incident_type_str.empty()) {
        return incident.incident_type_str;
    }
    return to_string(incident.incident_type);
}

double HistoricalEMSServiceModel::sampleNormal(double mean, double std, double minVal) {
    std::normal_distribution<double> normalDist(mean, std);
    double sampled = normalDist(rng_);
    // Clamp to per-category minimum (defaults to 60s if not specified)
    return std::max(sampled, minVal);
}

double HistoricalEMSServiceModel::computeEMSSceneTime(const Incident& incident) {
    std::string category = getCategoryKey(incident);

    // Check if we have stats for this category
    auto it = sceneTimeStats_.find(category);
    if (it != sceneTimeStats_.end() && it->second.count > 0) {
        return sampleNormal(it->second.mean, it->second.std, it->second.min);
    }

    // Try "Medical" as fallback (most common EMS incident type)
    it = sceneTimeStats_.find("Medical");
    if (it != sceneTimeStats_.end() && it->second.count > 0) {
        return sampleNormal(it->second.mean, it->second.std, it->second.min);
    }

    // Use overall weighted average if no category match
    if (!sceneTimeStats_.empty()) {
        double totalWeight = 0.0;
        double weightedSum = 0.0;
        for (const auto& [cat, stats] : sceneTimeStats_) {
            totalWeight += stats.count;
            weightedSum += stats.mean * stats.count;
        }
        if (totalWeight > 0) {
            double overallMean = weightedSum / totalWeight;
            return sampleNormal(overallMean, 380.0);  // Use default std
        }
    }

    // Fallback to hardcoded default (should rarely happen if files are loaded)
    LOG_DEBUG("Using fallback EMS scene time for category: {}", category);
    return sampleNormal(624.8, 380.2);
}

bool HistoricalEMSServiceModel::requiresHospitalTransport(const Incident& incident) {
    std::string category = getCategoryKey(incident);

    // Check if we have stats for this category
    auto it = transportStats_.find(category);
    if (it != transportStats_.end() && it->second.count > 0) {
        return uniformDist_(rng_) < it->second.transportProbability;
    }

    // Try "Medical" as fallback (most common EMS incident type)
    it = transportStats_.find("Medical");
    if (it != transportStats_.end() && it->second.count > 0) {
        return uniformDist_(rng_) < it->second.transportProbability;
    }

    // Use overall weighted average if no category match
    if (!transportStats_.empty()) {
        double totalWeight = 0.0;
        double weightedSum = 0.0;
        for (const auto& [cat, stats] : transportStats_) {
            totalWeight += stats.count;
            weightedSum += stats.transportProbability * stats.count;
        }
        if (totalWeight > 0) {
            double overallProb = weightedSum / totalWeight;
            return uniformDist_(rng_) < overallProb;
        }
    }

    // Fallback to hardcoded default
    LOG_DEBUG("Using fallback transport probability for category: {}", category);
    return uniformDist_(rng_) < 0.4562;
}

double HistoricalEMSServiceModel::computeHospitalTime() {
    if (hospitalTimeStats_.count > 0) {
        return sampleNormal(hospitalTimeStats_.mean, hospitalTimeStats_.std);
    }

    // Fallback to hardcoded default
    LOG_DEBUG("Using fallback hospital time stats");
    return sampleNormal(1270.7, 601.5);
}

double HistoricalEMSServiceModel::computeHospitalTime(const std::string& hospitalName) {
    auto it = perHospitalTimeStats_.find(hospitalName);
    if (it != perHospitalTimeStats_.end() && it->second.count > 0) {
        LOG_DEBUG("Using per-hospital turnaround for {}: mean={:.1f}s, std={:.1f}s",
                  hospitalName, it->second.mean, it->second.std);
        return sampleNormal(it->second.mean, it->second.std);
    }
    // Fallback to overall hospital time
    return computeHospitalTime();
}

double HistoricalEMSServiceModel::computeCoupledSceneTime(const Incident& incident, time_t /*medicArrivalTime*/) {
    if (!couplingParams_.loaded) {
        // Fallback to independent per-category scene time
        return computeEMSSceneTime(incident);
    }

    // Fire resolution = total fire on-scene duration
    double fireResolutionSec = difftime(incident.resolvedTime, incident.timeRespondedTo);

    // Coupled model: max(baseline, min(fire_resolution, ceiling)) + noise
    double coupled = std::max(couplingParams_.baseline_sec,
                              std::min(fireResolutionSec, couplingParams_.ceiling_sec));

    std::normal_distribution<double> noiseDist(couplingParams_.residual_mean_sec,
                                                couplingParams_.residual_std_sec);
    double sceneTime = coupled + noiseDist(rng_);

    // Minimum 60 seconds
    sceneTime = std::max(sceneTime, 60.0);

    LOG_DEBUG("Coupled scene time: fire_res={:.0f}s, coupled={:.0f}s, scene_time={:.0f}s",
              fireResolutionSec, coupled, sceneTime);
    return sceneTime;
}

int HistoricalEMSServiceModel::determineTransportCount(int medicCount, const Incident& incident) {
    if (medicCount <= 0) return 0;

    if (medicCount == 1) {
        // Single medic: use per-category transport probability
        return requiresHospitalTransport(incident) ? 1 : 0;
    }

    // Multi-medic: use multi-medic transport distribution if loaded
    if (!multiMedicDist_.empty()) {
        // Find probabilities for this medic count
        std::vector<std::pair<int, double>> probs; // (transport_count, probability)
        for (const auto& entry : multiMedicDist_) {
            if (entry.medic_count == medicCount) {
                probs.push_back({entry.transport_count, entry.probability});
            }
        }

        // If no exact match, use the highest available medic count
        if (probs.empty()) {
            int maxMedicCount = 0;
            for (const auto& entry : multiMedicDist_) {
                maxMedicCount = std::max(maxMedicCount, entry.medic_count);
            }
            for (const auto& entry : multiMedicDist_) {
                if (entry.medic_count == maxMedicCount) {
                    probs.push_back({entry.transport_count, entry.probability});
                }
            }
        }

        if (!probs.empty()) {
            // Sample from the distribution
            double randomVal = uniformDist_(rng_);
            double cumProb = 0.0;
            int sampledTransportCount = 0;

            for (const auto& [tc, p] : probs) {
                cumProb += p;
                if (randomVal < cumProb) {
                    sampledTransportCount = tc;
                    break;
                }
            }

            // Cap at 1 (simplified model: at most 1 medic transports)
            int transportCount = std::min(sampledTransportCount, 1);
            LOG_DEBUG("Multi-medic transport decision: {} medics, sampled={}, capped={}",
                      medicCount, sampledTransportCount, transportCount);
            return transportCount;
        }
    }

    // Fallback: use per-category transport probability for a single transport decision
    return requiresHospitalTransport(incident) ? 1 : 0;
}

// FireBeat,Destination,count,zone_total,probability
void HistoricalEMSServiceModel::loadZoneHospitalProbs(const std::string& csvPath,
                                                      const std::vector<Hospital>& hospitals) {
    std::unordered_map<std::string, bool> known;
    for (const auto& h : hospitals) known[h.getName()] = true;

    CsvReader reader = openStats(csvPath, "ZONE_HOSPITAL_PROBS_PATH", 5);
    CsvRow row;
    int loadedCount = 0;
    // Rows with Destination "Not Applicable" name no hospital: skipped, so their share joins the beat's
    // missing share, which selectHospital sends to the nearest hospital.
    std::set<std::string> notApplicableBeats;
    int notApplicableRows = 0;
    std::unordered_map<std::string, double> beatTotals;  // zone_total of each FireBeat
    while (reader.next(row)) {
        reader.requireColumns(row, 5);
        const auto& f = row.fields;
        beatTotals[f[0]] = parseIntegralDouble(f[3], csvPath, row.lineNo, "zone_total");
        if (f[1] == "Not Applicable") {
            notApplicableBeats.insert(f[0]);
            notApplicableRows++;
            continue;
        }
        if (!known.count(f[1])) {
            throw InputError(at(csvPath, row) + ": Destination '" + f[1] + "' is not a hospital in HOSPITALS_CSV_PATH");
        }
        ZoneHospitalProb prob;
        prob.hospitalName = f[1];
        prob.count = parseIntegralDouble(f[2], csvPath, row.lineNo, "count");
        prob.probability = parseProbability(f[4], csvPath, row, "probability");
        zoneHospitalProbs_[f[0]].push_back(prob);
        loadedCount++;
    }
    if (loadedCount == 0) throw InputError("ZONE_HOSPITAL_PROBS_PATH '" + csvPath + "' has no rows");
    for (const std::string& beat : notApplicableBeats) {
        if (!zoneHospitalProbs_.count(beat)) {
            throw InputError(csvPath + ": FireBeat '" + beat + "' has only 'Not Applicable' destinations");
        }
    }
    if (notApplicableRows > 0) {
        std::string beats = utils::joinFirst({notApplicableBeats.begin(), notApplicableBeats.end()}, ", ");
        LOG_WARN("{}: skipped {} rows with Destination 'Not Applicable' (FireBeats {}); their share goes to the "
                 "nearest hospital", csvPath, notApplicableRows, beats);
    }
    // A beat may sum to less than 1: the file leaves out rare destinations, and selectHospital sends that
    // missing share to the nearest hospital. More than 1 is an error.
    int shortBeats = 0;
    double missingWeighted = 0.0;
    double totalWeight = 0.0;
    for (const auto& [zone, probs] : zoneHospitalProbs_) {
        double sum = 0.0;
        for (const auto& p : probs) sum += p.probability;
        if (sum > 1.0 + 1e-3) {
            throw InputError(csvPath + ": probabilities for FireBeat '" + zone + "' sum to " + std::to_string(sum) +
                             ", more than 1");
        }
        if (sum < 1.0 - 1e-3) shortBeats++;
        missingWeighted += std::max(0.0, 1.0 - sum) * beatTotals[zone];
        totalWeight += beatTotals[zone];
    }
    LOG_INFO("{}: {} of {} FireBeats have probabilities summing below 1; their missing share, {:.1f}% of all "
             "transports (weighted by zone_total), goes to the nearest hospital",
             csvPath, shortBeats, zoneHospitalProbs_.size(), totalWeight > 0 ? 100.0 * missingWeighted / totalWeight : 0.0);
    zoneHospitalProbsPath_ = csvPath;
    LOG_INFO("Loaded {} zone-hospital probability mappings for {} zones from {}", loadedCount,
             zoneHospitalProbs_.size(), csvPath);
}

void HistoricalEMSServiceModel::setZoneBeatNames(std::unordered_map<int, std::string> zoneBeatNames) {
    zoneBeatNames_ = std::move(zoneBeatNames);
}

std::string HistoricalEMSServiceModel::beatNameOf(const Incident& incident) const {
    auto it = zoneBeatNames_.find(incident.zoneIndex);
    return it == zoneBeatNames_.end() ? "" : it->second;
}

size_t HistoricalEMSServiceModel::warnIncidentsWithoutHospitalRow(const std::vector<Incident>& incidents) const {
    size_t count = 0;
    size_t real = 0;  // incidents other than the terminal one, which is never reported
    std::set<std::string> beats;
    for (const Incident& incident : incidents) {
        if (incident.isTerminal) continue;
        ++real;
        std::string beat = beatNameOf(incident);
        if (zoneHospitalProbs_.count(beat)) continue;
        ++count;
        beats.insert(beat.empty() ? "(no beat)" : beat);
    }
    if (count > 0) {
        std::string listed = utils::joinFirst({beats.begin(), beats.end()}, ", ");
        LOG_WARN("{} of {} incidents are in a beat with no FireBeat row in ZONE_HOSPITAL_PROBS_PATH {} (beats: {}); "
                 "their transports go to the nearest hospital",
                 count, real, zoneHospitalProbsPath_, listed);
    }
    return count;
}

// parameter,value with exactly the four parameters below
void HistoricalEMSServiceModel::loadSceneTimeCouplingParams(const std::string& csvPath) {
    std::unordered_map<std::string, double*> targets = {
        {"baseline_sec", &couplingParams_.baseline_sec},
        {"ceiling_sec", &couplingParams_.ceiling_sec},
        {"residual_mean_sec", &couplingParams_.residual_mean_sec},
        {"residual_std_sec", &couplingParams_.residual_std_sec}};
    std::unordered_map<std::string, bool> seen;

    CsvReader reader = openStats(csvPath, "SCENE_TIME_COUPLING_PARAMS_PATH", 2);
    CsvRow row;
    while (reader.next(row)) {
        reader.requireColumns(row, 2);
        auto it = targets.find(row.fields[0]);
        if (it == targets.end()) {
            throw InputError(at(csvPath, row) + ": unknown parameter '" + row.fields[0] + "'");
        }
        if (seen[row.fields[0]]) {
            throw InputError(at(csvPath, row) + ": parameter '" + row.fields[0] + "' appears more than once");
        }
        seen[row.fields[0]] = true;
        *it->second = parseDouble(row.fields[1], csvPath, row.lineNo, "value");
    }
    for (const auto& [name, _] : targets) {
        if (!seen[name]) throw InputError(csvPath + ": missing parameter '" + name + "'");
    }
    if (!(couplingParams_.residual_std_sec > 0)) {
        throw InputError(csvPath + ": residual_std_sec must be > 0");
    }

    couplingParams_.loaded = true;
    LOG_INFO("Loaded scene time coupling params: baseline={:.0f}s, ceiling={:.0f}s, residual_mean={:.0f}s, residual_std={:.0f}s from {}",
             couplingParams_.baseline_sec, couplingParams_.ceiling_sec,
             couplingParams_.residual_mean_sec, couplingParams_.residual_std_sec, csvPath);
}

// Hospital,mean,variance,std,count
void HistoricalEMSServiceModel::loadHospitalTimeByDest(const std::string& csvPath) {
    CsvReader reader = openStats(csvPath, "HOSPITAL_TIME_BY_DEST_PATH", 5);
    CsvRow row;
    while (reader.next(row)) {
        reader.requireColumns(row, 5);
        const auto& f = row.fields;
        HospitalTimeStats stats;
        stats.mean = parseDouble(f[1], csvPath, row.lineNo, "mean");
        stats.variance = parseDouble(f[2], csvPath, row.lineNo, "variance");
        stats.std = parsePositive(f[3], csvPath, row, "std");
        stats.count = parseIntegralDouble(f[4], csvPath, row.lineNo, "count");
        if (!perHospitalTimeStats_.emplace(f[0], stats).second) {
            throw InputError(at(csvPath, row) + ": hospital '" + f[0] + "' appears more than once");
        }
    }
    if (perHospitalTimeStats_.empty()) throw InputError("HOSPITAL_TIME_BY_DEST_PATH '" + csvPath + "' has no rows");
    LOG_INFO("Loaded per-hospital turnaround stats for {} hospitals from {}", perHospitalTimeStats_.size(), csvPath);
}

// medic_count,transport_count,probability,sample_count
void HistoricalEMSServiceModel::loadMultiMedicTransportDist(const std::string& csvPath) {
    CsvReader reader = openStats(csvPath, "MULTI_MEDIC_TRANSPORT_DIST_PATH", 4);
    CsvRow row;
    std::map<int, double> sums;
    while (reader.next(row)) {
        reader.requireColumns(row, 4);
        const auto& f = row.fields;
        MultiMedicTransportProb entry;
        entry.medic_count = parseInt(f[0], csvPath, row.lineNo, "medic_count");
        entry.transport_count = parseInt(f[1], csvPath, row.lineNo, "transport_count");
        entry.probability = parseProbability(f[2], csvPath, row, "probability");
        sums[entry.medic_count] += entry.probability;
        multiMedicDist_.push_back(entry);
    }
    if (multiMedicDist_.empty()) throw InputError("MULTI_MEDIC_TRANSPORT_DIST_PATH '" + csvPath + "' has no rows");
    for (const auto& [medics, sum] : sums) {
        if (std::abs(sum - 1.0) > 1e-3) {
            throw InputError(csvPath + ": probabilities for medic_count " + std::to_string(medics) + " sum to " +
                             std::to_string(sum) + ", expected 1");
        }
    }
    LOG_INFO("Loaded {} multi-medic transport distribution entries from {}", multiMedicDist_.size(), csvPath);
}

void HistoricalEMSServiceModel::buildHospitalNameMapping(const State& state) {
    hospitalNameToIndex_.clear();
    const auto& hospitals = state.getHospitals();
    for (size_t i = 0; i < hospitals.size(); ++i) {
        hospitalNameToIndex_[hospitals[i].getName()] = static_cast<int>(i);
    }
    LOG_DEBUG("Built hospital name mapping for {} hospitals", hospitalNameToIndex_.size());
}

int HistoricalEMSServiceModel::selectHospital(const Incident& incident, const State& state,
                                     TravelTimeModel& travelTimeModel) {
    if (!state.hasHospitals()) {
        LOG_WARN("No hospitals available for selection");
        return -1;
    }

    // Build name mapping if not done
    if (hospitalNameToIndex_.empty()) {
        buildHospitalNameMapping(state);
    }

    // The FireBeat key is the beat's name ("1", "10A"), not its numeric ZONE_ID
    std::string zoneKey = beatNameOf(incident);

    // Check if we have zone-specific hospital probabilities
    auto zoneIt = zoneHospitalProbs_.find(zoneKey);
    if (zoneIt != zoneHospitalProbs_.end() && !zoneIt->second.empty()) {
        // Use weighted random selection based on historical probabilities
        double randomVal = uniformDist_(rng_);
        double cumProb = 0.0;

        for (const auto& prob : zoneIt->second) {
            cumProb += prob.probability;
            if (randomVal < cumProb) {
                // Found the hospital - look up its index
                auto nameIt = hospitalNameToIndex_.find(prob.hospitalName);
                if (nameIt != hospitalNameToIndex_.end()) {
                    LOG_DEBUG("Selected hospital {} for zone {} (historical prob: {:.2f})",
                              prob.hospitalName, zoneKey, prob.probability);
                    return nameIt->second;
                }
            }
        }
    }

    // Fallback, for a beat with no row or a draw in its missing share: the nearest hospital by travel time
    LOG_DEBUG("Using OSRM travel time to find nearest hospital for zone {}", zoneKey);

    const auto& hospitals = state.getHospitals();
    int nearestIndex = -1;
    double minTravelTime = std::numeric_limits<double>::max();

    for (size_t i = 0; i < hospitals.size(); ++i) {
        auto [travelTime, route] = travelTimeModel.getTravelTimeAndRoute(
            incident.getLocation(), hospitals[i].getLocation()
        );
        if (travelTime < minTravelTime) {
            minTravelTime = travelTime;
            nearestIndex = static_cast<int>(i);
        }
    }

    if (nearestIndex >= 0) {
        LOG_DEBUG("Selected nearest hospital {} (travel time: {:.0f}s)",
                  hospitals[nearestIndex].getName(), minTravelTime);
    } else {
        // Ultimate fallback: first hospital
        nearestIndex = 0;
        LOG_WARN("Could not determine nearest hospital, using first hospital");
    }

    return nearestIndex;
}
