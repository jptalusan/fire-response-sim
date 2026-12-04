#include <gtest/gtest.h>

#include <ctime>

#include "utils/helpers.h"
#include "utils/util.h"

namespace {
std::time_t utc(int year, int month, int day, int hour) {
    std::tm tm = {};
    tm.tm_year = year - 1900;
    tm.tm_mon = month - 1;
    tm.tm_mday = day;
    tm.tm_hour = hour;
    return timegm(&tm);
}
}  // namespace

// The ML model was trained with Monday=0 ... Sunday=6.
TEST(UtilTest, DayOfWeekStartsOnMonday) {
    EXPECT_EQ(extractDayOfWeek(utc(2024, 3, 4, 12)), 0);  // Monday
    EXPECT_EQ(extractDayOfWeek(utc(2024, 3, 9, 12)), 5);  // Saturday
    EXPECT_EQ(extractDayOfWeek(utc(2024, 3, 10, 12)), 6);  // Sunday
}

TEST(UtilTest, JoinFirst) {
    EXPECT_EQ(utils::joinFirst({"a", "b", "c"}, ", "), "a, b, c");
    EXPECT_EQ(utils::joinFirst({"a", "b", "c"}, "; ", 2), "a; b");
    EXPECT_EQ(utils::joinFirst({}, ", "), "");
}
