#include "services/queries.h"
#include <curl/curl.h>
#include <cstdlib>
#include "utils/logger.h"
#include "services/chunks.h"
using json = nlohmann::json;


// TODO: Update this so it picks the centroid of the bounds you are using.
std::string checkOSRM(const std::string& base_url) {
    std::string readBuffer;
    std::string query_url = base_url + "/route/v1/driving/-86.7844,36.1659;-86.8005,36.1447";
    LOG_DEBUG("Checking OSRM with URL: {}", query_url);

    CURL* curl = curl_easy_init();
    if (!curl) {
        return "curl_easy_init failed";
    }
    curl_easy_setopt(curl, CURLOPT_URL, query_url.c_str());
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &readBuffer);
    curl_easy_setopt(curl, CURLOPT_CAINFO, "/etc/ssl/certs/dash-selfsigned.crt");
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_easy_cleanup(curl);

    std::string cause;
    if (res != CURLE_OK) {
        cause = std::string("curl: ") + curl_easy_strerror(res);
    } else if (http_code != 200) {
        cause = "HTTP " + std::to_string(http_code) + " body=" + readBuffer.substr(0, 200);
    } else {
        json response = json::parse(readBuffer, nullptr, false);
        if (response.is_discarded() || !response.is_object()) {
            cause = "response is not JSON: " + readBuffer.substr(0, 200);
        } else if (!response.contains("code") || response["code"] != "Ok") {
            cause = "code=" + (response.contains("code") ? response["code"].dump() : std::string("<missing>")) +
                    (response.contains("message") ? " message=" + response["message"].dump() : std::string());
        }
    }
    if (!cause.empty()) {
        LOG_DEBUG("OSRM check failed: {}", cause);
    }
    return cause;
}
