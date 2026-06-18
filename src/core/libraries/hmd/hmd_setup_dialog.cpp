// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/assert.h"
#include "common/logging/log.h"
#include "core/libraries/error_codes.h"
#include "core/libraries/hmd/hmd_setup_dialog.h"
#include "core/libraries/libs.h"
#include "core/libraries/system/commondialog.h"
#include "magic_enum/magic_enum.hpp"

namespace Libraries::HmdSetupDialog {

static auto g_status = Libraries::CommonDialog::Status::NONE;

s32 PS4_SYSV_ABI sceHmdSetupDialogInitialize() {
    LOG_INFO(Lib_HmdSetupDialog, "Initialize called status={}",
             magic_enum::enum_name(g_status));
    if (g_status != Libraries::CommonDialog::Status::NONE) {
        return static_cast<s32>(Libraries::CommonDialog::Error::ALREADY_INITIALIZED);
    }
    if (!Libraries::CommonDialog::g_isInitialized) {
        return static_cast<s32>(Libraries::CommonDialog::Error::NOT_SYSTEM_INITIALIZED);
    }
    if (Libraries::CommonDialog::g_isUsed) {
        return static_cast<s32>(Libraries::CommonDialog::Error::BUSY);
    }
    g_status = Libraries::CommonDialog::Status::INITIALIZED;
    Libraries::CommonDialog::g_isUsed = true;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdSetupDialogClose() {
    LOG_INFO(Lib_HmdSetupDialog, "Close called status={}", magic_enum::enum_name(g_status));
    if (g_status != Libraries::CommonDialog::Status::RUNNING &&
        g_status != Libraries::CommonDialog::Status::FINISHED) {
        return static_cast<s32>(Libraries::CommonDialog::Error::NOT_RUNNING);
    }
    g_status = Libraries::CommonDialog::Status::FINISHED;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdSetupDialogOpen(const OrbisHmdSetupDialogParam* param) {
    LOG_INFO(Lib_HmdSetupDialog, "called param = {}, status = {}",
             static_cast<const void*>(param), magic_enum::enum_name(g_status));
    if (g_status != Libraries::CommonDialog::Status::INITIALIZED &&
        g_status != Libraries::CommonDialog::Status::FINISHED) {
        return static_cast<s32>(Libraries::CommonDialog::Error::INVALID_STATE);
    }
    if (param == nullptr) {
        return static_cast<s32>(Libraries::CommonDialog::Error::ARG_NULL);
    }
    // On real hardware, a dialog would show up telling the user to connect a PSVR headset.
    g_status = Libraries::CommonDialog::Status::FINISHED;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdSetupDialogGetResult(OrbisHmdSetupDialogResult* result) {
    LOG_INFO(Lib_HmdSetupDialog, "GetResult called status={}", magic_enum::enum_name(g_status));
    if (result == nullptr) {
        return static_cast<s32>(Libraries::CommonDialog::Error::ARG_NULL);
    }
    if (g_status != Libraries::CommonDialog::Status::FINISHED) {
        return static_cast<s32>(Libraries::CommonDialog::Error::NOT_FINISHED);
    }
    std::memset(result, 0, sizeof(OrbisHmdSetupDialogResult));
    // Simulates behavior of user pressing circle to cancel the dialog.
    // Result::OK would mean a headset was connected.
    result->result = Libraries::CommonDialog::Result::OK;
    return ORBIS_OK;
}

Libraries::CommonDialog::Status PS4_SYSV_ABI sceHmdSetupDialogUpdateStatus() {
    LOG_INFO(Lib_HmdSetupDialog, "UpdateStatus called status={}",
             magic_enum::enum_name(g_status));
    if (g_status == Libraries::CommonDialog::Status::RUNNING) {
        g_status = Libraries::CommonDialog::Status::FINISHED;
    }
    return g_status;
}

Libraries::CommonDialog::Status PS4_SYSV_ABI sceHmdSetupDialogGetStatus() {
    LOG_INFO(Lib_HmdSetupDialog, "GetStatus called status={}", magic_enum::enum_name(g_status));
    return g_status;
}

s32 PS4_SYSV_ABI sceHmdSetupDialogTerminate() {
    LOG_INFO(Lib_HmdSetupDialog, "Terminate called status={}",
             magic_enum::enum_name(g_status));
    if (g_status == Libraries::CommonDialog::Status::RUNNING) {
        sceHmdSetupDialogClose();
    }
    if (g_status == Libraries::CommonDialog::Status::NONE) {
        return static_cast<s32>(Libraries::CommonDialog::Error::NOT_INITIALIZED);
    }
    g_status = Libraries::CommonDialog::Status::NONE;
    Libraries::CommonDialog::g_isUsed = false;
    return ORBIS_OK;
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("nmHzU4Gh0xs", "libSceHmdSetupDialog", 1, "libSceHmdSetupDialog",
                 sceHmdSetupDialogClose);
    LIB_FUNCTION("6lVRHMV5LY0", "libSceHmdSetupDialog", 1, "libSceHmdSetupDialog",
                 sceHmdSetupDialogGetResult);
    LIB_FUNCTION("J9eBpW1udl4", "libSceHmdSetupDialog", 1, "libSceHmdSetupDialog",
                 sceHmdSetupDialogGetStatus);
    LIB_FUNCTION("NB1Y2kA2jCY", "libSceHmdSetupDialog", 1, "libSceHmdSetupDialog",
                 sceHmdSetupDialogInitialize);
    LIB_FUNCTION("NNgiV4T+akU", "libSceHmdSetupDialog", 1, "libSceHmdSetupDialog",
                 sceHmdSetupDialogOpen);
    LIB_FUNCTION("+z4OJmFreZc", "libSceHmdSetupDialog", 1, "libSceHmdSetupDialog",
                 sceHmdSetupDialogTerminate);
    LIB_FUNCTION("Ud7j3+RDIBg", "libSceHmdSetupDialog", 1, "libSceHmdSetupDialog",
                 sceHmdSetupDialogUpdateStatus);
};

} // namespace Libraries::HmdSetupDialog
