// SPDX-FileCopyrightText: Copyright 2026 shadVR contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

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

} // namespace Libraries::Hmd::OpenXR
