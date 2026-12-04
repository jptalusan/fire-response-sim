#pragma once

#include <nlohmann/json.hpp>

class EnvLoader;

// Thrown by parseArguments for --help or -h; main prints the usage and exits 0.
struct HelpRequested {};

// The only place simulator defaults live. In --KEY=VALUE mode every key starts here, and in
// --ENV_PATH mode absent keys are filled from here.
nlohmann::json defaultConfig();

// Parses --KEY=VALUE arguments over defaultConfig(). Returns {"ENV_PATH": <path>} alone for
// --ENV_PATH=<path>. Throws HelpRequested, or ConfigError naming the bad argument.
nlohmann::json parseArguments(int argc, char* argv[]);

void printUsage(const char* programName);

// Checks every setting before anything runs: enum values, RANDOM_SEED, readable input files for the
// chosen policy and models, and existing parent folders for every output. Pure: no logging.
void validateConfig(const EnvLoader& env);

// Logs every resolved setting at info, one line each, sorted by key.
void logResolvedConfig(const EnvLoader& env);
