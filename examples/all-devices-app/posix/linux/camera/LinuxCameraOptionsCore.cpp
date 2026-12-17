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

#include "LinuxCameraOptionsCore.h"

namespace chip::app {

namespace {
LinuxCameraOptions gLinuxCameraOptions;
} // namespace

const LinuxCameraOptions & GetLinuxCameraOptions()
{
    return gLinuxCameraOptions;
}

void ResetLinuxCameraOptions()
{
    gLinuxCameraOptions = LinuxCameraOptions{};
}

namespace detail {

bool HandleLinuxCameraOption(const char * program, ArgParser::OptionSet * options, int identifier, const char * name,
                             const char * value)
{
    switch (identifier)
    {
    case kOptionCameraSource:
        if (!IsSupportedLinuxCameraVideoSource(value))
        {
            ArgParser::PrintArgError("%s: Invalid value specified for %s (expected %s): %s\n", program, name,
                                     LinuxCameraVideoSourceExpectedValues(), value != nullptr ? value : "(null)");
            return false;
        }
        gLinuxCameraOptions.videoSource = value;
        return true;

    case kOptionCameraAudioSource:
        if (!IsSupportedLinuxCameraAudioSource(value))
        {
            ArgParser::PrintArgError("%s: Invalid value specified for %s (expected %s): %s\n", program, name,
                                     LinuxCameraAudioSourceExpectedValues(), value != nullptr ? value : "(null)");
            return false;
        }
        gLinuxCameraOptions.audioSource = value;
        return true;

    default:
        ArgParser::PrintArgError("%s: INTERNAL ERROR: Unhandled camera option: %s\n", program, name);
        return false;
    }
}

} // namespace detail

} // namespace chip::app
