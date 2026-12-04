#include "objects/geometry.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include "utils/error.h"
#include "utils/logger.h"
#include <fstream>
#include <nlohmann/json.hpp>
using json = nlohmann::json;

double crossProduct(const Location& p1, const Location& p2, const Location& p3)
{
    return (p2.lat - p1.lat) * (p3.lon - p1.lon)
           - (p2.lon - p1.lon) * (p3.lat - p1.lat);
}

bool isPointOnSegment(const Location& p, const Location& p1, const Location& p2)
{
    return crossProduct(p1, p2, p) == 0
           && p.lat >= std::min(p1.lat, p2.lat)
           && p.lat <= std::max(p1.lat, p2.lat)
           && p.lon >= std::min(p1.lon, p2.lon)
           && p.lon <= std::max(p1.lon, p2.lon);
}

int windingNumber(const std::vector<Location>& polygon, const Location& point)
{
    int n = polygon.size();
    int windingNumber = 0;
    for (int i = 0; i < n; i++) {
        Location p1 = polygon[i];
        Location p2 = polygon[(i + 1) % n];
        if (isPointOnSegment(point, p1, p2)) {
            return 0;
        }
        if (p1.lon <= point.lon) {
            if (p2.lon > point.lon && crossProduct(p1, p2, point) > 0) {
                windingNumber++;
            }
        } else {
            if (p2.lon <= point.lon && crossProduct(p1, p2, point) < 0) {
                windingNumber--;
            }
        }
    }
    return windingNumber;
}

bool isPointInPolygon(const std::vector<Location>& polygon, const Location& point)
{
    return windingNumber(polygon, point) != 0;
}

// Reads a GeoJSON file, or throws InputError naming the path.
static json readGeoJSON(const std::string& filename)
{
    std::ifstream input(filename);
    if (!input.is_open()) {
        throw InputError("Cannot open GeoJSON '" + filename + "'");
    }
    json geojson = json::parse(input, nullptr, false);
    if (geojson.is_discarded()) {
        throw InputError(filename + ": not valid JSON");
    }
    if (!geojson.is_object() || geojson.value("type", "") != "FeatureCollection"
        || !geojson.contains("features") || !geojson["features"].is_array()) {
        throw InputError(filename + ": expected a GeoJSON FeatureCollection");
    }
    return geojson;
}

// Coordinates of one ring, as [lon, lat] pairs.
static std::vector<Point> readRing(const json& ring, const std::string& where)
{
    if (!ring.is_array()) {
        throw InputError(where + ": ring is not an array");
    }
    std::vector<Point> points;
    for (const auto& coord : ring) {
        if (!coord.is_array() || coord.size() < 2 || !coord[0].is_number() || !coord[1].is_number()) {
            throw InputError(where + ": coordinate " + coord.dump() + " is not [lon, lat]");
        }
        points.emplace_back(coord[0].get<double>(), coord[1].get<double>());
    }
    if (points.size() < 4) {
        throw InputError(where + ": ring has " + std::to_string(points.size())
                         + " points, a closed polygon needs at least 4");
    }
    return points;
}

std::vector<Location> loadPolygonFromGeoJSON(const std::string& filename)
{
    json geojson = readGeoJSON(filename);
    const std::string where = filename + ": feature 0";
    if (geojson["features"].empty()) {
        throw InputError(filename + ": has no features");
    }
    const json& geometry = geojson["features"][0].value("geometry", json());
    if (!geometry.is_object() || geometry.value("type", "") != "Polygon"
        || !geometry.contains("coordinates") || !geometry["coordinates"].is_array()
        || geometry["coordinates"].empty()) {
        throw InputError(where + ": geometry is not a Polygon");
    }
    std::vector<Location> polygon;
    for (const Point& point : readRing(geometry["coordinates"][0], where)) {
        polygon.emplace_back(point.get<1>(), point.get<0>());
    }
    return polygon;
}

std::vector<std::optional<size_t>> getPointToPolygonIndices(
    const std::vector<Point>& points,
    const std::vector<Polygon>& polygons
) {
    // Build R-tree from bounding boxes
    std::vector<RTreeEntry> index_data;
    for (size_t i = 0; i < polygons.size(); ++i) {
        bg::model::box<Point> box;
        bg::envelope(polygons[i], box);
        index_data.emplace_back(box, i);
    }

    bgi::rtree<RTreeEntry, bgi::quadratic<16>> rtree(index_data.begin(), index_data.end());

    std::vector<std::optional<size_t>> result;
    result.reserve(points.size());

    for (const auto& pt : points) {
        std::vector<RTreeEntry> candidates;
        rtree.query(bgi::intersects(pt), std::back_inserter(candidates));  // changed here

        std::optional<size_t> containing_polygon = std::nullopt;

        for (const auto& [box, idx] : candidates) {
            if (bg::covered_by(pt, polygons[idx])) {  // or use covered_by if you want boundary inclusive
                containing_polygon = idx;
                break;
            }
        }

        result.push_back(containing_polygon);
    }
    return result;
}

