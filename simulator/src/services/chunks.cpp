#include <services/chunks.h>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <cstdint>
#include <fmt/format.h>
#include "config/EnvLoader.h"
#include "utils/error.h"
#include "utils/logger.h"

// libcurl write callback
size_t WriteCallback(void* contents, size_t size, size_t nmemb, std::string* output) {
    size_t totalSize = size * nmemb;
    output->append((char*)contents, totalSize);
    return totalSize;
}

// GETs an OSRM URL and returns the body of a 200 response; anything else is an OSRMError naming the url.
std::string fetch_osrm_response(const std::string& full_url) {
    CURL* curl = curl_easy_init();
    if (!curl) {
        throw OSRMError("curl_easy_init failed url=" + full_url);
    }
    std::string response;
    curl_easy_setopt(curl, CURLOPT_URL, full_url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_CAINFO, "/etc/ssl/certs/dash-selfsigned.crt");
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_easy_cleanup(curl);
    if (res != CURLE_OK) {
        throw OSRMError(std::string(curl_easy_strerror(res)) + " url=" + full_url);
    }
    if (http_code != 200) {
        throw OSRMError("OSRM HTTP " + std::to_string(http_code) + " url=" + full_url +
                        " body=" + response.substr(0, 200));
    }
    return response;
}

// Parses an OSRM body as JSON, or throws an OSRMError naming the url.
static json parseOsrmJson(const std::string& response, const std::string& url) {
    json parsed = json::parse(response, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object()) {
        throw OSRMError("OSRM response is not a JSON object url=" + url + " body=" + response.substr(0, 200));
    }
    if (!parsed.contains("code") || parsed["code"] != "Ok") {
        throw OSRMError("code=" + (parsed.contains("code") ? parsed["code"].dump() : std::string("<missing>")) +
                        " message=" + (parsed.contains("message") ? parsed["message"].dump() : std::string("")) +
                        " url=" + url);
    }
    return parsed;
}

std::vector<std::vector<double>> parseTableResponse(const json& response, const std::string& field,
                                                    size_t nSources, size_t nDest, size_t destOffset,
                                                    const std::string& url) {
    if (!response.is_object() || !response.contains("code") || response["code"] != "Ok") {
        throw OSRMError("code=" + (response.is_object() && response.contains("code") ? response["code"].dump()
                                                                                     : std::string("<missing>")) +
                        " message=" + (response.is_object() && response.contains("message")
                                           ? response["message"].dump() : std::string("")) +
                        " url=" + url);
    }
    if (!response.contains(field) || !response[field].is_array() || response[field].size() != nSources) {
        throw OSRMError("OSRM table '" + field + "' has " +
                        (response.contains(field) && response[field].is_array()
                             ? std::to_string(response[field].size()) : std::string("no")) +
                        " rows, expected " + std::to_string(nSources) + " url=" + url);
    }
    std::vector<std::vector<double>> matrix(nSources, std::vector<double>(nDest));
    for (size_t row = 0; row < nSources; ++row) {
        const json& cells = response[field][row];
        if (!cells.is_array() || cells.size() != nDest) {
            throw OSRMError("OSRM table '" + field + "' row " + std::to_string(row) + " has " +
                            (cells.is_array() ? std::to_string(cells.size()) : std::string("no")) +
                            " columns, expected " + std::to_string(nDest) + " url=" + url);
        }
        for (size_t col = 0; col < nDest; ++col) {
            const json& cell = cells[col];
            if (cell.is_null()) {
                throw OSRMError(fmt::format("Unreachable route from source {} to destination {} url={}",
                                            row, destOffset + col, url));
            }
            if (!cell.is_number() || !std::isfinite(cell.get<double>()) || cell.get<double>() < 0) {
                throw OSRMError(fmt::format("OSRM table '{}' value {} from source {} to destination {} is not a "
                                            "finite number >= 0 url={}",
                                            field, cell.dump(), row, destOffset + col, url));
            }
            matrix[row][col] = cell.get<double>();
        }
    }
    return matrix;
}

