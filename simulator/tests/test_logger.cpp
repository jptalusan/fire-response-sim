#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "test_helpers.h"
#include "utils/error.h"
#include "utils/logger.h"

namespace fs = std::filesystem;

class LoggerTest : public ::testing::Test {
protected:
    void TearDown() override { initTestEnv(); }
};

TEST_F(LoggerTest, ConsoleFollowsLogLevelAndFileKeepsDebug) {
    fs::path log = fs::temp_directory_path() / "fire_logger_test.log";
    fs::remove(log);
    initTestEnv({{"LOG_LEVEL", "warning"}, {"LOGS_PATH", log.string()}});

    auto logger = utils::Logger::get();
    ASSERT_EQ(logger->sinks().size(), 2u);
    EXPECT_EQ(logger->sinks()[0]->level(), spdlog::level::warn);   // console
    EXPECT_EQ(logger->sinks()[1]->level(), spdlog::level::debug);  // file

    LOG_DEBUG("debug line for the file");
    logger->flush();
    std::stringstream content;
    content << std::ifstream(log).rdbuf();
    EXPECT_NE(content.str().find("debug line for the file"), std::string::npos);
}

TEST_F(LoggerTest, UnknownLevelIsAConfigError) {
    EXPECT_THROW(utils::Logger::parseLevel("loud"), ConfigError);
    EXPECT_EQ(utils::Logger::parseLevel("warning"), spdlog::level::warn);
    EXPECT_EQ(utils::Logger::parseLevel("off"), spdlog::level::off);
}
