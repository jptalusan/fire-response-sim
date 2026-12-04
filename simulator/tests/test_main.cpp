//main.cpp
#include <gtest/gtest.h>

#include "test_helpers.h"

// Code under test logs through utils::Logger, which must be initialised first.
class TestEnvironment : public ::testing::Environment {
public:
    void SetUp() override { initTestEnv(); }
};

int main(int argc, const char * argv[]) {
    testing::InitGoogleTest(&argc, (char**)argv);
    ::testing::AddGlobalTestEnvironment(new TestEnvironment);
    return RUN_ALL_TESTS();
}
