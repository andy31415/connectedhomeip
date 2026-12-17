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
#include "GStreamerMediaController.h"

#include <lib/support/CodeUtils.h>
#include <lib/support/StringBuilder.h>
#include <lib/support/logging/CHIPLogging.h>

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include <fcntl.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <mutex>

using namespace chip::app::Clusters;
using namespace chip::app::Clusters::CameraAvStreamManagement;

namespace chip::app {

namespace {

constexpr uint16_t kDefaultWidth          = 640;
constexpr uint16_t kDefaultHeight         = 480;
constexpr uint16_t kDefaultFps            = 30;
constexpr uint16_t kMinViewportWidth      = 320;
constexpr uint16_t kMinViewportHeight     = 240;
constexpr uint32_t kMinBitRate            = 100000;
constexpr uint32_t kMaxBitRate            = 4000000;
constexpr uint32_t kDefaultBitRate        = 1000000;
constexpr uint16_t kKeyFrameIntervalMs    = 1000;
constexpr uint32_t kMaxContentBufferSize  = 4096;
constexpr uint32_t kMaxNetworkBandwidth   = 10000000;
constexpr uint32_t kAudioSampleRate       = 48000;
constexpr uint32_t kAudioBitRate          = 64000;
constexpr int kAudioFrameMs               = 20;
constexpr int kBallPattern                = 18;
constexpr guint kPrivacyMaskedBufferFlag  = GST_VIDEO_BUFFER_FLAG_LAST;
constexpr guint kTestBgColor              = 0xFF406080u;
constexpr GstClockTime kStateTimeoutNs    = 5 * GST_SECOND;
constexpr GstClockTime kSnapshotTimeoutNs = 3 * GST_SECOND;

std::once_flag gGstInitOnce;
bool gGstInitialized = false;

bool EnsureGstInitialized()
{
    std::call_once(gGstInitOnce, []() {
        GError * err = nullptr;
        if (!gst_init_check(nullptr, nullptr, &err))
        {
            ChipLogError(AppServer, "GStreamerMediaController: gst_init_check failed: %s",
                         (err != nullptr && err->message != nullptr) ? err->message : "unknown error");
            if (err != nullptr)
            {
                g_error_free(err);
            }
            gGstInitialized = false;
            return;
        }
        gGstInitialized = true;
    });
    return gGstInitialized;
}

uint16_t ClampEvenDimension(uint16_t requested, uint16_t fallback, uint16_t minVal, uint16_t maxVal)
{
    uint16_t val = (requested > 0) ? requested : fallback;
    val          = std::clamp<uint16_t>(val, minVal, maxVal);
    val          = static_cast<uint16_t>(val & ~static_cast<uint16_t>(1));
    return std::max<uint16_t>(val, minVal);
}

void OnDecodebinPadAdded(GstElement * /* decodebin */, GstPad * newPad, gpointer userData)
{
    GstElement * target = static_cast<GstElement *>(userData);
    if (target == nullptr)
    {
        return;
    }
    GstPad * sinkPad = gst_element_get_static_pad(target, "sink");
    if (sinkPad == nullptr)
    {
        return;
    }
    if (!gst_pad_is_linked(sinkPad))
    {
        if (gst_pad_link(newPad, sinkPad) != GST_PAD_LINK_OK)
        {
            ChipLogError(AppServer, "GStreamerMediaController: failed to link decodebin pad to videoconvert");
        }
    }
    gst_object_unref(sinkPad);
}

GstPadProbeReturn OnPrivacyI420Probe(GstPad * pad, GstPadProbeInfo * info, gpointer userData)
{
    GstBuffer * buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (buf == nullptr)
    {
        return GST_PAD_PROBE_OK;
    }

    auto * privacyFlag = static_cast<std::atomic<bool> *>(userData);
    if (privacyFlag == nullptr || !privacyFlag->load(std::memory_order_acquire))
    {
        if (GST_MINI_OBJECT_FLAG_IS_SET(buf, kPrivacyMaskedBufferFlag))
        {
            buf                           = gst_buffer_make_writable(buf);
            GST_PAD_PROBE_INFO_DATA(info) = buf;
            GST_MINI_OBJECT_FLAG_UNSET(buf, kPrivacyMaskedBufferFlag);
        }
        return GST_PAD_PROBE_OK;
    }

    GstCaps * caps = gst_pad_get_current_caps(pad);
    if (caps == nullptr)
    {
        return GST_PAD_PROBE_DROP;
    }

    GstVideoInfo vinfo;
    if (!gst_video_info_from_caps(&vinfo, caps) || GST_VIDEO_INFO_FORMAT(&vinfo) != GST_VIDEO_FORMAT_I420)
    {
        gst_caps_unref(caps);
        return GST_PAD_PROBE_DROP;
    }
    gst_caps_unref(caps);

    buf                           = gst_buffer_make_writable(buf);
    GST_PAD_PROBE_INFO_DATA(info) = buf;

    GstVideoFrame frame;
    if (!gst_video_frame_map(&frame, &vinfo, buf, GST_MAP_WRITE))
    {
        return GST_PAD_PROBE_DROP;
    }

    bool masked = true;
    for (guint plane = 0; plane < GST_VIDEO_FRAME_N_PLANES(&frame); ++plane)
    {
        uint8_t * data        = static_cast<uint8_t *>(GST_VIDEO_FRAME_PLANE_DATA(&frame, plane));
        const gint stride     = GST_VIDEO_FRAME_PLANE_STRIDE(&frame, plane);
        const gint compHeight = GST_VIDEO_FRAME_COMP_HEIGHT(&frame, plane);
        const gint compWidth  = GST_VIDEO_FRAME_COMP_WIDTH(&frame, plane);
        if (data == nullptr || stride <= 0 || compWidth <= 0 || compHeight <= 0 || stride < compWidth)
        {
            masked = false;
            break;
        }
        const uint8_t fill = (plane == 0) ? 16 : 128; // Y=16, U=128, V=128 (black in YUV420)
        for (gint y = 0; y < compHeight; ++y)
        {
            std::memset(data + static_cast<size_t>(y) * static_cast<size_t>(stride), fill, static_cast<size_t>(compWidth));
        }
    }
    gst_video_frame_unmap(&frame);

    if (!masked)
    {
        return GST_PAD_PROBE_DROP;
    }
    GST_MINI_OBJECT_FLAG_SET(buf, kPrivacyMaskedBufferFlag);
    return GST_PAD_PROBE_OK;
}

uint32_t BufferPtsMs(GstBuffer * buffer, std::chrono::steady_clock::time_point startTime)
{
    GstClockTime pts = GST_BUFFER_PTS(buffer);
    if (pts == GST_CLOCK_TIME_NONE)
    {
        pts = GST_BUFFER_DTS(buffer);
    }
    if (pts == GST_CLOCK_TIME_NONE)
    {
        const auto elapsed = std::chrono::steady_clock::now() - startTime;
        return static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count());
    }
    return static_cast<uint32_t>(pts / GST_MSECOND);
}

bool AddVideoSourceSubgraph(GstElement * pipeline, const std::string & v4l2Device, uint16_t width, uint16_t height, uint16_t fps,
                            std::atomic<bool> * privacyFlag, GstElement *& outI420CapsFilter)
{
    outI420CapsFilter = gst_element_factory_make("capsfilter", "i420_caps");
    if (outI420CapsFilter == nullptr)
    {
        return false;
    }

    GstCaps * i420Caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "I420", "width", G_TYPE_INT, width, "height",
                                             G_TYPE_INT, height, "framerate", GST_TYPE_FRACTION, fps, 1, nullptr);
    g_object_set(outI420CapsFilter, "caps", i420Caps, nullptr);
    gst_caps_unref(i420Caps);