// Generate OSRM route query for a single source-destination pair
std::pair<float, std::vector<Location>> generate_route(
    const Location& source,
    const Location& destination
) {
    const std::string base_url = EnvLoader::getInstance()->get("BASE_OSRM_URL");

    // Build coordinates string: source;destination
    std::string coords = locationToString(source) + ";" + locationToString(destination);
    
    // Build URL for route service
    std::string full_url = base_url + "/route/v1/driving/" + coords + 
        "?overview=full&geometries=geojson&steps=false";
    // Fetch and parse JSON
    json json_resp = parseOsrmJson(fetch_osrm_response(full_url), full_url);
    if (!json_resp.contains("routes") || !json_resp["routes"].is_array() || json_resp["routes"].empty()) {
        throw OSRMError("OSRM route response has no routes url=" + full_url);
    }
    const json& route = json_resp["routes"][0];
    if (!route.contains("duration") || !route["duration"].is_number()) {
        throw OSRMError("OSRM route has no numeric duration url=" + full_url);
    }
    if (!route.contains("geometry") || !route["geometry"].is_object() || !route["geometry"].contains("coordinates") ||
        !route["geometry"]["coordinates"].is_array()) {
        throw OSRMError("OSRM route geometry.coordinates is not an array url=" + full_url);
    }

    // Duration in seconds.
    float duration = route["duration"].get<float>();

    // GeoJSON coordinates are [longitude, latitude].
    std::vector<Location> coordinates;
    const json& geometry = route["geometry"]["coordinates"];
    coordinates.reserve(geometry.size());
    for (const auto& coord : geometry) {
        if (!coord.is_array() || coord.size() < 2 || !coord[0].is_number() || !coord[1].is_number()) {
            throw OSRMError("OSRM route coordinate " + coord.dump() + " is not [lon, lat] url=" + full_url);
        }
        coordinates.push_back(Location{coord[1].get<double>(), coord[0].get<double>()});
    }

    return {duration, coordinates};
}

// Generate OSRM table queries: all sources with destination chunks
std::vector<std::vector<double>> generate_duration_traveltime_matrix(
    const std::vector<Location>& sources,
    const std::vector<Location>& destinations,
    size_t chunk_size
) {
    const std::string base_url = EnvLoader::getInstance()->get("BASE_OSRM_URL");
    size_t num_sources = sources.size();
    size_t num_destinations = destinations.size();

    // Initialize final durations matrix [sources][destinations]
    std::vector<std::vector<double>> full_duration_matrix(num_sources, std::vector<double>(num_destinations, -1.0));

    // Precompute source strings
    std::vector<std::string> source_strs;
    for (const auto& s : sources) source_strs.push_back(locationToString(s));

    for (size_t i = 0; i < destinations.size(); i += chunk_size) {
        std::vector<std::string> all_coords = source_strs;
        std::vector<std::string> chunk_strs;
        std::vector<size_t> dest_indices;

        // Build destination chunk
        for (size_t j = i; j < std::min(i + chunk_size, destinations.size()); ++j) {
            chunk_strs.push_back(locationToString(destinations[j]));
            all_coords.push_back(chunk_strs.back());
            dest_indices.push_back(sources.size() + (j - i));
        }

        // Build coordinates string
        std::ostringstream coords_param;
        for (size_t k = 0; k < all_coords.size(); ++k) {
            coords_param << all_coords[k];
            if (k < all_coords.size() - 1)
                coords_param << ";";
        }

        // Sources: 0..num_sources-1
        std::ostringstream sources_param;
        for (size_t s = 0; s < num_sources; ++s)
            sources_param << s << (s < num_sources - 1 ? ";" : "");

        // Destinations: indices after sources
        std::ostringstream destinations_param;
        for (size_t d = 0; d < dest_indices.size(); ++d)
            destinations_param << dest_indices[d] << (d < dest_indices.size() - 1 ? ";" : "");

        // Build URL
        std::string full_url = base_url + "/table/v1/driving/" + coords_param.str() +
            "?sources=" + sources_param.str() +
            "&destinations=" + destinations_param.str() +
            "&annotations=duration";

        json json_resp = parseOsrmJson(fetch_osrm_response(full_url), full_url);
        auto durations = parseTableResponse(json_resp, "durations", num_sources, dest_indices.size(), i, full_url);
        for (size_t row = 0; row < num_sources; ++row) {
            for (size_t col = 0; col < dest_indices.size(); ++col) {
                full_duration_matrix[row][i + col] = durations[row][col];
            }
        }

        LOG_DEBUG("Processed chunk from {} to {}",
                 i, std::min(i + chunk_size, destinations.size()) - 1);
    }
    return full_duration_matrix;
}


