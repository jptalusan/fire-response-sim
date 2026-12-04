#ifndef GEOMETRY_H
#define GEOMETRY_H

#include <vector>
#include <string>
#include <optional>
#include <unordered_map>
#include <boost/geometry.hpp>
#include <boost/geometry/index/rtree.hpp>
#include <nlohmann/json.hpp>
#include "objects/common.h"
#include "utils/util.h"

double crossProduct(const Location& p1, const Location& p2, const Location& p3);
bool isPointOnSegment(const Location& p, const Location& p1, const Location& p2);
int windingNumber(const std::vector<Location>& polygon, const Location& point);
bool isPointInPolygon(const std::vector<Location>& polygon, const Location& point);
std::vector<Location> loadPolygonFromGeoJSON(const std::string& filename);
std::vector<std::optional<size_t>> getPointToPolygonIndices(
    const std::vector<Point>& points,
    const std::vector<Polygon>& polygons
);
std::vector<std::pair<int, Polygon>> loadServiceZonesFromGeojson(const std::string& filename);
// Beat name of each ZONE_ID from the NAME property, leading zeros stripped and upper-cased ("01" -> "1",
// "40Ap" -> "40AP"), as hospital_zone_probs.csv writes FireBeat.
std::unordered_map<int, std::string> loadZoneBeatNames(const std::string& filename);
#endif // GEOMETRY_H