    if (v4l2Device.empty())
    {
        GstElement * src = gst_element_factory_make("videotestsrc", "video_src");
        if (src == nullptr)
        {
            gst_object_unref(outI420CapsFilter);
            outI420CapsFilter = nullptr;
            return false;
        }
        g_object_set(src, "pattern", kBallPattern, "background-color", kTestBgColor, "is-live", TRUE, "do-timestamp", TRUE, nullptr);
        gst_bin_add_many(GST_BIN(pipeline), src, outI420CapsFilter, nullptr);
        if (!gst_element_link(src, outI420CapsFilter))
        {
            return false;
        }
    }
    else
    {
        GstElement * src       = gst_element_factory_make("v4l2src", "video_src");
        GstElement * srcCapsEl = gst_element_factory_make("capsfilter", "v4l2_caps");
        GstElement * decodebin = gst_element_factory_make("decodebin", "decodebin");
        GstElement * convert   = gst_element_factory_make("videoconvert", "videoconvert");
        GstElement * scale     = gst_element_factory_make("videoscale", "videoscale");
        GstElement * rate      = gst_element_factory_make("videorate", "videorate");
        if (src == nullptr || srcCapsEl == nullptr || decodebin == nullptr || convert == nullptr || scale == nullptr ||
            rate == nullptr)
        {
            for (GstElement * el : { src, srcCapsEl, decodebin, convert, scale, rate, outI420CapsFilter })
            {
                if (el != nullptr)
                {
                    gst_object_unref(el);
                }
            }
            outI420CapsFilter = nullptr;
            return false;
        }

        g_object_set(src, "device", v4l2Device.c_str(), "do-timestamp", TRUE, nullptr);

        GstCaps * srcCaps = gst_caps_new_empty();
        gst_caps_append_structure(srcCaps, gst_structure_new_empty("video/x-raw"));
        gst_caps_append_structure(srcCaps, gst_structure_new_empty("image/jpeg"));
        g_object_set(srcCapsEl, "caps", srcCaps, nullptr);
        gst_caps_unref(srcCaps);

        gst_bin_add_many(GST_BIN(pipeline), src, srcCapsEl, decodebin, convert, scale, rate, outI420CapsFilter, nullptr);
        if (!gst_element_link_many(src, srcCapsEl, decodebin, nullptr) ||
            !gst_element_link_many(convert, scale, rate, outI420CapsFilter, nullptr))
        {
            return false;
        }
        g_signal_connect(decodebin, "pad-added", G_CALLBACK(OnDecodebinPadAdded), convert);
    }

    if (privacyFlag != nullptr)
    {
        GstPad * srcPad = gst_element_get_static_pad(outI420CapsFilter, "src");
        if (srcPad == nullptr)
        {
            return false;
        }
        gst_pad_add_probe(srcPad, GST_PAD_PROBE_TYPE_BUFFER, OnPrivacyI420Probe, privacyFlag, nullptr);
        gst_object_unref(srcPad);
    }

    return true;
}

CHIP_ERROR EncodeI420SampleToJpeg(GstSample * i420Sample, uint16_t width, uint16_t height, uint8_t quality,
                                  ImageSnapshot & outSnapshot)
{
    GstCaps * inCaps  = gst_sample_get_caps(i420Sample);
    GstBuffer * inBuf = gst_sample_get_buffer(i420Sample);
    VerifyOrReturnError(inCaps != nullptr && inBuf != nullptr, CHIP_ERROR_INTERNAL);

    GstElement * pipeline   = gst_pipeline_new("all-devices-snapshot-encode");
    GstElement * src        = gst_element_factory_make("appsrc", "snap_enc_src");
    GstElement * scale      = gst_element_factory_make("videoscale", "snap_enc_scale");
    GstElement * outCapsEl  = gst_element_factory_make("capsfilter", "snap_enc_caps");
    GstElement * jpegenc    = gst_element_factory_make("jpegenc", "snap_enc_jpeg");
    GstElement * sink       = gst_element_factory_make("appsink", "snap_enc_sink");

    if (pipeline == nullptr || src == nullptr || scale == nullptr || outCapsEl == nullptr || jpegenc == nullptr || sink == nullptr)
    {
        for (GstElement * el : { src, scale, outCapsEl, jpegenc, sink, pipeline })
        {
            if (el != nullptr)
            {
                gst_object_unref(el);
            }
        }
        return CHIP_ERROR_INTERNAL;
    }

    g_object_set(src, "caps", inCaps, "format", GST_FORMAT_TIME, "is-live", FALSE, nullptr);

    GstCaps * outCaps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "I420", "width", G_TYPE_INT, width, "height",
                                            G_TYPE_INT, height, nullptr);
    g_object_set(outCapsEl, "caps", outCaps, nullptr);
    gst_caps_unref(outCaps);

    g_object_set(jpegenc, "quality", static_cast<gint>(quality), nullptr);
    g_object_set(sink, "emit-signals", FALSE, "drop", TRUE, "max-buffers", 1, "sync", FALSE, nullptr);

    gst_bin_add_many(GST_BIN(pipeline), src, scale, outCapsEl, jpegenc, sink, nullptr);
    if (!gst_element_link_many(src, scale, outCapsEl, jpegenc, sink, nullptr))
    {
        gst_object_unref(pipeline);
        return CHIP_ERROR_INTERNAL;
    }

    if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
    {
        gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_object_unref(pipeline);
        return CHIP_ERROR_INTERNAL;
    }

    CHIP_ERROR err = CHIP_ERROR_INTERNAL;
    if (gst_app_src_push_buffer(GST_APP_SRC(src), gst_buffer_ref(inBuf)) == GST_FLOW_OK)
    {
        gst_app_src_end_of_stream(GST_APP_SRC(src));
        GstSample * jpegSample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), kSnapshotTimeoutNs);
        if (jpegSample == nullptr)
        {
            err = CHIP_ERROR_TIMEOUT;
        }
        else
        {
            GstBuffer * jpegBuf = gst_sample_get_buffer(jpegSample);
            if (jpegBuf != nullptr)
            {
                GstMapInfo map;
                if (gst_buffer_map(jpegBuf, &map, GST_MAP_READ))
                {
                    outSnapshot.imageCodec = ImageCodecEnum::kJpeg;
                    outSnapshot.imageRes   = { width, height };
                    outSnapshot.data.assign(map.data, map.data + map.size);
                    gst_buffer_unmap(jpegBuf, &map);
                    err = CHIP_NO_ERROR;
                }
            }
            gst_sample_unref(jpegSample);
        }
    }

    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pipeline);
    return err;
}

} // namespace