// A ZONE_ID may appear on several features: a beat drawn as several polygons keeps one id.
std::vector<std::pair<int, Polygon>> loadServiceZonesFromGeojson(const std::string& filename) {
    json j = readGeoJSON(filename);

    std::vector<std::pair<int, Polygon>> polygons;
    std::vector<int> invalidZones;
    const json& features = j["features"];
    for (size_t i = 0; i < features.size(); ++i) {
        const std::string where = filename + ": feature " + std::to_string(i);
        const json& feature = features[i];
        const json& geometry = feature.value("geometry", json());
        if (!geometry.is_object() || geometry.value("type", "") != "Polygon"
            || !geometry.contains("coordinates") || !geometry["coordinates"].is_array()
            || geometry["coordinates"].empty()) {
            throw InputError(where + ": geometry is not a Polygon (service zones must be Polygons)");
        }
        const json& properties = feature.value("properties", json());
        if (!properties.is_object() || !properties.contains("ZONE_ID")) {
            throw InputError(where + ": missing property ZONE_ID");
        }
        if (!properties["ZONE_ID"].is_number_integer() || properties["ZONE_ID"].get<int>() < 0) {
            throw InputError(where + ": ZONE_ID " + properties["ZONE_ID"].dump() + " is not an integer >= 0");
        }
        int zoneId = properties["ZONE_ID"].get<int>();

        Polygon poly;
        const json& rings = geometry["coordinates"];
        bg::append(poly.outer(), readRing(rings[0], where));
        for (size_t r = 1; r < rings.size(); ++r) {
            poly.inners().emplace_back();
            bg::append(poly.inners().back(), readRing(rings[r], where));
        }
        bg::correct(poly);
        // The shipped beats file has self-intersecting parts. They are kept as before and reported.
        std::string reason;
        if (!bg::is_valid(poly, reason)) {
            invalidZones.push_back(zoneId);
            LOG_DEBUG("{} (ZONE_ID {}): invalid polygon kept: {}", where, zoneId, reason);
        }
        polygons.push_back({zoneId, poly});
    }
    if (!invalidZones.empty()) {
        std::string ids;
        for (int id : invalidZones) ids += (ids.empty() ? "" : ",") + std::to_string(id);
        LOG_WARN("{}: {} of {} service-zone polygons are invalid and were kept (ZONE_IDs {}); "
                 "point-in-zone results near their self-intersections may be wrong",
                 filename, invalidZones.size(), polygons.size(), ids);
    }
    LOG_DEBUG("Loaded {} service-zone polygons from {}", polygons.size(), filename);
    return polygons;
}

std::unordered_map<int, std::string> loadZoneBeatNames(const std::string& filename) {
    json j = readGeoJSON(filename);
    std::unordered_map<int, std::string> names;
    const json& features = j["features"];
    for (size_t i = 0; i < features.size(); ++i) {
        const std::string where = filename + ": feature " + std::to_string(i);
        const json& properties = features[i].value("properties", json());
        if (!properties.is_object() || !properties.contains("ZONE_ID") || !properties["ZONE_ID"].is_number_integer()) {
            throw InputError(where + ": missing integer property ZONE_ID");
        }
        if (!properties.contains("NAME") || !properties["NAME"].is_string() ||
            properties["NAME"].get<std::string>().empty()) {
            throw InputError(where + ": missing beat name property NAME");
        }
        int zoneId = properties["ZONE_ID"].get<int>();
        std::string name = properties["NAME"].get<std::string>();
        size_t digit = name.find_first_not_of('0');
        name = digit == std::string::npos ? "0" : name.substr(digit);
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::toupper(c); });
        auto [it, inserted] = names.emplace(zoneId, name);
        if (!inserted && it->second != name) {
            throw InputError(where + ": ZONE_ID " + std::to_string(zoneId) + " has NAME " +
                             properties["NAME"].dump() + ", an earlier feature named it '" + it->second + "'");
        }
    }
    return names;
}