// Generate OSRM table queries: all sources with destination chunks
std::pair<std::vector<std::vector<double>>, std::vector<std::vector<double>>> generate_osrm_table_chunks(
    const std::vector<Location>& sources,
    const std::vector<Location>& destinations,
    size_t chunk_size
) {
    const std::string base_url = EnvLoader::getInstance()->get("BASE_OSRM_URL");
    size_t num_sources = sources.size();
    size_t num_destinations = destinations.size();

    // Initialize final durations matrix [sources][destinations]
    std::vector<std::vector<double>> full_distance_matrix(num_sources, std::vector<double>(num_destinations, -1.0));
    std::vector<std::vector<double>> full_duration_matrix(num_sources, std::vector<double>(num_destinations, -1.0));

    // Precompute source strings
    std::vector<std::string> source_strs;
    for (const auto& s : sources) source_strs.push_back(locationToString(s));

    for (size_t i = 0; i < destinations.size(); i += chunk_size) {
        std::vector<std::string> all_coords = source_strs;
        std::vector<std::string> chunk_strs;
        std::vector<size_t> dest_indices;

        // Build destination chunk
        for (size_t j = i; j < std::min(i + chunk_size, destinations.size()); ++j) {
            chunk_strs.push_back(locationToString(destinations[j]));
            all_coords.push_back(chunk_strs.back());
            dest_indices.push_back(sources.size() + (j - i));
        }

        // Build coordinates string
        std::ostringstream coords_param;
        for (size_t k = 0; k < all_coords.size(); ++k) {
            coords_param << all_coords[k];
            if (k < all_coords.size() - 1)
                coords_param << ";";
        }

        // Sources: 0..num_sources-1
        std::ostringstream sources_param;
        for (size_t s = 0; s < num_sources; ++s)
            sources_param << s << (s < num_sources - 1 ? ";" : "");

        // Destinations: indices after sources
        std::ostringstream destinations_param;
        for (size_t d = 0; d < dest_indices.size(); ++d)
            destinations_param << dest_indices[d] << (d < dest_indices.size() - 1 ? ";" : "");

        // Build URL
        std::string full_url = base_url + "/table/v1/driving/" + coords_param.str() +
            "?sources=" + sources_param.str() +
            "&destinations=" + destinations_param.str() +
            "&annotations=duration,distance";

        json json_resp = parseOsrmJson(fetch_osrm_response(full_url), full_url);
        auto durations = parseTableResponse(json_resp, "durations", num_sources, dest_indices.size(), i, full_url);
        auto distances = parseTableResponse(json_resp, "distances", num_sources, dest_indices.size(), i, full_url);
        for (size_t row = 0; row < num_sources; ++row) {
            for (size_t col = 0; col < dest_indices.size(); ++col) {
                full_duration_matrix[row][i + col] = durations[row][col];
                full_distance_matrix[row][i + col] = distances[row][col];
            }
        }

        LOG_DEBUG("Processed chunk from {} to {}",
                 i, std::min(i + chunk_size, destinations.size()) - 1);
    }
    return {full_distance_matrix, full_duration_matrix};
}

void print_matrix(const std::vector<std::vector<double>>& matrix,
                  size_t max_rows,
                  size_t max_cols,
                  int precision) {
    size_t rows = matrix.size();
    size_t cols = matrix.empty() ? 0 : matrix[0].size();

    size_t display_rows = std::min(rows, max_rows);
    size_t display_cols = std::min(cols, max_cols);

    std::cout << std::fixed << std::setprecision(precision);

    // Header
    std::cout << "      ";
    for (size_t j = 0; j < display_cols; ++j)
        std::cout << "Dst" << std::setw(3) << j << " ";
    if (display_cols < cols)
        std::cout << "...";
    std::cout << "\n";

    // Rows
    for (size_t i = 0; i < display_rows; ++i) {
        std::cout << "Src" << std::setw(3) << i << " ";
        for (size_t j = 0; j < display_cols; ++j) {
            std::cout << std::setw(6) << matrix[i][j] << " ";
        }
        if (display_cols < cols)
            std::cout << "...";
        std::cout << "\n";
    }

    if (display_rows < rows)
        std::cout << "...\n";
}