bool GStreamerMediaController::ProbeV4l2CaptureDevice(const std::string & path)
{
    const int fd = open(path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
    {
        return false;
    }

    v4l2_capability cap = {};
    const int rc        = ioctl(fd, VIDIOC_QUERYCAP, &cap);
    close(fd);
    if (rc < 0)
    {
        return false;
    }

    const uint32_t caps   = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) != 0 ? cap.device_caps : cap.capabilities;
    const bool canCapture = (caps & (V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_VIDEO_CAPTURE_MPLANE)) != 0;
    return canCapture && (caps & V4L2_CAP_STREAMING) != 0;
}

std::optional<std::string> GStreamerMediaController::DiscoverV4l2CaptureDevice()
{
    for (int idx = 0; idx < 64; ++idx)
    {
        StringBuilder<32> path;
        path.AddFormat("/dev/video%d", idx);
        if (ProbeV4l2CaptureDevice(path.c_str()))
        {
            return std::string(path.c_str());
        }
    }
    return std::nullopt;
}

bool GStreamerMediaController::HasRequiredPlugins(bool requireAudio)
{
    if (!EnsureGstInitialized())
    {
        return false;
    }

    static constexpr const char * kVideoPlugins[] = {
        "x264enc", "jpegenc", "videotestsrc", "videoconvert", "videoscale", "appsink", "appsrc", "tee", "queue", "capsfilter",
    };
    for (const char * name : kVideoPlugins)
    {
        GstElementFactory * factory = gst_element_factory_find(name);
        if (factory == nullptr)
        {
            return false;
        }
        gst_object_unref(factory);
    }

    if (requireAudio)
    {
        static constexpr const char * kAudioPlugins[] = {
            "opusenc",
            "audiotestsrc",
            "audioconvert",
            "audioresample",
        };
        for (const char * name : kAudioPlugins)
        {
            GstElementFactory * factory = gst_element_factory_find(name);
            if (factory == nullptr)
            {
                return false;
            }
            gst_object_unref(factory);
        }
    }

    return true;
}

GStreamerMediaController::GStreamerMediaController(const Options & options) : mOptions(options)
{
    if (EnsureGstInitialized())
    {
        ResolveSource();
    }
}

GStreamerMediaController::~GStreamerMediaController()
{
    std::vector<VideoPipeline> videosToStop;
    std::vector<AudioPipeline> audiosToStop;
    {
        std::lock_guard<std::mutex> lock(mPipelineMutex);
        videosToStop.swap(mVideoPipelines);
        audiosToStop.swap(mAudioPipelines);
    }
    for (auto & vp : videosToStop)
    {
        StopVideoPipeline(vp);
    }
    for (auto & ap : audiosToStop)
    {
        StopAudioPipeline(ap);
    }
}

bool GStreamerMediaController::AllowsV4l2Fallback() const
{
    return mOptions.videoSource.empty() || mOptions.videoSource == "auto";
}

void GStreamerMediaController::ResolveSource()
{
    if (mOptions.videoSource == "test")
    {
        mResolvedV4l2Device.clear();
        ChipLogProgress(AppServer, "GStreamerMediaController: using simulated videotestsrc (--camera-source=test)");
        return;
    }

    if (AllowsV4l2Fallback())
    {
        auto discovered = DiscoverV4l2CaptureDevice();
        if (discovered.has_value())
        {
            mResolvedV4l2Device = *discovered;
            ChipLogProgress(AppServer, "GStreamerMediaController: auto-detected USB/V4L2 camera at %s",
                            mResolvedV4l2Device.c_str());
        }
        else
        {
            mResolvedV4l2Device.clear();
            ChipLogProgress(AppServer, "GStreamerMediaController: no V4L2 capture device found, falling back to videotestsrc");
        }
        return;
    }

    std::string path = mOptions.videoSource;
    if (!path.empty() && path[0] != '/')
    {
        path = "/dev/" + path;
    }
    mResolvedV4l2Device = path;
    if (ProbeV4l2CaptureDevice(path))
    {
        ChipLogProgress(AppServer, "GStreamerMediaController: using configured V4L2 camera %s", mResolvedV4l2Device.c_str());
    }
    else
    {
        ChipLogError(AppServer, "GStreamerMediaController: %s is not a usable V4L2 capture device", path.c_str());
    }
}

void GStreamerMediaController::StopVideoPipeline(VideoPipeline & vp)
{
    if (vp.pipeline != nullptr)
    {
        gst_element_set_state(vp.pipeline, GST_STATE_NULL);
        gst_object_unref(vp.pipeline);
        vp.pipeline     = nullptr;
        vp.encoder      = nullptr;
        vp.snapshotSink = nullptr;
    }
}

