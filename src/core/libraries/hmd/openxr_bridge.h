// SPDX-FileCopyrightText: Copyright 2026 shadVR contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <mutex>
#include <string>
#include <vector>


#include "common/types.h"

namespace Libraries::Hmd::OpenXR {

struct Pose {
    float position_x = 0.0f;
    float position_y = 0.0f;
    float position_z = 0.0f;
    float orientation_x = 0.0f;
    float orientation_y = 0.0f;
    float orientation_z = 0.0f;
    float orientation_w = 1.0f;
};

struct State {
    bool enabled = false;
    bool available = false;
    bool session_ready = false;
    bool session_running = false;
    u32 recommended_width = 960;
    u32 recommended_height = 1080;
    Pose head_pose{};
    Pose left_eye_pose{-0.0315f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    Pose right_eye_pose{0.0315f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
};

bool IsEnabled();
bool Initialize();
void Shutdown();
State GetState();

// These must be queried before the Vulkan instance/device are created.
std::vector<std::string> GetRequiredVulkanInstanceExtensions();
std::vector<std::string> GetRequiredVulkanDeviceExtensions();

// Attaches OpenXR to shadPS4's already-created Vulkan objects. queue_submit_mutex must be the
// mutex used by the rest of the renderer whenever it submits work to queue.
bool AttachVulkan(void* instance, void* physical_device, void* device, void* queue,
                  u32 queue_family_index, u32 queue_index, std::mutex* queue_submit_mutex);
void DetachVulkan();

// Caches the latest completed presenter image for the dedicated OpenXR frame loop to mirror into
// both eyes. source_image must be a VkImage owned by the same device/queue passed to AttachVulkan.
void PumpFrame(void* source_image, u32 source_width, u32 source_height, u32 source_format);

} // namespace Libraries::Hmd::OpenXR
