// SPDX-FileCopyrightText: Copyright 2026 shadVR contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#include "core/libraries/hmd/openxr_bridge.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <vector>

#ifdef SHADVR_ENABLE_OPENXR
#include <openxr/openxr.h>
#endif

#include "common/logging/log.h"

namespace Libraries::Hmd::OpenXR {
namespace {

std::mutex g_mutex;
bool g_initialized = false;
State g_state{};
std::chrono::steady_clock::time_point g_next_retry{};

constexpr auto RetryDelay = std::chrono::seconds(2);

bool EnvEnabled() {
    const char* value = std::getenv("SHADVR_OPENXR");
    if (value == nullptr) {
        return false;
    }
    return value[0] == '1' || value[0] == 't' || value[0] == 'T' || value[0] == 'y' ||
           value[0] == 'Y';
}

#ifdef SHADVR_ENABLE_OPENXR
XrInstance g_instance = XR_NULL_HANDLE;
XrSystemId g_system = XR_NULL_SYSTEM_ID;

void CleanupLocked() {
    if (g_instance != XR_NULL_HANDLE) {
        xrDestroyInstance(g_instance);
        g_instance = XR_NULL_HANDLE;
        g_system = XR_NULL_SYSTEM_ID;
    }
}

bool XrSucceeded(XrResult result, const char* call) {
    if (XR_SUCCEEDED(result)) {
        return true;
    }
    LOG_WARNING(Lib_Hmd, "OpenXR {} failed with result {}", call, static_cast<s32>(result));
    return false;
}
#endif

} // namespace

bool IsEnabled() {
    return EnvEnabled();
}

bool Initialize() {
    std::scoped_lock lock{g_mutex};
    if (g_initialized && g_state.available) {
        return g_state.available;
    }

    const bool was_enabled = g_state.enabled;
    g_state = State{};
    g_state.enabled = EnvEnabled();
    if (!g_state.enabled) {
        g_initialized = false;
        return false;
    }

    const auto now = std::chrono::steady_clock::now();
    if (now < g_next_retry) {
        return false;
    }

#ifndef SHADVR_ENABLE_OPENXR
    if (!was_enabled) {
        LOG_WARNING(Lib_Hmd, "SHADVR_OPENXR is set, but this build was compiled without OpenXR");
    }
    return false;
#else
    CleanupLocked();

    XrInstanceCreateInfo create_info{XR_TYPE_INSTANCE_CREATE_INFO};
    std::copy_n("shadVR", 7, create_info.applicationInfo.applicationName);
    create_info.applicationInfo.applicationVersion = 1;
    std::copy_n("shadPS4", 8, create_info.applicationInfo.engineName);
    create_info.applicationInfo.engineVersion = 1;
    create_info.applicationInfo.apiVersion = XR_API_VERSION_1_0;

    if (!XrSucceeded(xrCreateInstance(&create_info, &g_instance), "xrCreateInstance")) {
        g_initialized = false;
        g_next_retry = now + RetryDelay;
        return false;
    }
    g_initialized = true;

    XrSystemGetInfo system_info{XR_TYPE_SYSTEM_GET_INFO};
    system_info.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    if (!XrSucceeded(xrGetSystem(g_instance, &system_info, &g_system), "xrGetSystem")) {
        CleanupLocked();
        g_initialized = false;
        g_next_retry = now + RetryDelay;
        return false;
    }

    u32 view_count = 0;
    const XrResult count_result = xrEnumerateViewConfigurationViews(
        g_instance, g_system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &view_count, nullptr);
    if (XR_SUCCEEDED(count_result) && view_count > 0) {
        std::vector<XrViewConfigurationView> views(
            view_count, XrViewConfigurationView{XR_TYPE_VIEW_CONFIGURATION_VIEW});
        if (XrSucceeded(xrEnumerateViewConfigurationViews(
                            g_instance, g_system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                            view_count, &view_count, views.data()),
                        "xrEnumerateViewConfigurationViews")) {
            g_state.recommended_width = views[0].recommendedImageRectWidth;
            g_state.recommended_height = views[0].recommendedImageRectHeight;
        }
    }

    XrSystemProperties properties{XR_TYPE_SYSTEM_PROPERTIES};
    if (XrSucceeded(xrGetSystemProperties(g_instance, g_system, &properties),
                    "xrGetSystemProperties")) {
        LOG_INFO(Lib_Hmd, "OpenXR runtime detected HMD: {}", properties.systemName);
    }

    g_state.available = true;
    g_next_retry = {};
    return true;
#endif
}

void Shutdown() {
    std::scoped_lock lock{g_mutex};
#ifdef SHADVR_ENABLE_OPENXR
    CleanupLocked();
#endif
    g_initialized = false;
    g_state = {};
}

State GetState() {
    bool should_initialize = false;
    {
        std::scoped_lock lock{g_mutex};
        should_initialize = EnvEnabled() && !g_state.available;
    }
    if (should_initialize) {
        Initialize();
    }
    std::scoped_lock lock{g_mutex};
    return g_state;
}

} // namespace Libraries::Hmd::OpenXR