void GStreamerMediaController::StopAudioPipeline(AudioPipeline & ap)
{
    if (ap.pipeline != nullptr)
    {
        gst_element_set_state(ap.pipeline, GST_STATE_NULL);
        gst_object_unref(ap.pipeline);
        ap.pipeline = nullptr;
    }
}

void GStreamerMediaController::DeliverVideoSample(uint16_t streamId, uint32_t ptsMs, ByteSpan data, bool isKeyframe)
{
    mDispatcher.DispatchVideo(EncodedVideoFrame{
        .streamId   = streamId,
        .ptsMs      = ptsMs,
        .data       = data,
        .isKeyframe = isKeyframe,
    });
}

void GStreamerMediaController::DeliverAudioSample(uint16_t streamId, uint32_t ptsMs, ByteSpan data)
{
    mDispatcher.DispatchAudio(EncodedAudioFrame{
        .streamId = streamId,
        .ptsMs    = ptsMs,
        .data     = data,
    });
}

CHIP_ERROR GStreamerMediaController::BuildAndStartVideoPipeline(uint16_t streamId, uint16_t width, uint16_t height, uint16_t fps,
                                                                uint32_t bitrate, uint32_t keyIntFrames, bool useV4l2,
                                                                VideoPipeline & outPipeline)
{
    GstElement * pipeline   = gst_pipeline_new("all-devices-video-pipeline");
    GstElement * i420CapsEl = nullptr;
    GstElement * tee        = gst_element_factory_make("tee", "tee");
    GstElement * h264Queue  = gst_element_factory_make("queue", "h264_queue");
    GstElement * x264enc    = gst_element_factory_make("x264enc", "x264enc");
    GstElement * h264CapsEl = gst_element_factory_make("capsfilter", "h264_caps");
    GstElement * h264Sink   = gst_element_factory_make("appsink", "h264_sink");
    GstElement * snapQueue  = gst_element_factory_make("queue", "snap_queue");
    GstElement * snapSink   = gst_element_factory_make("appsink", "snap_sink");

    auto cleanupPipeline = [&]() {
        if (pipeline != nullptr)
        {
            gst_object_unref(pipeline);
            pipeline = nullptr;
        }
    };

    if (pipeline == nullptr || tee == nullptr || h264Queue == nullptr || x264enc == nullptr || h264CapsEl == nullptr ||
        h264Sink == nullptr || snapQueue == nullptr || snapSink == nullptr)
    {
        ChipLogError(AppServer, "GStreamerMediaController: missing required GStreamer video elements");
        for (GstElement * el : { tee, h264Queue, x264enc, h264CapsEl, h264Sink, snapQueue, snapSink })
        {
            if (el != nullptr)
            {
                gst_object_unref(el);
            }
        }
        cleanupPipeline();
        return CHIP_ERROR_INTERNAL;
    }

    const std::string v4l2Device = useV4l2 ? mResolvedV4l2Device : std::string();
    if (!AddVideoSourceSubgraph(pipeline, v4l2Device, width, height, fps, &mPrivacyActive, i420CapsEl))
    {
        ChipLogError(AppServer, "GStreamerMediaController: failed to build video source subgraph");
        for (GstElement * el : { tee, h264Queue, x264enc, h264CapsEl, h264Sink, snapQueue, snapSink })
        {
            gst_object_unref(el);
        }
        cleanupPipeline();
        return CHIP_ERROR_INTERNAL;
    }

    g_object_set(h264Queue, "max-size-buffers", 2, "leaky", 2 /* downstream */, nullptr);
    g_object_set(x264enc, "tune", 0x00000004 /* zerolatency */, "speed-preset", 1 /* ultrafast */, "key-int-max",
                 static_cast<guint>(keyIntFrames), "bitrate", static_cast<guint>(std::max<uint32_t>(100, bitrate / 1000U)),
                 "byte-stream", TRUE, "insert-vui", TRUE, "option-string", "repeat-headers=1", nullptr);

    GstCaps * h264Caps = gst_caps_new_simple("video/x-h264", "stream-format", G_TYPE_STRING, "byte-stream", "alignment",
                                             G_TYPE_STRING, "au", "profile", G_TYPE_STRING, "constrained-baseline", nullptr);
    g_object_set(h264CapsEl, "caps", h264Caps, nullptr);
    gst_caps_unref(h264Caps);

    g_object_set(h264Sink, "emit-signals", TRUE, "drop", TRUE, "max-buffers", 2, "sync", FALSE, nullptr);

    // Tap raw I420 frames on the tee so CaptureSnapshot scales and JPEG-encodes on demand.
    g_object_set(snapQueue, "max-size-buffers", 1, "leaky", 2 /* downstream */, nullptr);
    g_object_set(snapSink, "emit-signals", FALSE, "drop", TRUE, "max-buffers", 1, "sync", FALSE, nullptr);

    gst_bin_add_many(GST_BIN(pipeline), tee, h264Queue, x264enc, h264CapsEl, h264Sink, snapQueue, snapSink, nullptr);

    if (!gst_element_link(i420CapsEl, tee) || !gst_element_link_many(tee, h264Queue, x264enc, h264CapsEl, h264Sink, nullptr) ||
        !gst_element_link_many(tee, snapQueue, snapSink, nullptr))
    {
        ChipLogError(AppServer, "GStreamerMediaController: failed to link video tee pipeline");
        cleanupPipeline();
        return CHIP_ERROR_INTERNAL;
    }

    auto * cbCtx = new CallbackCtx{ this, streamId, std::chrono::steady_clock::now() };
    g_signal_connect_data(
        h264Sink, "new-sample",
        G_CALLBACK(+[](GstAppSink * sink, gpointer userData) -> GstFlowReturn {
            auto * ctx         = static_cast<CallbackCtx *>(userData);
            GstSample * sample = gst_app_sink_pull_sample(sink);
            if (sample == nullptr)
            {
                return GST_FLOW_OK;
            }
            GstBuffer * buf = gst_sample_get_buffer(sample);
            if (buf != nullptr)
            {
                const bool isKeyframe = !GST_BUFFER_FLAG_IS_SET(buf, GST_BUFFER_FLAG_DELTA_UNIT);
                const uint32_t ptsMs  = BufferPtsMs(buf, ctx->startTime);
                GstMapInfo map;
                if (gst_buffer_map(buf, &map, GST_MAP_READ))
                {
                    ctx->self->DeliverVideoSample(ctx->streamId, ptsMs, ByteSpan(map.data, map.size), isKeyframe);
                    gst_buffer_unmap(buf, &map);
                }
            }
            gst_sample_unref(sample);
            return GST_FLOW_OK;
        }),
        cbCtx, +[](gpointer data, GClosure *) { delete static_cast<CallbackCtx *>(data); }, static_cast<GConnectFlags>(0));

    if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
    {
        ChipLogError(AppServer, "GStreamerMediaController: failed to start video pipeline");
        gst_element_set_state(pipeline, GST_STATE_NULL);
        cleanupPipeline();
        return CHIP_ERROR_INTERNAL;
    }

    GstState curState                = GST_STATE_NULL;
    const GstStateChangeReturn stRet = gst_element_get_state(pipeline, &curState, nullptr, kStateTimeoutNs);
    if (stRet == GST_STATE_CHANGE_FAILURE || stRet == GST_STATE_CHANGE_ASYNC || curState != GST_STATE_PLAYING)
    {
        ChipLogError(AppServer, "GStreamerMediaController: video pipeline did not reach PLAYING (ret=%d state=%d)",
                     static_cast<int>(stRet), static_cast<int>(curState));
        gst_element_set_state(pipeline, GST_STATE_NULL);
        cleanupPipeline();
        return CHIP_ERROR_INTERNAL;
    }

    outPipeline = VideoPipeline{
        .streamId     = streamId,
        .width        = width,
        .height       = height,
        .fps          = fps,
        .pipeline     = pipeline,
        .encoder      = x264enc,
        .snapshotSink = snapSink,
    };
    return CHIP_NO_ERROR;
}

