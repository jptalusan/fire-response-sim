#pragma once
#include <stdexcept>
#include <string>

class OSRMError : public std::runtime_error {
public:
    explicit OSRMError(const std::string& msg)
        : std::runtime_error(msg) {}
};

// A command-line option or configuration value is wrong.
class ConfigError : public std::runtime_error {
public:
    explicit ConfigError(const std::string& msg)
        : std::runtime_error(msg) {}
};

// An input file is missing, unreadable or malformed.
class InputError : public std::runtime_error {
public:
    explicit InputError(const std::string& msg)
        : std::runtime_error(msg) {}
};

// Where the run was when an exception escaped: before or inside the simulation loop.
enum class Phase { Setup, Running };

// Process exit code for an escaped exception: 3 for OSRM failures and anything once
// the simulation loop runs, 2 for every other failure during setup.
int exitCodeFor(const std::exception& e, Phase phase);

class MismatchError : public std::runtime_error {
public:
    explicit MismatchError(const std::string& msg="Mismatch error")
        : std::runtime_error(msg) {}
};

class InvalidValueError : public std::runtime_error {
public:
    explicit InvalidValueError(const std::string& msg="Invalid value error")
        : std::runtime_error(msg) {}
};

class UnknownValueError : public std::runtime_error {
public:
    explicit UnknownValueError(const std::string& msg="Unknown value error")
        : std::runtime_error(msg) {}
};

class InvalidIncidentError : public std::runtime_error {
public:
    explicit InvalidIncidentError(const std::string& msg="Invalid incident error")
        : std::runtime_error(msg) {}
};

class InvalidStationError : public std::runtime_error {
public:
    explicit InvalidStationError(const std::string& msg="Invalid station error")
        : std::runtime_error(msg) {}
};

class IncidentAlreadyExistsError : public std::runtime_error {
public:
    explicit IncidentAlreadyExistsError(const std::string& msg="Incident already exists error")
        : std::runtime_error(msg) {}
};

class StationIndexMismatchError : public std::runtime_error {
public:
    explicit StationIndexMismatchError(const std::string& msg="Station index mismatch error")
        : std::runtime_error(msg) {}
};

class IncidentRequirementsError : public std::runtime_error {
public:
    explicit IncidentRequirementsError(const std::string& msg="Incident requirements error")
        : std::runtime_error(msg) {}
};
