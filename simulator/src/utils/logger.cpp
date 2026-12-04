#include "utils/logger.h"

#include <chrono>
#include <stdexcept>
#include <vector>

#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>

#include "utils/error.h"

namespace utils {

std::shared_ptr<spdlog::logger> Logger::s_logger = nullptr;

spdlog::level::level_enum Logger::parseLevel(const std::string& level) {
    if (level == "trace") return spdlog::level::trace;
    if (level == "debug") return spdlog::level::debug;
    if (level == "info") return spdlog::level::info;
    if (level == "warning" || level == "warn") return spdlog::level::warn;
    if (level == "error") return spdlog::level::err;
    if (level == "critical") return spdlog::level::critical;
    if (level == "off") return spdlog::level::off;
    throw ConfigError("LOG_LEVEL=" + level + ": must be one of trace|debug|info|warning|error|critical|off");
}

void Logger::init(const std::string& name) {
    auto env = EnvLoader::getInstance();
    if (!env) throw std::logic_error("Logger::init called before EnvLoader::init");
    std::string log_file = env->get("LOGS_PATH");
    auto console_level = parseLevel(env->get("LOG_LEVEL"));

    std::vector<spdlog::sink_ptr> sinks;
    auto console_sink = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
    console_sink->set_level(console_level);
    console_sink->set_pattern("[%^%l%$] %v");
    sinks.push_back(console_sink);

    // The file keeps the full debug trail, so a failed run can be read back in full.
    if (!log_file.empty()) {
        auto file_sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(log_file, true);
        file_sink->set_level(spdlog::level::debug);
        file_sink->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%l] %v");
        sinks.push_back(file_sink);
    }

    spdlog::drop(name);
    s_logger = std::make_shared<spdlog::logger>(name, begin(sinks), end(sinks));
    s_logger->set_level(spdlog::level::debug);
    s_logger->flush_on(spdlog::level::warn);
    spdlog::register_logger(s_logger);
    spdlog::set_default_logger(s_logger);
    spdlog::flush_every(std::chrono::seconds(1));
}

std::shared_ptr<spdlog::logger> Logger::get() {
    if (!s_logger) throw std::logic_error("logger used before Logger::init");
    return s_logger;
}

}  // namespace utils