CHIP_ERROR GStreamerMediaController::StartVideoStream(const VideoStreamStruct & stream)
{
    VerifyOrReturnError(EnsureGstInitialized(), CHIP_ERROR_INTERNAL);

    const uint16_t width   = ClampEvenDimension(stream.maxResolution.width, kDefaultWidth, kMinViewportWidth, kDefaultWidth);
    const uint16_t height  = ClampEvenDimension(stream.maxResolution.height, kDefaultHeight, kMinViewportHeight, kDefaultHeight);
    const uint16_t fps     = stream.maxFrameRate > 0 ? std::min<uint16_t>(stream.maxFrameRate, kDefaultFps) : kDefaultFps;
    const uint32_t bitrate = stream.maxBitRate > 0 ? std::clamp<uint32_t>(stream.maxBitRate, kMinBitRate, kMaxBitRate)
                                                   : kDefaultBitRate;
    // In GStreamer x264enc, key-int-max=0 selects auto (~250 frames), whereas G_MAXINT disables
    // periodic keyframes while still honoring upstream GstForceKeyUnit events.
    const uint32_t keyIntFrames = stream.keyFrameInterval > 0
        ? std::max<uint32_t>(1, (static_cast<uint32_t>(fps) * stream.keyFrameInterval + 999U) / 1000U)
        : static_cast<uint32_t>(G_MAXINT);

    StopVideoStreamIfRunning(stream.videoStreamID);

    VideoPipeline started;
    bool usingV4l2 = !mResolvedV4l2Device.empty();
    CHIP_ERROR err = BuildAndStartVideoPipeline(stream.videoStreamID, width, height, fps, bitrate, keyIntFrames, usingV4l2, started);
    if (err != CHIP_NO_ERROR && usingV4l2 && AllowsV4l2Fallback())
    {
        ChipLogError(AppServer, "GStreamerMediaController: V4L2 %s failed to start (%" CHIP_ERROR_FORMAT "); falling back to videotestsrc",
                     mResolvedV4l2Device.c_str(), err.Format());
        usingV4l2 = false;
        err       = BuildAndStartVideoPipeline(stream.videoStreamID, width, height, fps, bitrate, keyIntFrames, false, started);
    }
    ReturnErrorOnFailure(err);

    {
        std::lock_guard<std::mutex> lock(mPipelineMutex);
        mVideoPipelines.push_back(started);
    }

    ChipLogProgress(AppServer, "GStreamerMediaController: started video stream %u (%ux%u @ %ufps, src=%s)", stream.videoStreamID,
                    width, height, fps, usingV4l2 ? mResolvedV4l2Device.c_str() : "videotestsrc");
    return CHIP_NO_ERROR;
}

void GStreamerMediaController::StopVideoStreamIfRunning(uint16_t streamId)
{
    VideoPipeline toStop;
    {
        std::lock_guard<std::mutex> lock(mPipelineMutex);
        auto it = std::find_if(mVideoPipelines.begin(), mVideoPipelines.end(),
                               [streamId](const VideoPipeline & vp) { return vp.streamId == streamId; });
        if (it == mVideoPipelines.end())
        {
            return;
        }
        toStop = *it;
        mVideoPipelines.erase(it);
    }
    StopVideoPipeline(toStop);
    ChipLogProgress(AppServer, "GStreamerMediaController: stopped video stream %u", streamId);
}

CHIP_ERROR GStreamerMediaController::StopVideoStream(uint16_t streamId)
{
    StopVideoStreamIfRunning(streamId);
    return CHIP_NO_ERROR;
}

