/*
 *
 *    Copyright (c) 2026 Project CHIP Authors
 *    All rights reserved.
 *
 *    Licensed under the Apache License, Version 2.0 (the "License");
 *    you may not use this file except in compliance with the License.
 *    You may obtain a copy of the License at
 *
 *        http://www.apache.org/licenses/LICENSE-2.0
 *
 *    Unless required by applicable law or agreed to in writing, software
 *    distributed under the License is distributed on an "AS IS" BASIS,
 *    WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *    See the License for the specific language governing permissions and
 *    limitations under the License.
 */

#include <LinuxCameraOptions.h>
#include <PlatformOptions.h>
#include <lib/support/CHIPArgParser.hpp>
#include <pw_unit_test/framework.h>

namespace {

using namespace chip::app;

class TestLinuxCameraOptions : public ::testing::Test
{
protected:
    void SetUp() override { ResetLinuxCameraOptions(); }
    void TearDown() override { ResetLinuxCameraOptions(); }

    bool Parse(std::initializer_list<const char *> args)
    {
        chip::ArgParser::OptionSet * optionSets[] = { GetPlatformOptions(), nullptr };
        std::vector<char *> argv;
        argv.reserve(args.size() + 1);
        for (const char * arg : args)
        {
            argv.push_back(const_cast<char *>(arg));
        }
        argv.push_back(nullptr);
        return chip::ArgParser::ParseArgs(argv[0], static_cast<int>(args.size()), argv.data(), optionSets);
    }
};

TEST_F(TestLinuxCameraOptions, ParsesDefaultAndSimulatedOptions)
{
    ASSERT_NE(GetPlatformOptions(), nullptr);
    EXPECT_EQ(GetLinuxCameraOptions().videoSource, "auto");
    EXPECT_EQ(GetLinuxCameraOptions().audioSource, "auto");

    EXPECT_TRUE(Parse({ "all-devices-app", "--camera-source", "mock", "--camera-audio-source", "none" }));
    EXPECT_EQ(GetLinuxCameraOptions().videoSource, "mock");
    EXPECT_EQ(GetLinuxCameraOptions().audioSource, "none");

    EXPECT_TRUE(Parse({ "all-devices-app", "--camera-source", "auto", "--camera-audio-source", "auto" }));
    EXPECT_EQ(GetLinuxCameraOptions().videoSource, "auto");
    EXPECT_EQ(GetLinuxCameraOptions().audioSource, "auto");
}

TEST_F(TestLinuxCameraOptions, RejectsInvalidSources)
{
    EXPECT_FALSE(Parse({ "all-devices-app", "--camera-source", "invalid-source" }));
    EXPECT_FALSE(Parse({ "all-devices-app", "--camera-source", "" }));
    EXPECT_FALSE(Parse({ "all-devices-app", "--camera-audio-source", "invalid-audio" }));
    EXPECT_FALSE(Parse({ "all-devices-app", "--camera-audio-source", "" }));
}

} // namespace