void write_matrix_to_csv(const std::vector<std::vector<double>>& matrix,
                         const std::string& filename,
                         int precision,
                         bool add_headers) {
    std::ofstream file(filename);
    if (!file.is_open()) {
        throw std::runtime_error("cannot write matrix CSV '" + filename + "'");
    }

    file << std::fixed << std::setprecision(precision);

    size_t rows = matrix.size();
    size_t cols = rows > 0 ? matrix[0].size() : 0;

    // Column headers
    if (add_headers) {
        file << " ";
        for (size_t j = 0; j < cols; ++j) {
            file << ",Dst" << j;
        }
        file << "\n";
    }

    for (size_t i = 0; i < rows; ++i) {
        if (add_headers)
            file << "Src" << i;

        for (size_t j = 0; j < cols; ++j) {
            file  << matrix[i][j];
            if (j < cols - 1)
                file << ",";
        }
        file << "\n";
    }

    file.close();
    if (!file) {
        throw std::runtime_error("failed writing matrix CSV '" + filename + "'");
    }
    LOG_DEBUG("Matrix written to {}", filename);
}

/*
* @brief Saves a matrix to a binary file in flat format.
* The first two integers written to the file represent the width and height of the matrix.
* The matrix is stored as a flat array of doubles.
* @param matrix The matrix to save.
* @param filename The path to the binary file.
*/
void save_matrix_binary(const std::vector<std::vector<double>>& matrix,
                        const std::string& filename) {
    std::ofstream out(filename, std::ios::binary);
    if (!out) {
        throw std::runtime_error("cannot write matrix file '" + filename + "'");
    }

    int height = static_cast<int>(matrix.size());
    int width = height > 0 ? static_cast<int>(matrix[0].size()) : 0;

    out.write(reinterpret_cast<const char*>(&width), sizeof(int));
    out.write(reinterpret_cast<const char*>(&height), sizeof(int));

    for (const auto& row : matrix) {
        out.write(reinterpret_cast<const char*>(row.data()), sizeof(double) * width);
    }

    out.close();
    if (!out) {
        throw std::runtime_error("failed writing matrix file '" + filename + "'");
    }
}

/*
* @brief Loads a matrix from a binary file in flat format.
* The first two integers in the file represent the width and height of the matrix.
* The matrix is stored as a flat array of doubles.
* @param filename The path to the binary file.
* @param height Output parameter for the number of rows in the matrix.
* @param width Output parameter for the number of columns in the matrix.
* @return A pointer to the loaded matrix, or nullptr on failure.
* @note Accessing the matrix elements can be done using matrix[row * width + col].
* @note ie., matrix[i * width + j] gives you source i → destination j.
*/
double* load_matrix_binary_flat(const std::string& filename, int& height, int& width) {
    std::ifstream in(filename, std::ios::binary);
    if (!in) {
        std::cerr << "Failed to open file for reading: " << filename << "\n";
        return nullptr;
    }

    in.read(reinterpret_cast<char*>(&width), sizeof(int));
    in.read(reinterpret_cast<char*>(&height), sizeof(int));

    double* matrix = new double[width * height];
    in.read(reinterpret_cast<char*>(matrix), sizeof(double) * width * height);

    in.close();
    return matrix;
}

struct OverpassElement {
    Location location;
    bool building;
    std::string buildingType;
    std::string name;
    int64_t id;
    std::string elementType;
    std::string tourism;
    int building_levels;
};