CHIP_ERROR GStreamerMediaController::StartAudioStream(const AudioStreamStruct & stream)
{
    if (mOptions.audioSource == "none")
    {
        return CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE;
    }
    VerifyOrReturnError(EnsureGstInitialized(), CHIP_ERROR_INTERNAL);

    StopAudioStreamIfRunning(stream.audioStreamID);

    const uint32_t sampleRate = stream.sampleRate > 0 ? stream.sampleRate : kAudioSampleRate;
    const uint8_t channels    = stream.channelCount > 0 ? stream.channelCount : 1;
    const uint32_t bitRate    = stream.bitRate > 0 ? stream.bitRate : kAudioBitRate;

    GstElement * pipeline = gst_pipeline_new("all-devices-audio-pipeline");
    GstElement * src      = nullptr;
    if (mOptions.audioSource == "pulse")
    {
        src = gst_element_factory_make("pulsesrc", "audio_src");
    }
    else
    {
        src = gst_element_factory_make("audiotestsrc", "audio_src");
        if (src != nullptr)
        {
            g_object_set(src, "wave", 0, "freq", 440.0, "volume", 0.05, "is-live", TRUE, nullptr);
        }
    }

    GstElement * conv    = gst_element_factory_make("audioconvert", "audioconvert");
    GstElement * resamp  = gst_element_factory_make("audioresample", "audioresample");
    GstElement * capsEl  = gst_element_factory_make("capsfilter", "audio_caps");
    GstElement * opusenc = gst_element_factory_make("opusenc", "opusenc");
    GstElement * sink    = gst_element_factory_make("appsink", "opus_sink");

    if (pipeline == nullptr || src == nullptr || conv == nullptr || resamp == nullptr || capsEl == nullptr || opusenc == nullptr ||
        sink == nullptr)
    {
        ChipLogError(AppServer, "GStreamerMediaController: missing required GStreamer audio elements");
        for (GstElement * el : { src, conv, resamp, capsEl, opusenc, sink, pipeline })
        {
            if (el != nullptr)
            {
                gst_object_unref(el);
            }
        }
        return CHIP_ERROR_INTERNAL;
    }

    g_object_set(src, "do-timestamp", TRUE, nullptr);
    GstCaps * acaps = gst_caps_new_simple("audio/x-raw", "format", G_TYPE_STRING, "S16LE", "rate", G_TYPE_INT,
                                          static_cast<gint>(sampleRate), "channels", G_TYPE_INT, static_cast<gint>(channels), nullptr);
    g_object_set(capsEl, "caps", acaps, nullptr);
    gst_caps_unref(acaps);

    g_object_set(opusenc, "bitrate", static_cast<gint>(bitRate), "frame-size", kAudioFrameMs, "inband-fec", FALSE, "dtx", FALSE,
                 nullptr);
    g_object_set(sink, "emit-signals", TRUE, "drop", TRUE, "max-buffers", 4, "sync", FALSE, nullptr);

    gst_bin_add_many(GST_BIN(pipeline), src, conv, resamp, capsEl, opusenc, sink, nullptr);
    if (!gst_element_link_many(src, conv, resamp, capsEl, opusenc, sink, nullptr))
    {
        ChipLogError(AppServer, "GStreamerMediaController: failed to link audio pipeline");
        gst_object_unref(pipeline);
        return CHIP_ERROR_INTERNAL;
    }

    auto * cbCtx = new CallbackCtx{ this, stream.audioStreamID, std::chrono::steady_clock::now() };
    g_signal_connect_data(
        sink, "new-sample",
        G_CALLBACK(+[](GstAppSink * appSink, gpointer userData) -> GstFlowReturn {
            auto * ctx         = static_cast<CallbackCtx *>(userData);
            GstSample * sample = gst_app_sink_pull_sample(appSink);
            if (sample == nullptr)
            {
                return GST_FLOW_OK;
            }
            GstBuffer * buf = gst_sample_get_buffer(sample);
            if (buf != nullptr && !GST_BUFFER_FLAG_IS_SET(buf, GST_BUFFER_FLAG_HEADER) &&
                !ctx->self->mPrivacyActive.load(std::memory_order_acquire))
            {
                const uint32_t ptsMs = BufferPtsMs(buf, ctx->startTime);
                GstMapInfo map;
                if (gst_buffer_map(buf, &map, GST_MAP_READ))
                {
                    ctx->self->DeliverAudioSample(ctx->streamId, ptsMs, ByteSpan(map.data, map.size));
                    gst_buffer_unmap(buf, &map);
                }
            }
            gst_sample_unref(sample);
            return GST_FLOW_OK;
        }),
        cbCtx, +[](gpointer data, GClosure *) { delete static_cast<CallbackCtx *>(data); }, static_cast<GConnectFlags>(0));

    if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
    {
        ChipLogError(AppServer, "GStreamerMediaController: failed to start audio pipeline");
        gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_object_unref(pipeline);
        return CHIP_ERROR_INTERNAL;
    }

    GstState curState                = GST_STATE_NULL;
    const GstStateChangeReturn stRet = gst_element_get_state(pipeline, &curState, nullptr, kStateTimeoutNs);
    if (stRet == GST_STATE_CHANGE_FAILURE || stRet == GST_STATE_CHANGE_ASYNC || curState != GST_STATE_PLAYING)
    {
        ChipLogError(AppServer, "GStreamerMediaController: audio pipeline did not reach PLAYING (ret=%d state=%d)",
                     static_cast<int>(stRet), static_cast<int>(curState));
        gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_object_unref(pipeline);
        return CHIP_ERROR_INTERNAL;
    }

    {
        std::lock_guard<std::mutex> lock(mPipelineMutex);
        mAudioPipelines.push_back(AudioPipeline{
            .streamId = stream.audioStreamID,
            .pipeline = pipeline,
        });
    }

    ChipLogProgress(AppServer, "GStreamerMediaController: started audio stream %u (%lu Hz, %u ch)", stream.audioStreamID,
                    static_cast<unsigned long>(sampleRate), channels);
    return CHIP_NO_ERROR;
}

void GStreamerMediaController::StopAudioStreamIfRunning(uint16_t streamId)
{
    AudioPipeline toStop;
    {
        std::lock_guard<std::mutex> lock(mPipelineMutex);
        auto it = std::find_if(mAudioPipelines.begin(), mAudioPipelines.end(),
                               [streamId](const AudioPipeline & ap) { return ap.streamId == streamId; });
        if (it == mAudioPipelines.end())
        {
            return;
        }
        toStop = *it;
        mAudioPipelines.erase(it);
    }
    StopAudioPipeline(toStop);
    ChipLogProgress(AppServer, "GStreamerMediaController: stopped audio stream %u", streamId);
}

CHIP_ERROR GStreamerMediaController::StopAudioStream(uint16_t streamId)
{
    if (mOptions.audioSource == "none")
    {
        return CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE;
    }
    StopAudioStreamIfRunning(streamId);
    return CHIP_NO_ERROR;
}

