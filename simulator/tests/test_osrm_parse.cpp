#include <gtest/gtest.h>

#include <limits>
#include <string>

#include "services/chunks.h"
#include "utils/error.h"

namespace {

const std::string kUrl = "http://osrm:5000/table/v1/driving/x";

std::string errorOf(const json& response, size_t nSources = 2, size_t nDest = 2) {
    try {
        parseTableResponse(response, "durations", nSources, nDest, 0, kUrl);
    } catch (const OSRMError& e) {
        return e.what();
    }
    return "";
}

}  // namespace

TEST(OsrmParseTest, GoodTableParses) {
    json r = {{"code", "Ok"}, {"durations", {{0.0, 12.5}, {7.0, 0.0}}}};
    auto m = parseTableResponse(r, "durations", 2, 2, 0, kUrl);
    EXPECT_DOUBLE_EQ(m[0][1], 12.5);
    EXPECT_DOUBLE_EQ(m[1][0], 7.0);
}

TEST(OsrmParseTest, CodeNotOkIsNamed) {
    json r = {{"code", "InvalidQuery"}, {"message", "bad coords"}};
    EXPECT_EQ(errorOf(r), "code=\"InvalidQuery\" message=\"bad coords\" url=" + kUrl);
}

TEST(OsrmParseTest, MissingCodeIsNamed) {
    json r = {{"durations", {{0.0, 1.0}, {1.0, 0.0}}}};
    EXPECT_EQ(errorOf(r), "code=<missing> message= url=" + kUrl);
}

TEST(OsrmParseTest, ShortRowsAreNamed) {
    json r = {{"code", "Ok"}, {"durations", {{0.0, 1.0}}}};
    EXPECT_EQ(errorOf(r), "OSRM table 'durations' has 1 rows, expected 2 url=" + kUrl);
}

TEST(OsrmParseTest, ShortColumnsAreNamed) {
    json r = {{"code", "Ok"}, {"durations", {{0.0, 1.0}, {1.0}}}};
    EXPECT_EQ(errorOf(r), "OSRM table 'durations' row 1 has 1 columns, expected 2 url=" + kUrl);
}

TEST(OsrmParseTest, NegativeDurationIsNamed) {
    json r = {{"code", "Ok"}, {"durations", {{0.0, -3.0}, {1.0, 0.0}}}};
    EXPECT_NE(errorOf(r).find("value -3.0 from source 0 to destination 1 is not a finite number >= 0 url=" + kUrl),
              std::string::npos)
        << errorOf(r);
}

TEST(OsrmParseTest, NonNumericDurationIsNamed) {
    json r = {{"code", "Ok"}, {"durations", {{0.0, "NaN"}, {1.0, 0.0}}}};
    EXPECT_NE(errorOf(r).find("from source 0 to destination 1 is not a finite number >= 0 url=" + kUrl),
              std::string::npos)
        << errorOf(r);
}

TEST(OsrmParseTest, UnreachableNamesTheFullDestinationIndex) {
    json r = {{"code", "Ok"}, {"durations", {{0.0, nullptr}}}};
    try {
        parseTableResponse(r, "durations", 1, 2, 100, kUrl);
        FAIL() << "expected OSRMError";
    } catch (const OSRMError& e) {
        EXPECT_EQ(std::string(e.what()), "Unreachable route from source 0 to destination 101 url=" + kUrl);
    }
}
