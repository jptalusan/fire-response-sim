#include "io/csv.h"

#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdlib>

#include "utils/error.h"

std::vector<std::string> splitCsvLine(std::string_view line) {
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    std::vector<std::string> fields;
    std::string field;
    bool quoted = false;
    for (size_t i = 0; i < line.size(); ++i) {
        char c = line[i];
        if (quoted) {
            if (c == '"' && i + 1 < line.size() && line[i + 1] == '"') {
                field += '"';
                ++i;
            } else if (c == '"') {
                quoted = false;
            } else {
                field += c;
            }
        } else if (c == '"') {
            quoted = true;
        } else if (c == ',') {
            fields.push_back(std::move(field));
            field.clear();
        } else {
            field += c;
        }
    }
    if (quoted) {
        throw InputError("unclosed quote (a quoted field may not span lines)");
    }
    fields.push_back(std::move(field));
    return fields;
}

CsvReader::CsvReader(const std::string& path, const std::string& key) : path_(path), in_(path) {
    if (!in_.is_open()) throw InputError("Cannot open " + key + " '" + path + "'");
}

bool CsvReader::next(CsvRow& row) {
    std::string line;
    while (std::getline(in_, line)) {
        ++lineNo_;
        if (lineNo_ == 1 && line.rfind("\xEF\xBB\xBF", 0) == 0) line.erase(0, 3);
        if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
        row.lineNo = lineNo_;
        try {
            row.fields = splitCsvLine(line);
        } catch (const InputError& e) {
            throw InputError(path_ + ":" + std::to_string(lineNo_) + ": " + e.what());
        }
        return true;
    }
    if (in_.bad()) throw InputError("Read error in '" + path_ + "' after line " + std::to_string(lineNo_));
    return false;
}

void CsvReader::requireColumns(const CsvRow& row, size_t n) const {
    if (row.fields.size() != n) {
        throw InputError(path_ + ":" + std::to_string(row.lineNo) + ": expected " + std::to_string(n) +
                         " columns, got " + std::to_string(row.fields.size()));
    }
}

namespace {
[[noreturn]] void badField(const std::string& field, const std::string& path, size_t line,
                           const std::string& column, const char* what) {
    throw InputError(path + ":" + std::to_string(line) + ": column '" + column + "' value '" + field +
                     "' is not " + what);
}
}  // namespace

int parseInt(const std::string& field, const std::string& path, size_t line, const std::string& column) {
    if (field.empty()) badField(field, path, line, column, "an integer");
    char* end = nullptr;
    errno = 0;
    long v = std::strtol(field.c_str(), &end, 10);
    if (*end != '\0' || errno == ERANGE || v < INT_MIN || v > INT_MAX) badField(field, path, line, column, "an integer");
    return static_cast<int>(v);
}

double parseDouble(const std::string& field, const std::string& path, size_t line, const std::string& column) {
    if (field.empty()) badField(field, path, line, column, "a number");
    char* end = nullptr;
    errno = 0;
    double v = std::strtod(field.c_str(), &end);
    if (*end != '\0' || errno == ERANGE || !std::isfinite(v)) badField(field, path, line, column, "a number");
    return v;
}

int parseCount(const std::string& field, const std::string& path, size_t line, const std::string& column) {
    if (field.empty()) return 0;
    int v = parseInt(field, path, line, column);
    if (v < 0) badField(field, path, line, column, "a count (must be >= 0)");
    return v;
}

int parseIntegralDouble(const std::string& field, const std::string& path, size_t line, const std::string& column) {
    double v = parseDouble(field, path, line, column);
    if (v != std::trunc(v) || v < INT_MIN || v > INT_MAX) badField(field, path, line, column, "a whole number");
    return static_cast<int>(v);
}