CHIP_ERROR GStreamerMediaController::StartSnapshotStream(const SnapshotStreamStruct & stream)
{
    std::lock_guard<std::mutex> lock(mPipelineMutex);
    const SnapshotStreamConfig cfg{
        .streamId = stream.snapshotStreamID,
        .width    = ClampEvenDimension(stream.maxResolution.width, kDefaultWidth, kMinViewportWidth, kDefaultWidth),
        .height   = ClampEvenDimension(stream.maxResolution.height, kDefaultHeight, kMinViewportHeight, kDefaultHeight),
        .quality  = stream.quality > 0 ? std::clamp<uint8_t>(stream.quality, 1, 100) : static_cast<uint8_t>(80),
    };
    auto it = std::find_if(mSnapshotStreams.begin(), mSnapshotStreams.end(),
                           [id = stream.snapshotStreamID](const SnapshotStreamConfig & s) { return s.streamId == id; });
    if (it != mSnapshotStreams.end())
    {
        *it = cfg;
    }
    else
    {
        mSnapshotStreams.push_back(cfg);
    }
    ChipLogProgress(AppServer, "GStreamerMediaController: started snapshot stream %u (%ux%u q=%u)", cfg.streamId, cfg.width,
                    cfg.height, cfg.quality);
    return CHIP_NO_ERROR;
}

CHIP_ERROR GStreamerMediaController::StopSnapshotStream(uint16_t streamId)
{
    std::lock_guard<std::mutex> lock(mPipelineMutex);
    mSnapshotStreams.erase(std::remove_if(mSnapshotStreams.begin(), mSnapshotStreams.end(),
                                          [streamId](const SnapshotStreamConfig & s) { return s.streamId == streamId; }),
                           mSnapshotStreams.end());
    ChipLogProgress(AppServer, "GStreamerMediaController: stopped snapshot stream %u", streamId);
    return CHIP_NO_ERROR;
}

CHIP_ERROR GStreamerMediaController::CaptureOneShotSnapshot(uint16_t width, uint16_t height, uint8_t quality, bool useV4l2,
                                                            ImageSnapshot & outSnapshot)
{
    GstElement * pipeline   = gst_pipeline_new("all-devices-snapshot-oneshot");
    GstElement * i420CapsEl = nullptr;
    GstElement * jpegenc    = gst_element_factory_make("jpegenc", "oneshot_jpegenc");
    GstElement * sink       = gst_element_factory_make("appsink", "oneshot_sink");

    if (pipeline == nullptr || jpegenc == nullptr || sink == nullptr)
    {
        for (GstElement * el : { jpegenc, sink, pipeline })
        {
            if (el != nullptr)
            {
                gst_object_unref(el);
            }
        }
        return CHIP_ERROR_INTERNAL;
    }

    const std::string v4l2Device = useV4l2 ? mResolvedV4l2Device : std::string();
    if (!AddVideoSourceSubgraph(pipeline, v4l2Device, width, height, 15, &mPrivacyActive, i420CapsEl))
    {
        gst_object_unref(jpegenc);
        gst_object_unref(sink);
        gst_object_unref(pipeline);
        return CHIP_ERROR_INTERNAL;
    }

    g_object_set(jpegenc, "quality", static_cast<gint>(quality), nullptr);
    g_object_set(sink, "emit-signals", FALSE, "drop", TRUE, "max-buffers", 1, "sync", FALSE, nullptr);

    gst_bin_add_many(GST_BIN(pipeline), jpegenc, sink, nullptr);
    if (!gst_element_link_many(i420CapsEl, jpegenc, sink, nullptr))
    {
        gst_object_unref(pipeline);
        return CHIP_ERROR_INTERNAL;
    }

    if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
    {
        gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_object_unref(pipeline);
        return CHIP_ERROR_INTERNAL;
    }

    GstSample * sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), kSnapshotTimeoutNs);
    CHIP_ERROR err     = CHIP_ERROR_TIMEOUT;
    if (sample != nullptr)
    {
        err             = CHIP_ERROR_INTERNAL;
        GstBuffer * buf = gst_sample_get_buffer(sample);
        if (buf != nullptr)
        {
            GstMapInfo map;
            if (gst_buffer_map(buf, &map, GST_MAP_READ))
            {
                outSnapshot.imageCodec = ImageCodecEnum::kJpeg;
                outSnapshot.imageRes   = { width, height };
                outSnapshot.data.assign(map.data, map.data + map.size);
                gst_buffer_unmap(buf, &map);
                err = CHIP_NO_ERROR;
            }
        }
        gst_sample_unref(sample);
    }

    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pipeline);
    return err;
}

