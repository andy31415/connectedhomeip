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

#include "LinuxCameraOptions.h"

#include <cstring>

namespace chip::app::detail {

bool IsSupportedLinuxCameraVideoSource(const char * value)
{
    if (value == nullptr || value[0] == '\0')
    {
        return false;
    }
    if (strcmp(value, "auto") == 0 || strcmp(value, "test") == 0 || strcmp(value, "mock") == 0)
    {
        return true;
    }
    return strncmp(value, "/dev/", 5) == 0 && value[5] != '\0';
}

bool IsSupportedLinuxCameraAudioSource(const char * value)
{
    if (value == nullptr || value[0] == '\0')
    {
        return false;
    }
    return strcmp(value, "auto") == 0 || strcmp(value, "test") == 0 || strcmp(value, "pulse") == 0 || strcmp(value, "none") == 0;
}

const char * LinuxCameraVideoSourceExpectedValues()
{
    return "auto|test|mock|/dev/<device>";
}

const char * LinuxCameraAudioSourceExpectedValues()
{
    return "auto|test|pulse|none";
}

const char * LinuxCameraOptionsHelp(bool includeAudio)
{
    if (includeAudio)
    {
        return "  --camera-source <src>\n"
               "       Linux camera video source: auto (probe /dev/video*, fallback to GStreamer videotestsrc or\n"
               "       simulated AV), test (GStreamer videotestsrc), mock (simulated AV), or /dev/videoN.\n"
               "  --camera-audio-source <src>\n"
               "       Linux camera audio source: auto (audiotestsrc or simulated tone), test, pulse, or none.\n";
    }
    return "  --camera-source <src>\n"
           "       Linux camera video source: auto (probe /dev/video*, fallback to GStreamer videotestsrc or\n"
           "       simulated AV), test (GStreamer videotestsrc), mock (simulated AV), or /dev/videoN.\n";
}

} // namespace chip::app::detail