std::vector<OverpassElement> parseOverpassResponse(const std::string& response) {
    std::vector<OverpassElement> elements;
    
    try {
        auto json_response = json::parse(response);
        
        if (!json_response.contains("elements")) {
            std::cout << "No elements found in response" << std::endl;
            return elements;
        }
        
        std::cout << "Found " << json_response["elements"].size() << " elements" << std::endl;
        
        for (const auto& element : json_response["elements"]) {
            OverpassElement overpass_element;
            
            // Get basic element info
            overpass_element.id = element.value("id", 0);
            overpass_element.elementType = element.value("type", "unknown");
            
            // Get coordinates
            if (element.contains("center")) {
                // For ways and relations with center output
                overpass_element.location.lat = element["center"]["lat"];
                overpass_element.location.lon = element["center"]["lon"];
            } else if (element.contains("lat") && element.contains("lon")) {
                // For nodes
                overpass_element.location.lat = element["lat"];
                overpass_element.location.lon = element["lon"];
            } else {
                std::cout << "Skipping element " << overpass_element.id 
                          << " - no coordinates found" << std::endl;
                continue;
            }
            
            // Initialize building info
            overpass_element.building = false;
            overpass_element.buildingType = "none";
            overpass_element.name = "";
            overpass_element.tourism = "none";

            // Parse tags
            if (element.contains("tags")) {
                const auto& tags = element["tags"];
                
                // Check for building tag
                if (tags.contains("building")) {
                    overpass_element.building = true;
                    overpass_element.buildingType = tags["building"].get<std::string>();
                }
                
                // Get name if available
                if (tags.contains("name")) {
                    overpass_element.name = tags["name"].get<std::string>();
                }

                // Check for tourism tag
                if (tags.contains("tourism")) {
                    overpass_element.tourism = tags["tourism"].get<std::string>();
                }

                // Check for building:levels tag
                if (tags.contains("building:levels")) {
                    try {
                        overpass_element.building_levels = std::stoi(tags["building:levels"].get<std::string>());
                    } catch (const std::invalid_argument&) {
                        overpass_element.building_levels = 1; // Default if parsing fails
                    }
                } else {
                    overpass_element.building_levels = 1; // Default if not present
                }
            }
            
            elements.push_back(overpass_element);
            
            // Log the parsed element
            std::cout << "Element " << overpass_element.id 
                      << " (" << overpass_element.elementType << "): "
                      << overpass_element.name << " | "
                      << "lat=" << std::fixed << std::setprecision(6) << overpass_element.location.lat
                      << ", lon=" << overpass_element.location.lon
                      << ", building=" << overpass_element.buildingType
                      << ", levels=" << overpass_element.building_levels
                      << ", tourism=" << overpass_element.tourism << std::endl;
        }
        
    } catch (const json::exception& e) {
        std::cerr << "JSON parsing error: " << e.what() << std::endl;
    }
    
    return elements;
}

std::string queryOverpassAPI(Location center, double radius) {
    CURL* curl;
    CURLcode res;
    std::string readBuffer;

    // The Overpass API endpoint
    std::string url = "https://overpass.private.coffee/api/interpreter/";

    // Define latitude and longitude parameters
    double lat = center.lat;
    double lon = center.lon;

    // Use std::ostringstream to build the query
    std::ostringstream queryStream;

    queryStream << "[out:json];";
    queryStream << "(";
    queryStream << "way(around:" << radius << ", " << lat << "," << lon << ")[\"building\"];";
    queryStream << "node(around:" << radius << ", " << lat << "," << lon << ")[\"building\"];";
    queryStream << "relation(around:" << radius << ", " << lat << "," << lon << ")[\"building\"];";
    queryStream << ");";
    queryStream << "out center;";

    // Get the constructed query as a string
    std::string query = queryStream.str();
    std::cout << "Overpass API Query: " << query << std::endl;

    // Initialize CURL
    curl = curl_easy_init();
    if(curl) {
        // Set options for the request
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, query.c_str());
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCallback);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &readBuffer);
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, NULL); // Optional: Set HTTP headers if needed
        curl_easy_setopt(curl, CURLOPT_CAINFO, "/etc/ssl/certs/dash-selfsigned.crt");
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
        // Perform the request
        res = curl_easy_perform(curl);

        // Check for errors
        if(res != CURLE_OK) {
            std::cerr << "curl_easy_perform() failed: " << curl_easy_strerror(res) << std::endl;
        }

        // Clean up
        curl_easy_cleanup(curl);
    } else {
        std::cerr << "Failed to initialize CURL" << std::endl;
    }

    parseOverpassResponse(readBuffer);
    return readBuffer;
}