CHIP_ERROR GStreamerMediaController::CaptureSnapshot(std::optional<uint16_t> streamId, const VideoResolutionStruct & resolution,
                                                     ImageSnapshot & outSnapshot)
{
    VerifyOrReturnError(EnsureGstInitialized(), CHIP_ERROR_INTERNAL);

    GstElement * activeSnapSink = nullptr;
    uint16_t fallbackWidth      = kDefaultWidth;
    uint16_t fallbackHeight     = kDefaultHeight;
    uint8_t quality             = 80;
    const bool privacyActive    = mPrivacyActive.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> lock(mPipelineMutex);
        const SnapshotStreamConfig * matchedSnap = nullptr;
        if (streamId.has_value())
        {
            for (const auto & s : mSnapshotStreams)
            {
                if (s.streamId == *streamId)
                {
                    matchedSnap = &s;
                    break;
                }
            }
        }
        if (matchedSnap == nullptr && !mSnapshotStreams.empty())
        {
            matchedSnap = &mSnapshotStreams.back();
        }
        if (matchedSnap != nullptr)
        {
            fallbackWidth  = matchedSnap->width;
            fallbackHeight = matchedSnap->height;
            quality        = matchedSnap->quality;
        }
        // Bypass the live-tee appsink while privacy is active so a frame buffered before
        // privacy enabled cannot be returned; the one-shot path below avoids V4L2 EBUSY
        // by using videotestsrc with the privacy blackout probe.
        if (!privacyActive && !mVideoPipelines.empty() && mVideoPipelines[0].snapshotSink != nullptr)
        {
            activeSnapSink = mVideoPipelines[0].snapshotSink;
            gst_object_ref(activeSnapSink);
        }
    }

    const uint16_t width  = ClampEvenDimension(resolution.width, fallbackWidth, kMinViewportWidth, kDefaultWidth);
    const uint16_t height = ClampEvenDimension(resolution.height, fallbackHeight, kMinViewportHeight, kDefaultHeight);

    if (activeSnapSink != nullptr)
    {
        // Skip any in-flight privacy-masked frames buffered before privacy turned off.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(kSnapshotTimeoutNs);
        GstSample * sample  = nullptr;
        while (true)
        {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline)
            {
                break;
            }
            const GstClockTime remainingNs =
                static_cast<GstClockTime>(std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now).count());
            GstSample * candidate = gst_app_sink_try_pull_sample(GST_APP_SINK(activeSnapSink), remainingNs);
            if (candidate == nullptr)
            {
                break;
            }
            GstBuffer * candidateBuf = gst_sample_get_buffer(candidate);
            if (candidateBuf != nullptr && GST_MINI_OBJECT_FLAG_IS_SET(candidateBuf, kPrivacyMaskedBufferFlag))
            {
                gst_sample_unref(candidate);
                continue;
            }
            sample = candidate;
            break;
        }
        gst_object_unref(activeSnapSink);
        if (sample == nullptr)
        {
            return CHIP_ERROR_TIMEOUT;
        }
        CHIP_ERROR err = EncodeI420SampleToJpeg(sample, width, height, quality, outSnapshot);
        gst_sample_unref(sample);
        ReturnErrorOnFailure(err);
        ChipLogProgress(AppServer, "GStreamerMediaController: captured %ux%u live-tee JPEG snapshot (%u bytes, q=%u)", width,
                        height, static_cast<unsigned int>(outSnapshot.data.size()), quality);
        return CHIP_NO_ERROR;
    }

    const bool tryV4l2 = !privacyActive && !mResolvedV4l2Device.empty();
    CHIP_ERROR err     = CaptureOneShotSnapshot(width, height, quality, tryV4l2, outSnapshot);
    if (err != CHIP_NO_ERROR && tryV4l2 && AllowsV4l2Fallback())
    {
        ChipLogError(AppServer,
                     "GStreamerMediaController: V4L2 one-shot snapshot failed (%" CHIP_ERROR_FORMAT "); falling back to videotestsrc",
                     err.Format());
        err = CaptureOneShotSnapshot(width, height, quality, /* useV4l2 = */ false, outSnapshot);
    }
    ReturnErrorOnFailure(err);
    ChipLogProgress(AppServer, "GStreamerMediaController: captured %ux%u one-shot JPEG snapshot (%u bytes, q=%u)", width, height,
                    static_cast<unsigned int>(outSnapshot.data.size()), quality);
    return CHIP_NO_ERROR;
}

void GStreamerMediaController::OnPrivacyModeChanged(const PrivacyState & privacy)
{
    const bool active = privacy.hardPrivacyModeOn || privacy.softLivestreamPrivacyModeEnabled;
    if (mPrivacyActive.exchange(active, std::memory_order_acq_rel) != active)
    {
        RequestKeyframe(std::nullopt);
        ChipLogProgress(AppServer, "GStreamerMediaController: privacy mode %s", active ? "ON" : "OFF");
    }
}

std::optional<uint16_t> GStreamerMediaController::GetActiveVideoFrameRate() const
{
    std::lock_guard<std::mutex> lock(mPipelineMutex);
    uint16_t maxFps = 0;
    for (const auto & vp : mVideoPipelines)
    {
        maxFps = std::max(maxFps, vp.fps);
    }
    return maxFps;
}

void GStreamerMediaController::AddMediaSink(MediaFrameSink * sink)
{
    if (sink == nullptr)
    {
        return;
    }
    mDispatcher.AddSink(sink);
    RequestKeyframe(std::nullopt);
}

void GStreamerMediaController::RemoveMediaSink(MediaFrameSink * sink)
{
    mDispatcher.RemoveSink(sink);
}

void GStreamerMediaController::RequestKeyframe(std::optional<uint16_t> videoStreamId)
{
    std::vector<GstElement *> encoders;
    {
        std::lock_guard<std::mutex> lock(mPipelineMutex);
        for (const auto & vp : mVideoPipelines)
        {
            if ((!videoStreamId.has_value() || vp.streamId == *videoStreamId) && vp.encoder != nullptr)
            {
                gst_object_ref(vp.encoder);
                encoders.push_back(vp.encoder);
            }
        }
    }

    for (GstElement * encoder : encoders)
    {
        GstEvent * event = gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, 0);
        if (event != nullptr)
        {
            gst_element_send_event(encoder, event);
        }
        gst_object_unref(encoder);
    }
}

std::optional<VideoStreamFormat> GStreamerMediaController::GetVideoStreamFormat(std::optional<uint16_t> videoStreamId) const
{
    std::lock_guard<std::mutex> lock(mPipelineMutex);
    for (const auto & vp : mVideoPipelines)
    {
        if (!videoStreamId.has_value() || vp.streamId == *videoStreamId)
        {
            return VideoStreamFormat{ .width = vp.width, .height = vp.height, .fps = vp.fps };
        }
    }
    return VideoStreamFormat{ .width = kDefaultWidth, .height = kDefaultHeight, .fps = kDefaultFps };
}

CameraMediaCapabilities GStreamerMediaController::GetCapabilities() const
{
    CameraMediaCapabilities caps;
    caps.video = CameraMediaCapabilities::Video{
        .sensorWidth        = kDefaultWidth,
        .sensorHeight       = kDefaultHeight,
        .minWidth           = kMinViewportWidth,
        .minHeight          = kMinViewportHeight,
        .maxFps             = kDefaultFps,
        .minBitRate         = kMinBitRate,
        .maxBitRate         = kMaxBitRate,
        .keyFrameIntervalMs = kKeyFrameIntervalMs,
    };
    if (mOptions.audioSource != "none")
    {
        caps.audio = CameraMediaCapabilities::Audio{
            .sampleRate = kAudioSampleRate,
            .bitRate    = kAudioBitRate,
            .channels   = 1,
            .bitDepth   = 16,
        };
    }
    caps.snapshot = CameraMediaCapabilities::Snapshot{
        .minWidth  = kMinViewportWidth,
        .minHeight = kMinViewportHeight,
        .maxWidth  = kDefaultWidth,
        .maxHeight = kDefaultHeight,
        .maxFps    = kDefaultFps,
        .quality   = 80,
    };
    caps.supportsPrivacy        = true;
    caps.supportsRecordingUsage = true;
    caps.maxContentBufferSize   = kMaxContentBufferSize;
    caps.maxNetworkBandwidth    = kMaxNetworkBandwidth;
    return caps;
}

} // namespace chip::app
