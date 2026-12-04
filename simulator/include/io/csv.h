#pragma once

#include <cstddef>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

// Splits one CSV line into fields. Keeps trailing empty fields, strips a trailing '\r',
// and handles double-quoted fields (a quoted field may contain commas and "" for a quote).
// Throws InputError on a quote that is not closed on the same line.
std::vector<std::string> splitCsvLine(std::string_view line);

struct CsvRow {
    size_t lineNo = 0;                // 1-based line number in the file
    std::vector<std::string> fields;
};

// Reads a CSV file row by row. Every error names the file, and row errors name the line.
class CsvReader {
public:
    // key is the setting that named the file (for example "APPARATUS_CSV_PATH"), used in errors.
    CsvReader(const std::string& path, const std::string& key);

    // Reads the next non-blank row; returns false at end of file. Strips a UTF-8 BOM on line 1.
    bool next(CsvRow& row);

    // Throws InputError "<path>:<line>: expected <n> columns, got <m>" unless the row has exactly n fields.
    void requireColumns(const CsvRow& row, size_t n) const;

    const std::string& path() const { return path_; }

private:
    std::string path_;
    std::ifstream in_;
    size_t lineNo_ = 0;
};

// Field parsers. The whole field must parse; errors read
// "<path>:<line>: column '<column>' value '<v>' is not an integer|a number|a count|a whole number".
int parseInt(const std::string& field, const std::string& path, size_t line, const std::string& column);
double parseDouble(const std::string& field, const std::string& path, size_t line, const std::string& column);
// An apparatus count: empty means 0, otherwise a non-negative integer.
int parseCount(const std::string& field, const std::string& path, size_t line, const std::string& column);
// A count stored as a double, such as "190.0": must equal its integer part.
int parseIntegralDouble(const std::string& field, const std::string& path, size_t line, const std::string& column);
