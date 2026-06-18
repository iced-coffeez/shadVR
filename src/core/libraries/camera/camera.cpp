// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/elf_info.h"
#include "common/logging/log.h"
#include "core/emulator_settings.h"
#include "core/libraries/camera/camera.h"
#include "core/libraries/camera/camera_error.h"
#include "core/libraries/error_codes.h"
#include "core/libraries/hmd/openxr_bridge.h"
#include "core/libraries/kernel/process.h"
#include "core/libraries/libs.h"

#include <cstring>
#include <utility>

#include <thread>
#include <array>
#include <chrono>
#include "SDL3/SDL_camera.h"

namespace Libraries::Camera {

static bool g_library_opened = false;
static s32 g_firmware_version = 0;
static s32 g_handles = 0;
static constexpr s32 c_width = 1280, c_height = 800;

SDL_Camera* sdl_camera = nullptr;
OrbisCameraConfigExtention output_config0, output_config1;

static s32 OpenXROkOrCameraDisconnected() {
    return Libraries::Hmd::OpenXR::GetState().enabled ? ORBIS_OK
                                                        : ORBIS_CAMERA_ERROR_NOT_CONNECTED;
}

s32 PS4_SYSV_ABI sceCameraAccGetData() {
    LOG_ERROR(Lib_Camera, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraAudioClose() {
    LOG_DEBUG(Lib_Camera, "called");
    // Returns ORBIS_OK while internally failing
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraAudioGetData(void* data) {
    LOG_DEBUG(Lib_Camera, "called");
    if (data == nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    // Returns ORBIS_OK while internally failing
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraAudioGetData2(void* data) {
    LOG_DEBUG(Lib_Camera, "called");
    if (data == nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    // Returns ORBIS_OK while internally failing
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraAudioOpen() {
    LOG_DEBUG(Lib_Camera, "called");
    if (Libraries::Hmd::OpenXR::GetState().enabled) {
        return ORBIS_OK;
    }
    // Returns error fatal as a side effect of not having a camera attached.
    return ORBIS_CAMERA_ERROR_FATAL;
}

s32 PS4_SYSV_ABI sceCameraAudioReset() {
    LOG_DEBUG(Lib_Camera, "called");
    // Returns ORBIS_OK while internally failing
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraChangeAppModuleState() {
    LOG_ERROR(Lib_Camera, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraClose(s32 handle) {
    LOG_INFO(Lib_Camera, "called, handle: {}", handle);
    if (handle < 1) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    // Decrement handles on close.
    // If no handles remain, then the library itself is considered closed.
    if (--g_handles == 0) {
        g_library_opened = false;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraCloseByHandle(s32 handle) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    // Decrement handles on close.
    // If no handles remain, then the library itself is considered closed.
    if (--g_handles == 0) {
        g_library_opened = false;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraDeviceOpen() {
    // Stubbed on real hardware
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraGetAttribute(s32 handle, OrbisCameraAttribute* attribute) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || attribute == nullptr || attribute->sizeThis != sizeof(OrbisCameraAttribute) ||
        attribute->channel >= OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        attribute->channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    auto channel = attribute->channel;

    // Set default attributes
    memset(attribute, 0, sizeof(OrbisCameraAttribute));
    attribute->sizeThis = sizeof(OrbisCameraAttribute);
    attribute->channel = channel;
    attribute->exposureGain.exposure = 83;
    attribute->exposureGain.gain = 100;
    attribute->whiteBalance.gainRed = 768;
    attribute->whiteBalance.gainBlue = 768;
    attribute->whiteBalance.gainGreen = 512;
    attribute->gamma.value = 4;
    attribute->saturation = 64;
    attribute->contrast = 32;
    attribute->sharpness = 1;
    attribute->hue = 1;

    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraGetAutoExposureGain(s32 handle, OrbisCameraChannel channel, u32* enable,
                                              OrbisCameraAutoExposureGainTarget* option) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || channel >= OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0 || enable == nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (option != nullptr && (g_firmware_version < Common::ElfInfo::FW_300 ||
                              option->sizeThis != sizeof(OrbisCameraAutoExposureGainTarget))) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    *enable = 0;
    if (option != nullptr) {
        option->sizeThis = 0;
        option->target = OrbisCameraAecAgcTarget::ORBIS_CAMERA_ATTRIBUTE_AECAGC_TARGET_DEF;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraGetAutoWhiteBalance(s32 handle, OrbisCameraChannel channel, u32* enable,
                                              void* option) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || channel >= OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0 || enable == nullptr ||
        option != nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    *enable = 0;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraGetCalibData() {
    LOG_ERROR(Lib_Camera, "(STUBBED) called");
    return OpenXROkOrCameraDisconnected();
}

s32 PS4_SYSV_ABI sceCameraGetCalibDataFromDevice() {
    LOG_ERROR(Lib_Camera, "(STUBBED) called");
    return OpenXROkOrCameraDisconnected();
}

s32 PS4_SYSV_ABI sceCameraGetCalibrationData(const OrbisCameraGetCalibrationDataParameter* param,
                                             OrbisCameraCalibrationData* calibration_data) {
    LOG_DEBUG(Lib_Camera, "called");
    if (param == nullptr || calibration_data == nullptr ||
        param->size != sizeof(OrbisCameraGetCalibrationDataParameter) || param->format_type != 0 ||
        param->function_type <
            OrbisCameraCalibrationDataFunctionType::
                ORBIS_CAMERA_CALIBRATION_DATA_FUNCTION_TYPE_IMAGE_RECTIFICATION ||
        param->function_type >
            OrbisCameraCalibrationDataFunctionType::
                ORBIS_CAMERA_CALIBRATION_DATA_FUNCTION_TYPE_IMAGE_INVERSE_RECTIFICATION) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (Libraries::Hmd::OpenXR::GetState().enabled) {
        std::memset(calibration_data, 0, sizeof(OrbisCameraCalibrationData));
        calibration_data->format_type = param->format_type;
        calibration_data->function_type = param->function_type;

        for (auto& element : calibration_data->data) {
            element.total_horizontal_verticies = 44;
            element.total_vertical_verticies = 29;
            for (u32 y = 0; y < element.total_vertical_verticies; y++) {
                for (u32 x = 0; x < element.total_horizontal_verticies; x++) {
                    const u32 index = y * element.total_horizontal_verticies + x;
                    element.x_table[index] =
                        static_cast<float>(x) / static_cast<float>(element.total_horizontal_verticies - 1);
                    element.y_table[index] =
                        static_cast<float>(y) / static_cast<float>(element.total_vertical_verticies - 1);
                }
            }
        }
        return ORBIS_OK;
    }
    return OpenXROkOrCameraDisconnected();
}

s32 PS4_SYSV_ABI sceCameraGetConfig(s32 handle, OrbisCameraConfig* config) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || config == nullptr || config->sizeThis != sizeof(OrbisCameraConfig)) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    // Set default config
    config->configType = ORBIS_CAMERA_CONFIG_TYPE1;
    config->sizeThis = 0;

    OrbisCameraConfigExtention default_extension;
    default_extension.format.formatLevel0 = ORBIS_CAMERA_FORMAT_YUV422;
    default_extension.format.formatLevel1 = ORBIS_CAMERA_SCALE_FORMAT_Y8;
    default_extension.format.formatLevel2 = ORBIS_CAMERA_SCALE_FORMAT_Y8;
    default_extension.format.formatLevel3 = ORBIS_CAMERA_SCALE_FORMAT_Y8;
    default_extension.resolution = ORBIS_CAMERA_RESOLUTION_1280X800;
    default_extension.framerate = ORBIS_CAMERA_FRAMERATE_60;
    default_extension.width = 0;
    default_extension.height = 0;
    default_extension.reserved1 = 0;

    memcpy(&config->configExtention[0], &default_extension, sizeof(OrbisCameraConfigExtention));
    memcpy(&config->configExtention[1], &default_extension, sizeof(OrbisCameraConfigExtention));

    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraGetContrast(s32 handle, OrbisCameraChannel channel, u32* contrast,
                                      void* option) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || channel >= OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0 || contrast == nullptr ||
        option != nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    *contrast = 32;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraGetDefectivePixelCancellation(s32 handle, OrbisCameraChannel channel,
                                                        u32* enable, void* option) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || channel >= OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0 || enable == nullptr ||
        option != nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    *enable = 0;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraGetDeviceConfig(s32 handle, OrbisCameraConfig* config) {
    if (handle < 1 || config == nullptr || config->sizeThis != sizeof(OrbisCameraConfig)) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    memset(config, 0, sizeof(OrbisCameraConfig));
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraGetDeviceConfigWithoutHandle(OrbisCameraConfig* config) {
    if (config == nullptr || config->sizeThis != sizeof(OrbisCameraConfig)) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    memset(config, 0, sizeof(OrbisCameraConfig));
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraGetDeviceID() {
    LOG_ERROR(Lib_Camera, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraGetDeviceIDWithoutOpen() {
    LOG_ERROR(Lib_Camera, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraGetDeviceInfo(s32 reserved, OrbisCameraDeviceInfo* device_info) {
    LOG_DEBUG(Lib_Camera, "called");
    if (reserved != 0 || device_info == nullptr ||
        device_info->sizeThis != sizeof(OrbisCameraDeviceInfo) || device_info->infoRevision != 1) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_INIT;
    }

    return OpenXROkOrCameraDisconnected();
}

s32 PS4_SYSV_ABI sceCameraGetExposureGain(s32 handle, OrbisCameraChannel channel,
                                          OrbisCameraExposureGain* exposure_gain, void* option) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || channel >= OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0 || exposure_gain == nullptr ||
        option != nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    // Return default parameters
    exposure_gain->exposureControl = 0;
    exposure_gain->exposure = 20;
    exposure_gain->gain = 100;
    exposure_gain->mode = 0;
    return ORBIS_OK;
}

static std::vector<u16> raw16_buffer1, raw16_buffer2;
static std::vector<u8> raw8_buffer1, raw8_buffer2, yuv422_buffer1, yuv422_buffer2;

static void ConvertRGBA8888ToRAW16(const u8* src, u16* dst, int width, int height) {
    for (int y = 0; y < height; ++y) {
        const u8* row = src + y * width * 4;
        u16* outRow = dst + y * width;

        for (int x = 0; x < width; ++x) {
            const u8* px = row + x * 4;

            u16 b = u16(px[1]) << 4;
            u16 g = u16(px[2]) << 4;
            u16 r = u16(px[3]) << 4;

            // BGGR Bayer layout
            // B G
            // G R
            bool evenRow = (y & 1) == 0;
            bool evenCol = (x & 1) == 0;

            if (evenRow && evenCol) {
                outRow[x] = b;
            } else if (evenRow && !evenCol) {
                outRow[x] = g;
            } else if (!evenRow && evenCol) {
                outRow[x] = g;
            } else {
                outRow[x] = r;
            }
        }
    }
}

static void ConvertRGBA8888ToRAW8(const u8* src, u8* dst, int width, int height) {
    for (int y = 0; y < height; ++y) {
        const u8* row = src + y * width * 4;
        u8* outRow = dst + y * width;

        for (int x = 0; x < width; ++x) {
            const u8* px = row + x * 4;

            u8 b = px[1];
            u8 g = px[2];
            u8 r = px[3];

            // BGGR Bayer layout
            // B G
            // G R
            bool evenRow = (y & 1) == 0;
            bool evenCol = (x & 1) == 0;

            if (evenRow && evenCol) {
                outRow[x] = b;
            } else if (evenRow && !evenCol) {
                outRow[x] = g;
            } else if (!evenRow && evenCol) {
                outRow[x] = g;
            } else {
                outRow[x] = r;
            }
        }
    }
}

s32 PS4_SYSV_ABI sceCameraGetFrameData(s32 handle, OrbisCameraFrameData* frame_data) {
    // FAKE_CAMERA_LED_BLOBS_DIAGNOSTIC
    // Feed Astro's PSVR tracker fake stereo camera frames with bright LED-like blobs.
    // Blank frames made the tracker loop forever without reaching sceHmdReprojectionStart.
    static u64 fake_frame = 0;

    static constexpr int kLevels = ORBIS_CAMERA_MAX_FORMAT_LEVEL_NUM;
    static constexpr int kDevices = ORBIS_CAMERA_MAX_DEVICE_NUM;
    static constexpr int kMaxBytes = c_width * c_height * 2;

    static std::array<std::array<u8, kMaxBytes>, kDevices * kLevels> fake_buffers{};

    if (frame_data == nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (handle < 1) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(16));
    fake_frame++;

    std::memset(frame_data, 0, sizeof(*frame_data));
    frame_data->sizeThis = sizeof(*frame_data);
    frame_data->readMode = 1;

    const int widths[kLevels] = {1280, 640, 320, 160};
    const int heights[kLevels] = {800, 400, 200, 100};

    auto fill_yuv422 = [](u8* buf, int w, int h) {
        const int bytes = w * h * 2;
        for (int i = 0; i + 3 < bytes; i += 4) {
            buf[i + 0] = 16;   // Y0 black-ish
            buf[i + 1] = 128;  // U neutral
            buf[i + 2] = 16;   // Y1 black-ish
            buf[i + 3] = 128;  // V neutral
        }
    };

    auto fill_y8 = [](u8* buf, int w, int h) {
        std::memset(buf, 16, w * h);
    };

    auto blob = [](u8* buf, int w, int h, int cx, int cy, int r) {
        for (int y = cy - r; y <= cy + r; y++) {
            if (y < 0 || y >= h) {
                continue;
            }
            for (int x = cx - r; x <= cx + r; x++) {
                if (x < 0 || x >= w) {
                    continue;
                }
                const int dx = x - cx;
                const int dy = y - cy;
                if (dx * dx + dy * dy > r * r) {
                    continue;
                }

                const int px = x & ~1; // YUYV pair alignment
                if (px + 1 >= w) {
                    continue;
                }

                const int idx = (y * w + px) * 2;
                buf[idx + 0] = 235; // Y0 bright
                buf[idx + 1] = 128; // U neutral/white
                buf[idx + 2] = 235; // Y1 bright
                buf[idx + 3] = 128; // V neutral/white
            }
        }
    };

    auto blob_y8 = [](u8* buf, int w, int h, int cx, int cy, int r) {
        for (int y = cy - r; y <= cy + r; y++) {
            if (y < 0 || y >= h) {
                continue;
            }
            for (int x = cx - r; x <= cx + r; x++) {
                if (x < 0 || x >= w) {
                    continue;
                }
                const int dx = x - cx;
                const int dy = y - cy;
                if (dx * dx + dy * dy <= r * r) {
                    buf[y * w + x] = 235;
                }
            }
        }
    };

    for (int dev = 0; dev < kDevices; dev++) {
        frame_data->status[dev] = 1;
        frame_data->meta.frame[dev] = fake_frame;
        frame_data->meta.timestamp[dev] = fake_frame * 16666;
        frame_data->meta.deviceTimestamp[dev] = static_cast<u32>(fake_frame);

        for (int level = 0; level < kLevels; level++) {
            const int w = widths[level];
            const int h = heights[level];
            const auto format = [&] {
                const auto& cfg = dev == 0 ? output_config0 : output_config1;
                switch (level) {
                case 0:
                    return static_cast<u32>(cfg.format.formatLevel0);
                case 1:
                    return static_cast<u32>(cfg.format.formatLevel1);
                case 2:
                    return static_cast<u32>(cfg.format.formatLevel2);
                case 3:
                    return static_cast<u32>(cfg.format.formatLevel3);
                default:
                    return static_cast<u32>(ORBIS_CAMERA_FORMAT_YUV422);
                }
            }();
            const bool y8 = level > 0 && format == ORBIS_CAMERA_SCALE_FORMAT_Y8;
            const int bytes = y8 ? w * h : w * h * 2;
            auto& buf = fake_buffers[dev * kLevels + level];

            if (y8) {
                fill_y8(buf.data(), w, h);
            } else {
                fill_yuv422(buf.data(), w, h);
            }

            const int stereo_shift = dev == 0 ? -w / 32 : w / 32;
            const int cx = w / 2 + stereo_shift;
            const int cy = h / 2;
            const int r = h / 42 > 2 ? h / 42 : 2;

            // Rough PSVR-like constellation: headset front LEDs + controller/lightbar-ish blob.
            if (y8) {
                blob_y8(buf.data(), w, h, cx - w / 8, cy - h / 10, r);
                blob_y8(buf.data(), w, h, cx + w / 8, cy - h / 10, r);
                blob_y8(buf.data(), w, h, cx - w / 14, cy + h / 14, r);
                blob_y8(buf.data(), w, h, cx + w / 14, cy + h / 14, r);
                blob_y8(buf.data(), w, h, cx,          cy,          r + 1);
                blob_y8(buf.data(), w, h, cx,          h * 3 / 4,  r + 2);
            } else {
                blob(buf.data(), w, h, cx - w / 8, cy - h / 10, r);
                blob(buf.data(), w, h, cx + w / 8, cy - h / 10, r);
                blob(buf.data(), w, h, cx - w / 14, cy + h / 14, r);
                blob(buf.data(), w, h, cx + w / 14, cy + h / 14, r);
                blob(buf.data(), w, h, cx,          cy,          r + 1);
                blob(buf.data(), w, h, cx,          h * 3 / 4,  r + 2);
            }

            frame_data->framePosition[dev][level].x = 0;
            frame_data->framePosition[dev][level].y = 0;
            frame_data->framePosition[dev][level].xSize = w;
            frame_data->framePosition[dev][level].ySize = h;

            frame_data->frameSize[dev][level] = bytes;
            frame_data->pFramePointerList[dev][level] = buf.data();
            frame_data->pFramePointerListGarlic[dev][level] = buf.data();

            frame_data->meta.format[dev][level] = format;
        }
    }

    frame_data->meta.metaMode = 1;
    frame_data->meta.vcounter = fake_frame;
    frame_data->meta.acceleration_x = 0.0f;
    frame_data->meta.acceleration_y = 0.0f;
    frame_data->meta.acceleration_z = 1.0f;

    if ((fake_frame % 60) == 0) {
        LOG_INFO(Lib_Camera, "FAKE_CAMERA_LED_BLOBS_DIAGNOSTIC frame={}", fake_frame);
    }

    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraGetGamma(s32 handle, OrbisCameraChannel channel, OrbisCameraGamma* gamma,
                                   void* option) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || channel >= OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0 || gamma == nullptr ||
        option != nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    // Return default parameters
    memset(gamma, 0, sizeof(OrbisCameraGamma));
    gamma->value = 4;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraGetHue(s32 handle, OrbisCameraChannel channel, s32* hue, void* option) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || channel >= OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0 || hue == nullptr ||
        option != nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    *hue = 1;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraGetLensCorrection(s32 handle, OrbisCameraChannel channel, u32* enable,
                                            void* option) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || channel >= OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0 || enable == nullptr ||
        option != nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    *enable = 0;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraGetMmapConnectedCount(u32* count) {
    LOG_ERROR(Lib_Camera, "(STUBBED) called");
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }
    if (count == nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }

    *count = 0;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraGetProductInfo(void* product_info) {
    LOG_DEBUG(Lib_Camera, "(STUBBED) called");
    if (product_info == nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_INIT;
    }

    return OpenXROkOrCameraDisconnected();
}

s32 PS4_SYSV_ABI sceCameraGetRegister() {
    LOG_ERROR(Lib_Camera, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraGetRegistryInfo(void* registry_info) {
    LOG_DEBUG(Lib_Camera, "(STUBBED) called");
    if (registry_info == nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_INIT;
    }

    return OpenXROkOrCameraDisconnected();
}

s32 PS4_SYSV_ABI sceCameraGetSaturation(s32 handle, OrbisCameraChannel channel, u32* saturation,
                                        void* option) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || channel >= OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0 || saturation == nullptr ||
        option != nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    *saturation = 64;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraGetSharpness(s32 handle, OrbisCameraChannel channel, u32* sharpness,
                                       void* option) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || channel >= OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0 || sharpness == nullptr ||
        option != nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    *sharpness = 1;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraGetVrCaptureInfo() {
    LOG_ERROR(Lib_Camera, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraGetWhiteBalance(s32 handle, OrbisCameraChannel channel,
                                          OrbisCameraWhiteBalance* white_balance, void* option) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || channel >= OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0 || white_balance == nullptr ||
        option != nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    // Set default parameters
    white_balance->whiteBalanceControl = 0;
    white_balance->gainRed = 768;
    white_balance->gainBlue = 768;
    white_balance->gainGreen = 512;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraInitializeRegistryCalibData() {
    LOG_ERROR(Lib_Camera, "(STUBBED) called");
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_INIT;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraIsAttached(s32 index) {
    static bool first_log = true;
    if (first_log) {
        LOG_INFO(Lib_Camera, "called");
        first_log = false;
    } else {
        LOG_DEBUG(Lib_Camera, "called");
    }
    if (index != 0) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    // 0 = disconnected, 1 = connected
    return (EmulatorSettings.GetCameraId() == -1 && !Libraries::Hmd::OpenXR::GetState().enabled)
               ? 0
               : 1;
}

s32 PS4_SYSV_ABI sceCameraIsConfigChangeDone() {
    LOG_ERROR(Lib_Camera, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraIsValidFrameData(s32 handle, OrbisCameraFrameData* frame_data) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || frame_data == nullptr || frame_data->sizeThis > 584) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    return 1; // valid
}

s32 PS4_SYSV_ABI sceCameraOpen(Libraries::UserService::OrbisUserServiceUserId user_id, s32 type,
                               s32 index, OrbisCameraOpenParameter* param) {
    LOG_INFO(Lib_Camera, "called");
    if (user_id != Libraries::UserService::ORBIS_USER_SERVICE_USER_ID_SYSTEM || type != 0 ||
        index != 0) {
        LOG_ERROR(Lib_Camera, "ORBIS_CAMERA_ERROR_PARAM");
        return ORBIS_CAMERA_ERROR_PARAM;
    }

    g_library_opened = true;
    return ++g_handles;
}

s32 PS4_SYSV_ABI sceCameraOpenByModuleId() {
    LOG_ERROR(Lib_Camera, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraRemoveAppModuleFocus() {
    LOG_ERROR(Lib_Camera, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraSetAppModuleFocus() {
    LOG_ERROR(Lib_Camera, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraSetAttribute(s32 handle, OrbisCameraAttribute* attribute) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || attribute == nullptr || attribute->sizeThis != sizeof(OrbisCameraAttribute) ||
        attribute->channel > OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        attribute->channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    return OpenXROkOrCameraDisconnected();
}

s32 PS4_SYSV_ABI sceCameraSetAttributeInternal() {
    // Stubbed on real hardware
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraSetAutoExposureGain(s32 handle, OrbisCameraChannel channel, u32 enable,
                                              OrbisCameraAutoExposureGainTarget* option) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || channel > OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (option != nullptr) {
        if (g_firmware_version < Common::ElfInfo::FW_300 ||
            option->sizeThis != sizeof(OrbisCameraAutoExposureGainTarget)) {
            return ORBIS_CAMERA_ERROR_PARAM;
        }
        if (option->target % 2 == 1 || option->target < ORBIS_CAMERA_ATTRIBUTE_AECAGC_TARGET_DEF ||
            option->target > ORBIS_CAMERA_ATTRIBUTE_AECAGC_TARGET_2_0) {
            return ORBIS_CAMERA_ERROR_PARAM;
        }
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    return OpenXROkOrCameraDisconnected();
}

s32 PS4_SYSV_ABI sceCameraSetAutoWhiteBalance(s32 handle, OrbisCameraChannel channel, u32 enable,
                                              void* option) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || channel > OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0 || option != nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    return OpenXROkOrCameraDisconnected();
}

s32 PS4_SYSV_ABI sceCameraSetCalibData() {
    LOG_ERROR(Lib_Camera, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraSetConfig(s32 handle, OrbisCameraConfig* config) {
    LOG_INFO(Lib_Camera, "called");
    if (handle < 1 || config == nullptr || config->sizeThis != sizeof(OrbisCameraConfig)) {
        LOG_ERROR(Lib_Camera, "ORBIS_CAMERA_ERROR_PARAM");
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        LOG_ERROR(Lib_Camera, "ORBIS_CAMERA_ERROR_NOT_OPEN");
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }
    if (EmulatorSettings.GetCameraId() == -1 && !Libraries::Hmd::OpenXR::GetState().enabled) {
        LOG_ERROR(Lib_Camera, "ORBIS_CAMERA_ERROR_NOT_CONNECTED");
        return ORBIS_CAMERA_ERROR_NOT_CONNECTED;
    }

    switch (config->configType) {
    case ORBIS_CAMERA_CONFIG_TYPE1:
    case ORBIS_CAMERA_CONFIG_TYPE2:
    case ORBIS_CAMERA_CONFIG_TYPE3:
    case ORBIS_CAMERA_CONFIG_TYPE4:
        output_config0 = camera_config_types[config->configType - 1][0];
        output_config1 = camera_config_types[config->configType - 1][1];
        break;
    case ORBIS_CAMERA_CONFIG_TYPE5:
        int sdk_ver;
        Libraries::Kernel::sceKernelGetCompiledSdkVersion(&sdk_ver);
        if (sdk_ver < Common::ElfInfo::FW_450) {
            LOG_ERROR(Lib_Camera, "ORBIS_CAMERA_ERROR_UNKNOWN_CONFIG");
            return ORBIS_CAMERA_ERROR_UNKNOWN_CONFIG;
        }
        output_config0 = camera_config_types[config->configType - 1][0];
        output_config1 = camera_config_types[config->configType - 1][1];
        break;
    case ORBIS_CAMERA_CONFIG_EXTENTION:
        output_config0 = config->configExtention[0];
        output_config1 = config->configExtention[1];
        break;
    default:
        LOG_ERROR(Lib_Camera, "Invalid config type {}", std::to_underlying(config->configType));
        return ORBIS_CAMERA_ERROR_PARAM;
    }

    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraSetConfigInternal(s32 handle, OrbisCameraConfig* config) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || config == nullptr || config->sizeThis != sizeof(OrbisCameraConfig)) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    return Libraries::Hmd::OpenXR::GetState().enabled ? sceCameraSetConfig(handle, config)
                                                        : ORBIS_CAMERA_ERROR_NOT_CONNECTED;
}

s32 PS4_SYSV_ABI sceCameraSetContrast(s32 handle, OrbisCameraChannel channel, u32 contrast,
                                      void* option) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || channel > OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0 || option != nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    return OpenXROkOrCameraDisconnected();
}

s32 PS4_SYSV_ABI sceCameraSetDebugStop(u32 debug_stop_enable) {
    LOG_ERROR(Lib_Camera, "(STUBBED) called");
    if (debug_stop_enable > 1) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraSetDefectivePixelCancellation(s32 handle, OrbisCameraChannel channel,
                                                        u32 enable, void* option) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || channel > OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0 || enable > 1 || option != nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    return OpenXROkOrCameraDisconnected();
}

s32 PS4_SYSV_ABI sceCameraSetDefectivePixelCancellationInternal(s32 handle,
                                                                OrbisCameraChannel channel,
                                                                u32 enable, void* option) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || channel > OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0 || enable > 2 || option != nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    return OpenXROkOrCameraDisconnected();
}

s32 PS4_SYSV_ABI sceCameraSetExposureGain(s32 handle, OrbisCameraChannel channel,
                                          OrbisCameraExposureGain* exposure_gain, void* option) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || channel > OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0 || exposure_gain == nullptr ||
        option != nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    return OpenXROkOrCameraDisconnected();
}

s32 PS4_SYSV_ABI sceCameraSetForceActivate() {
    LOG_ERROR(Lib_Camera, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraSetGamma(s32 handle, OrbisCameraChannel channel, OrbisCameraGamma* gamma,
                                   void* option) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || channel > OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0 || gamma == nullptr ||
        option != nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    return OpenXROkOrCameraDisconnected();
}

s32 PS4_SYSV_ABI sceCameraSetHue(s32 handle, OrbisCameraChannel channel, s32 hue, void* option) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || channel > OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0 || option != nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    return OpenXROkOrCameraDisconnected();
}

s32 PS4_SYSV_ABI sceCameraSetLensCorrection(s32 handle, OrbisCameraChannel channel, u32 enable,
                                            void* option) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || channel > OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0 || enable > 1 || option != nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    return OpenXROkOrCameraDisconnected();
}

s32 PS4_SYSV_ABI sceCameraSetLensCorrectionInternal(s32 handle, OrbisCameraChannel channel,
                                                    u32 enable, void* option) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || channel > OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0 || enable > 2 || option != nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    return OpenXROkOrCameraDisconnected();
}

s32 PS4_SYSV_ABI sceCameraSetProcessFocus() {
    LOG_ERROR(Lib_Camera, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraSetProcessFocusByHandle() {
    LOG_ERROR(Lib_Camera, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraSetRegister() {
    LOG_ERROR(Lib_Camera, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraSetSaturation(s32 handle, OrbisCameraChannel channel, u32 saturation,
                                        void* option) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || channel > OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0 || option != nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    return OpenXROkOrCameraDisconnected();
}

s32 PS4_SYSV_ABI sceCameraSetSharpness(s32 handle, OrbisCameraChannel channel, u32 sharpness,
                                       void* option) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || channel > OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0 || option != nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (g_firmware_version >= Common::ElfInfo::FW_350 && sharpness > 10) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    return OpenXROkOrCameraDisconnected();
}

s32 PS4_SYSV_ABI sceCameraSetTrackerMode() {
    LOG_ERROR(Lib_Camera, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraSetUacModeInternal() {
    LOG_ERROR(Lib_Camera, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraSetVideoSync(s32 handle, OrbisCameraVideoSyncParameter* video_sync) {
    LOG_ERROR(Lib_Camera, "(STUBBED) called");
    if (handle < 1 || video_sync == nullptr ||
        video_sync->sizeThis != sizeof(OrbisCameraVideoSyncParameter) ||
        video_sync->videoSyncMode > 1 || video_sync->pModeOption != nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraSetVideoSyncInternal(s32 handle,
                                               OrbisCameraVideoSyncParameter* video_sync) {
    LOG_ERROR(Lib_Camera, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraSetWhiteBalance(s32 handle, OrbisCameraChannel channel,
                                          OrbisCameraWhiteBalance* white_balance, void* option) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || channel > OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_BOTH ||
        channel < OrbisCameraChannel::ORBIS_CAMERA_CHANNEL_0 || white_balance == nullptr ||
        option != nullptr) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    return OpenXROkOrCameraDisconnected();
}

s32 PS4_SYSV_ABI sceCameraStart(s32 handle, OrbisCameraStartParameter* param) {
    LOG_INFO(Lib_Camera, "called");
    if (handle < 1 || param == nullptr || param->sizeThis != sizeof(OrbisCameraStartParameter)) {
        LOG_ERROR(Lib_Camera, "ORBIS_CAMERA_ERROR_PARAM");
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        LOG_ERROR(Lib_Camera, "ORBIS_CAMERA_ERROR_NOT_OPEN");
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }
    if (g_firmware_version >= Common::ElfInfo::FW_250 &&
        (param->formatLevel[0] > 0xf || param->formatLevel[1] > 0xf ||
         (param->formatLevel[0] | param->formatLevel[1]) == 0)) {
        LOG_ERROR(Lib_Camera, "ORBIS_CAMERA_ERROR_FORMAT_UNKNOWN");
        return ORBIS_CAMERA_ERROR_FORMAT_UNKNOWN;
    }

    if (param->formatLevel[0] > 1 || param->formatLevel[1] > 1) {
        LOG_ERROR(Lib_Camera, "Downscaled image retrieval isn't supported yet!");
    }

    if (Libraries::Hmd::OpenXR::GetState().enabled) {
        yuv422_buffer1.assign(c_width * c_height * 2, 0x80);
        yuv422_buffer2.assign(c_width * c_height * 2, 0x80);
        return ORBIS_OK;
    }

    SDL_CameraID* devices = NULL;
    int devcount = 0;
    devices = SDL_GetCameras(&devcount);
    if (devices == NULL) {
        LOG_ERROR(Lib_Camera, "Couldn't enumerate camera devices: {}", SDL_GetError());
        return ORBIS_CAMERA_ERROR_FATAL;
    } else if (devcount == 0) {
        LOG_INFO(Lib_Camera, "No camera devices connected");
        return ORBIS_CAMERA_ERROR_NOT_CONNECTED;
    }
    raw8_buffer1.resize(c_width * c_height);
    raw16_buffer1.resize(c_width * c_height);
    raw8_buffer2.resize(c_width * c_height);
    raw16_buffer2.resize(c_width * c_height);
    SDL_CameraSpec cam_spec{};
    switch (output_config0.format.formatLevel0) {
    case ORBIS_CAMERA_FORMAT_YUV422:
        cam_spec.format = SDL_PIXELFORMAT_YUY2;
        break;
    case ORBIS_CAMERA_FORMAT_RAW8:
        cam_spec.format = SDL_PIXELFORMAT_RGBA8888; // to be swizzled
        break;
    case ORBIS_CAMERA_FORMAT_RAW16:
        cam_spec.format = SDL_PIXELFORMAT_RGBA8888; // to be swizzled
        break;

    default:
        LOG_ERROR(Lib_Camera, "Invalid format {}",
                  std::to_underlying(output_config0.format.formatLevel0));
        break;
    }
    cam_spec.height = c_height;
    cam_spec.width = c_width;
    cam_spec.framerate_numerator = 60;
    cam_spec.framerate_denominator = 1;
    sdl_camera = SDL_OpenCamera(devices[EmulatorSettings.GetCameraId()], &cam_spec);
    LOG_INFO(Lib_Camera, "SDL backend in use: {}", SDL_GetCurrentCameraDriver());
    char const* camera_name = SDL_GetCameraName(devices[EmulatorSettings.GetCameraId()]);
    if (camera_name)
        LOG_INFO(Lib_Camera, "SDL camera name: {}", camera_name);
    SDL_CameraSpec spec;
    SDL_GetCameraFormat(sdl_camera, &spec);
    LOG_INFO(Lib_Camera, "SDL camera format: {:#x}", std::to_underlying(spec.format));
    LOG_INFO(Lib_Camera, "SDL camera framerate: {}",
             (float)spec.framerate_numerator / (float)spec.framerate_denominator);
    LOG_INFO(Lib_Camera, "SDL camera dimensions: {}x{}", spec.width, spec.height);

    SDL_free(devices);

    // "warm up" the device, as recommended by SDL
    u64 timestamp;
    SDL_Surface* frame = nullptr;
    frame = SDL_AcquireCameraFrame(sdl_camera, &timestamp);
    if (!frame) {
        for (int i = 0; i < 1000; i++) {
            frame = SDL_AcquireCameraFrame(sdl_camera, &timestamp);
            if (frame) {
                SDL_ReleaseCameraFrame(sdl_camera, frame);
                break;
            }
            std::this_thread::sleep_for(std::chrono::nanoseconds(10));
        }
    }

    if (!sdl_camera) {
        LOG_ERROR(Lib_Camera, "Failed to open camera: {}", SDL_GetError());
        return ORBIS_CAMERA_ERROR_FATAL;
    }

    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraStartByHandle(s32 handle, OrbisCameraStartParameter* param) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1 || param == nullptr || param->sizeThis != sizeof(OrbisCameraStartParameter)) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraStop(s32 handle) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceCameraStopByHandle(s32 handle) {
    LOG_DEBUG(Lib_Camera, "called");
    if (handle < 1) {
        return ORBIS_CAMERA_ERROR_PARAM;
    }
    if (!g_library_opened) {
        return ORBIS_CAMERA_ERROR_NOT_OPEN;
    }

    return ORBIS_OK;
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    Libraries::Kernel::sceKernelGetCompiledSdkVersion(&g_firmware_version);

    LIB_FUNCTION("QhjrPkRPUZQ", "libSceCamera", 1, "libSceCamera", sceCameraAccGetData);
    LIB_FUNCTION("UFonL7xopFM", "libSceCamera", 1, "libSceCamera", sceCameraAudioClose);
    LIB_FUNCTION("fkZE7Hup2ro", "libSceCamera", 1, "libSceCamera", sceCameraAudioGetData);
    LIB_FUNCTION("hftC5A1C8OQ", "libSceCamera", 1, "libSceCamera", sceCameraAudioGetData2);
    LIB_FUNCTION("DhqqFiBU+6g", "libSceCamera", 1, "libSceCamera", sceCameraAudioOpen);
    LIB_FUNCTION("wyU98EXAYxU", "libSceCamera", 1, "libSceCamera", sceCameraAudioReset);
    LIB_FUNCTION("Y0pCDajzkVQ", "libSceCamera", 1, "libSceCamera", sceCameraChangeAppModuleState);
    LIB_FUNCTION("OMS9LlcrvBo", "libSceCamera", 1, "libSceCamera", sceCameraClose);
    LIB_FUNCTION("ztqH5qNTpTk", "libSceCamera", 1, "libSceCamera", sceCameraCloseByHandle);
    LIB_FUNCTION("nBH6i2s4Glc", "libSceCamera", 1, "libSceCamera", sceCameraDeviceOpen);
    LIB_FUNCTION("0btIPD5hg5A", "libSceCamera", 1, "libSceCamera", sceCameraGetAttribute);
    LIB_FUNCTION("oEi6vM-3E2c", "libSceCamera", 1, "libSceCamera", sceCameraGetAutoExposureGain);
    LIB_FUNCTION("qTPRMh4eY60", "libSceCamera", 1, "libSceCamera", sceCameraGetAutoWhiteBalance);
    LIB_FUNCTION("hHA1frlMxYE", "libSceCamera", 1, "libSceCamera", sceCameraGetCalibData);
    LIB_FUNCTION("5Oie5RArfWs", "libSceCamera", 1, "libSceCamera", sceCameraGetCalibDataFromDevice);
    LIB_FUNCTION("RHYJ7GKOSMg", "libSceCamera", 1, "libSceCamera", sceCameraGetCalibrationData);
    LIB_FUNCTION("ZaqmGEtYuL0", "libSceCamera", 1, "libSceCamera", sceCameraGetConfig);
    LIB_FUNCTION("a5xFueMZIMs", "libSceCamera", 1, "libSceCamera", sceCameraGetContrast);
    LIB_FUNCTION("tslCukqFE+E", "libSceCamera", 1, "libSceCamera",
                 sceCameraGetDefectivePixelCancellation);
    LIB_FUNCTION("DSOLCrc3Kh8", "libSceCamera", 1, "libSceCamera", sceCameraGetDeviceConfig);
    LIB_FUNCTION("n+rFeP1XXyM", "libSceCamera", 1, "libSceCamera",
                 sceCameraGetDeviceConfigWithoutHandle);
    LIB_FUNCTION("jTJCdyv9GLU", "libSceCamera", 1, "libSceCamera", sceCameraGetDeviceID);
    LIB_FUNCTION("-H3UwGQvNZI", "libSceCamera", 1, "libSceCamera", sceCameraGetDeviceIDWithoutOpen);
    LIB_FUNCTION("WZpxnSAM-ds", "libSceCamera", 1, "libSceCamera", sceCameraGetDeviceInfo);
    LIB_FUNCTION("ObIste7hqdk", "libSceCamera", 1, "libSceCamera", sceCameraGetExposureGain);
    LIB_FUNCTION("mxgMmR+1Kr0", "libSceCamera", 1, "libSceCamera", sceCameraGetFrameData);
    LIB_FUNCTION("WVox2rwGuSc", "libSceCamera", 1, "libSceCamera", sceCameraGetGamma);
    LIB_FUNCTION("zrIUDKZx0iE", "libSceCamera", 1, "libSceCamera", sceCameraGetHue);
    LIB_FUNCTION("XqYRHc4aw3w", "libSceCamera", 1, "libSceCamera", sceCameraGetLensCorrection);
    LIB_FUNCTION("B260o9pSzM8", "libSceCamera", 1, "libSceCamera", sceCameraGetMmapConnectedCount);
    LIB_FUNCTION("ULxbwqiYYuU", "libSceCamera", 1, "libSceCamera", sceCameraGetProductInfo);
    LIB_FUNCTION("olojYZKYiYs", "libSceCamera", 1, "libSceCamera", sceCameraGetRegister);
    LIB_FUNCTION("hawKak+Auw4", "libSceCamera", 1, "libSceCamera", sceCameraGetRegistryInfo);
    LIB_FUNCTION("RTDOsWWqdME", "libSceCamera", 1, "libSceCamera", sceCameraGetSaturation);
    LIB_FUNCTION("c6Fp9M1EXXc", "libSceCamera", 1, "libSceCamera", sceCameraGetSharpness);
    LIB_FUNCTION("IAz2HgZQWzE", "libSceCamera", 1, "libSceCamera", sceCameraGetVrCaptureInfo);
    LIB_FUNCTION("HX5524E5tMY", "libSceCamera", 1, "libSceCamera", sceCameraGetWhiteBalance);
    LIB_FUNCTION("0wnf2a60FqI", "libSceCamera", 1, "libSceCamera",
                 sceCameraInitializeRegistryCalibData);
    LIB_FUNCTION("p6n3Npi3YY4", "libSceCamera", 1, "libSceCamera", sceCameraIsAttached);
    LIB_FUNCTION("wQfd7kfRZvo", "libSceCamera", 1, "libSceCamera", sceCameraIsConfigChangeDone);
    LIB_FUNCTION("U3BVwQl2R5Q", "libSceCamera", 1, "libSceCamera", sceCameraIsValidFrameData);
    LIB_FUNCTION("BHn83xrF92E", "libSceCamera", 1, "libSceCamera", sceCameraOpen);
    LIB_FUNCTION("eTywOSWsEiI", "libSceCamera", 1, "libSceCamera", sceCameraOpenByModuleId);
    LIB_FUNCTION("py8p6kZcHmA", "libSceCamera", 1, "libSceCamera", sceCameraRemoveAppModuleFocus);
    LIB_FUNCTION("j5isFVIlZLk", "libSceCamera", 1, "libSceCamera", sceCameraSetAppModuleFocus);
    LIB_FUNCTION("doPlf33ab-U", "libSceCamera", 1, "libSceCamera", sceCameraSetAttribute);
    LIB_FUNCTION("96F7zp1Xo+k", "libSceCamera", 1, "libSceCamera", sceCameraSetAttributeInternal);
    LIB_FUNCTION("yfSdswDaElo", "libSceCamera", 1, "libSceCamera", sceCameraSetAutoExposureGain);
    LIB_FUNCTION("zIKL4kZleuc", "libSceCamera", 1, "libSceCamera", sceCameraSetAutoWhiteBalance);
    LIB_FUNCTION("LEMk5cTHKEA", "libSceCamera", 1, "libSceCamera", sceCameraSetCalibData);
    LIB_FUNCTION("VQ+5kAqsE2Q", "libSceCamera", 1, "libSceCamera", sceCameraSetConfig);
    LIB_FUNCTION("9+SNhbctk64", "libSceCamera", 1, "libSceCamera", sceCameraSetConfigInternal);
    LIB_FUNCTION("3i5MEzrC1pg", "libSceCamera", 1, "libSceCamera", sceCameraSetContrast);
    LIB_FUNCTION("vejouEusC7g", "libSceCamera", 1, "libSceCamera", sceCameraSetDebugStop);
    LIB_FUNCTION("jMv40y2A23g", "libSceCamera", 1, "libSceCamera",
                 sceCameraSetDefectivePixelCancellation);
    LIB_FUNCTION("vER3cIMBHqI", "libSceCamera", 1, "libSceCamera",
                 sceCameraSetDefectivePixelCancellationInternal);
    LIB_FUNCTION("wgBMXJJA6K4", "libSceCamera", 1, "libSceCamera", sceCameraSetExposureGain);
    LIB_FUNCTION("jeTpU0MqKU0", "libSceCamera", 1, "libSceCamera", sceCameraSetForceActivate);
    LIB_FUNCTION("lhEIsHzB8r4", "libSceCamera", 1, "libSceCamera", sceCameraSetGamma);
    LIB_FUNCTION("QI8GVJUy2ZY", "libSceCamera", 1, "libSceCamera", sceCameraSetHue);
    LIB_FUNCTION("K7W7H4ZRwbc", "libSceCamera", 1, "libSceCamera", sceCameraSetLensCorrection);
    LIB_FUNCTION("eHa3vhGu2rQ", "libSceCamera", 1, "libSceCamera",
                 sceCameraSetLensCorrectionInternal);
    LIB_FUNCTION("lS0tM6n+Q5E", "libSceCamera", 1, "libSceCamera", sceCameraSetProcessFocus);
    LIB_FUNCTION("NVITuK83Z7o", "libSceCamera", 1, "libSceCamera",
                 sceCameraSetProcessFocusByHandle);
    LIB_FUNCTION("8MjO05qk5hA", "libSceCamera", 1, "libSceCamera", sceCameraSetRegister);
    LIB_FUNCTION("bSKEi2PzzXI", "libSceCamera", 1, "libSceCamera", sceCameraSetSaturation);
    LIB_FUNCTION("P-7MVfzvpsM", "libSceCamera", 1, "libSceCamera", sceCameraSetSharpness);
    LIB_FUNCTION("3VJOpzKoIeM", "libSceCamera", 1, "libSceCamera", sceCameraSetTrackerMode);
    LIB_FUNCTION("nnR7KAIDPv8", "libSceCamera", 1, "libSceCamera", sceCameraSetUacModeInternal);
    LIB_FUNCTION("wpeyFwJ+UEI", "libSceCamera", 1, "libSceCamera", sceCameraSetVideoSync);
    LIB_FUNCTION("8WtmqmE4edw", "libSceCamera", 1, "libSceCamera", sceCameraSetVideoSyncInternal);
    LIB_FUNCTION("k3zPIcgFNv0", "libSceCamera", 1, "libSceCamera", sceCameraSetWhiteBalance);
    LIB_FUNCTION("9EpRYMy7rHU", "libSceCamera", 1, "libSceCamera", sceCameraStart);
    LIB_FUNCTION("cLxF1QtHch0", "libSceCamera", 1, "libSceCamera", sceCameraStartByHandle);
    LIB_FUNCTION("2G2C0nmd++M", "libSceCamera", 1, "libSceCamera", sceCameraStop);
    LIB_FUNCTION("+X1Kgnn3bzg", "libSceCamera", 1, "libSceCamera", sceCameraStopByHandle);
};

} // namespace Libraries::Camera
