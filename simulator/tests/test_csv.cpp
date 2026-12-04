#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

#include "io/csv.h"
#include "utils/error.h"

namespace fs = std::filesystem;

namespace {
std::string writeTemp(const std::string& name, const std::string& content) {
    fs::path p = fs::temp_directory_path() / name;
    std::ofstream(p, std::ios::binary) << content;
    return p.string();
}

template <typename F>
std::string errorOf(F f) {
    try {
        f();
    } catch (const std::exception& e) {
        return e.what();
    }
    return "";
}
}  // namespace

TEST(CsvTest, SplitKeepsTrailingEmptyFieldsAndStripsCarriageReturn) {
    auto f = splitCsvLine("a,,b,,\r");
    ASSERT_EQ(f.size(), 5u);
    EXPECT_EQ(f[0], "a");
    EXPECT_EQ(f[1], "");
    EXPECT_EQ(f[4], "");
}

TEST(CsvTest, SplitHandlesQuotedCommasAndEscapedQuotes) {
    auto f = splitCsvLine(R"(1,"Fire, Structure","say ""hi""")");
    ASSERT_EQ(f.size(), 3u);
    EXPECT_EQ(f[1], "Fire, Structure");
    EXPECT_EQ(f[2], R"(say "hi")");
}

TEST(CsvTest, ReaderStripsBomAndSkipsBlankLines) {
    auto path = writeTemp("csv_bom.csv", "\xEF\xBB\xBFid,v\r\n\r\n1,2\r\n");
    CsvReader r(path, "TEST_PATH");
    CsvRow row;
    ASSERT_TRUE(r.next(row));
    EXPECT_EQ(row.fields[0], "id");
    ASSERT_TRUE(r.next(row));
    EXPECT_EQ(row.lineNo, 3u);
    EXPECT_EQ(row.fields[1], "2");
    EXPECT_FALSE(r.next(row));
}

TEST(CsvTest, MissingFileNamesKeyAndPath) {
    std::string msg = errorOf([] { CsvReader r("/nonexistent/x.csv", "INCIDENTS_CSV_PATH"); });
    EXPECT_EQ(msg, "Cannot open INCIDENTS_CSV_PATH '/nonexistent/x.csv'");
}

TEST(CsvTest, WrongColumnCountNamesPathAndLine) {
    auto path = writeTemp("csv_cols.csv", "a,b,c\n1,2\n");
    CsvReader r(path, "TEST_PATH");
    CsvRow row;
    r.next(row);
    r.requireColumns(row, 3);
    r.next(row);
    std::string msg = errorOf([&] { r.requireColumns(row, 3); });
    EXPECT_EQ(msg, path + ":2: expected 3 columns, got 2");
}

TEST(CsvTest, ParseIntRejectsTrailingJunkNanAndEmpty) {
    EXPECT_EQ(parseInt("42", "f.csv", 7, "Engine_ID"), 42);
    EXPECT_EQ(errorOf([] { parseInt("12abc", "f.csv", 7, "Engine_ID"); }),
              "f.csv:7: column 'Engine_ID' value '12abc' is not an integer");
    EXPECT_THROW(parseInt("nan", "f.csv", 7, "Engine_ID"), InputError);
    EXPECT_THROW(parseInt("", "f.csv", 7, "Engine_ID"), InputError);
    EXPECT_THROW(parseInt("1O", "f.csv", 7, "Engine_ID"), InputError);
}

TEST(CsvTest, ParseDoubleRejectsNanAndJunk) {
    EXPECT_DOUBLE_EQ(parseDouble("36.16", "f.csv", 2, "lat"), 36.16);
    EXPECT_EQ(errorOf([] { parseDouble("nan", "f.csv", 2, "lat"); }),
              "f.csv:2: column 'lat' value 'nan' is not a number");
    EXPECT_THROW(parseDouble("1.5x", "f.csv", 2, "lat"), InputError);
}

TEST(CsvTest, ParseCountTreatsEmptyAsZeroAndRejectsNegative) {
    EXPECT_EQ(parseCount("", "f.csv", 3, "Medic"), 0);
    EXPECT_EQ(parseCount("2", "f.csv", 3, "Medic"), 2);
    EXPECT_THROW(parseCount("-1", "f.csv", 3, "Medic"), InputError);
}

TEST(CsvTest, ParseIntegralDoubleAcceptsWholeNumbersOnly) {
    EXPECT_EQ(parseIntegralDouble("190.0", "f.csv", 4, "count"), 190);
    EXPECT_EQ(errorOf([] { parseIntegralDouble("1.5", "f.csv", 4, "count"); }),
              "f.csv:4: column 'count' value '1.5' is not a whole number");
}

TEST(ExitCodeTest, OsrmIsThreeSetupIsTwoRunningIsThree) {
    EXPECT_EQ(exitCodeFor(OSRMError("down"), Phase::Setup), 3);
    EXPECT_EQ(exitCodeFor(std::runtime_error("bad"), Phase::Setup), 2);
    EXPECT_EQ(exitCodeFor(InputError("bad"), Phase::Setup), 2);
    EXPECT_EQ(exitCodeFor(std::runtime_error("bad"), Phase::Running), 3);
}

TEST(CsvTest, UnclosedQuoteNamesPathAndLine) {
    auto path = writeTemp("csv_quote.csv", "id,name\n1,\"Fire, Structure\n");
    CsvReader reader(path, "TEST_PATH");
    CsvRow row;
    ASSERT_TRUE(reader.next(row));
    try {
        reader.next(row);
        FAIL() << "expected InputError";
    } catch (const InputError& e) {
        EXPECT_EQ(std::string(e.what()), path + ":2: unclosed quote (a quoted field may not span lines)");
    }
}
