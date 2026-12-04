#ifndef QUERIES_H
#define QUERIES_H

#include <string>
#include <nlohmann/json.hpp>

// Asks OSRM for a route between two fixed points in the service area. Returns "" when OSRM answers with
// code "Ok", otherwise the cause (curl error, HTTP status, bad JSON or the OSRM code).
std::string checkOSRM(const std::string& base_url);

#endif // QUERIES_H
