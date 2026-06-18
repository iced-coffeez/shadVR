// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/logging/log.h"
#include "core/libraries/error_codes.h"
#include "core/libraries/hmd/hmd.h"
#include "core/libraries/hmd/hmd_error.h"
#include "core/libraries/kernel/equeue.h"
#include "core/libraries/libs.h"

#include <array>
#include <atomic>
#include <cstring>

namespace Libraries::Hmd {

namespace {

struct ReprojectionUserEvent {
    Kernel::OrbisKernelEqueue eq = 0;
    s32 id = 0;
    bool registered = false;
};

ReprojectionUserEvent start_event;
ReprojectionUserEvent end_event;
std::atomic<u32> reprojection_start_log_count{0};

void RegisterUserEvent(ReprojectionUserEvent& event, Kernel::OrbisKernelEqueue eq, s32 id,
                       const char* name) {
    event = {
        .eq = eq,
        .id = id,
        .registered = true,
    };

    auto* equeue = Kernel::GetEqueue(eq);
    if (equeue == nullptr) {
        LOG_WARNING(Lib_Hmd, "{}: invalid equeue = {}, id = {}", name, eq, id);
        return;
    }

    Kernel::EqueueEvent kernel_event{};
    kernel_event.event.ident = id;
    kernel_event.event.filter = Kernel::OrbisKernelEvent::Filter::User;
    kernel_event.event.flags = Kernel::OrbisKernelEvent::Flags::Add |
                               Kernel::OrbisKernelEvent::Flags::Clear;
    kernel_event.event.udata = nullptr;
    kernel_event.event.fflags = 0;
    kernel_event.event.data = 0;
    equeue->AddEvent(kernel_event);

    LOG_INFO(Lib_Hmd, "{}: equeue = {}, id = {}", name, eq, id);
}

void TriggerUserEvent(const ReprojectionUserEvent& event, const char* name) {
    if (!event.registered) {
        return;
    }

    auto* equeue = Kernel::GetEqueue(event.eq);
    if (equeue == nullptr) {
        return;
    }

    if (!equeue->TriggerEvent(event.id, Kernel::OrbisKernelEvent::Filter::User, nullptr)) {
        LOG_WARNING(Lib_Hmd, "{}: failed to trigger equeue = {}, id = {}", name, event.eq,
                    event.id);
    }
}

void LogRawReprojectionArgs(const char* name, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4,
                            u64 a5) {
    LOG_INFO(Lib_Hmd,
             "{} raw args: a0={:#018x}, a1={:#018x}, a2={:#018x}, a3={:#018x}, "
             "a4={:#018x}, a5={:#018x}",
             name, a0, a1, a2, a3, a4, a5);
}

void LogAstroReprojectionStart(const u64* eye_data, const void* frame_info, u64 frame_index,
                               u64 flags) {
    const u32 log_index =
        reprojection_start_log_count.fetch_add(1, std::memory_order_relaxed);
    if (log_index >= 16) {
        return;
    }

    std::array<u64, 2> eyes{};
    if (eye_data != nullptr) {
        std::memcpy(eyes.data(), eye_data, sizeof(eyes));
    }

    u64 field_00 = 0;
    u32 field_08 = 0;
    std::array<float, 4> field_0c{};
    u64 field_20 = 0;
    u64 field_28 = 0;
    u32 field_30 = 0;
    if (frame_info != nullptr) {
        const auto* bytes = static_cast<const u8*>(frame_info);
        std::memcpy(&field_00, bytes + 0x00, sizeof(field_00));
        std::memcpy(&field_08, bytes + 0x08, sizeof(field_08));
        std::memcpy(field_0c.data(), bytes + 0x0c, sizeof(field_0c));
        std::memcpy(&field_20, bytes + 0x20, sizeof(field_20));
        std::memcpy(&field_28, bytes + 0x28, sizeof(field_28));
        std::memcpy(&field_30, bytes + 0x30, sizeof(field_30));
    }

    LOG_INFO(Lib_Hmd,
             "sceHmdReprojectionStart decoded: call={}, eyeData={}, frameInfo={}, "
             "frameIndex={}, flags={:#x}, eye0={:#018x}, eye1={:#018x}",
             log_index, fmt::ptr(eye_data), fmt::ptr(frame_info), frame_index, flags, eyes[0],
             eyes[1]);
    LOG_INFO(Lib_Hmd,
             "sceHmdReprojectionStart frameInfo: field00={:#018x}, field08={:#010x}, "
             "field0c=[{:.6f}, {:.6f}, {:.6f}, {:.6f}], field20={:#018x}, "
             "field28={:#018x}, field30={}",
             field_00, field_08, field_0c[0], field_0c[1], field_0c[2], field_0c[3], field_20,
             field_28, field_30);

    for (u32 eye = 0; eye < eyes.size(); ++eye) {
        if (eyes[eye] == 0) {
            continue;
        }

        std::array<u64, 8> words{};
        std::memcpy(words.data(), reinterpret_cast<const void*>(eyes[eye]), sizeof(words));
        LOG_INFO(Lib_Hmd,
                 "sceHmdReprojectionStart eye{} data: "
                 "[{:#018x}, {:#018x}, {:#018x}, {:#018x}, {:#018x}, {:#018x}, "
                 "{:#018x}, {:#018x}]",
                 eye, words[0], words[1], words[2], words[3], words[4], words[5], words[6],
                 words[7]);
    }
}

} // namespace

s32 PS4_SYSV_ABI sceHmdReprojectionStartMultilayer(
    u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5) {
    LogRawReprojectionArgs("sceHmdReprojectionStartMultilayer", a0, a1, a2, a3, a4, a5);
    TriggerUserEvent(start_event, "sceHmdReprojectionStartMultilayer/start");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionAddDisplayBuffer(
    u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5) {
    LOG_INFO(Lib_Hmd,
             "sceHmdReprojectionAddDisplayBuffer raw args: "
             "a0={:#018x}, a1={:#018x}, a2={:#018x}, a3={:#018x}, "
             "a4={:#018x}, a5={:#018x}",
             a0, a1, a2, a3, a4, a5);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionClearUserEventEnd() {
    LOG_ERROR(Lib_Hmd, "(STUBBED) called");
    end_event = {};
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionClearUserEventStart() {
    LOG_ERROR(Lib_Hmd, "(STUBBED) called");
    start_event = {};
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionDebugGetLastInfo() {
    LOG_ERROR(Lib_Hmd, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionDebugGetLastInfoMultilayer() {
    LOG_ERROR(Lib_Hmd, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionFinalize() {
    LOG_ERROR(Lib_Hmd, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionFinalizeCapture() {
    LOG_ERROR(Lib_Hmd, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionInitialize() {
    LOG_ERROR(Lib_Hmd, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionInitializeCapture() {
    LOG_ERROR(Lib_Hmd, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionQueryGarlicBuffAlign() {
    return 0x100;
}

s32 PS4_SYSV_ABI sceHmdReprojectionQueryGarlicBuffSize() {
    return 0x100000;
}

s32 PS4_SYSV_ABI sceHmdReprojectionQueryOnionBuffAlign() {
    return 0x100;
}

s32 PS4_SYSV_ABI sceHmdReprojectionQueryOnionBuffSize() {
    return 0x810;
}

s32 PS4_SYSV_ABI sceHmdReprojectionSetCallback() {
    LOG_ERROR(Lib_Hmd, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionSetDisplayBuffers(u32 a0, u32 a1, u32 a2, u32 a3) {
    LOG_INFO(Lib_Hmd,
             "sceHmdReprojectionSetDisplayBuffers: buffers=[{}, {}, {}, {}]", a0, a1, a2,
             a3);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionSetOutputMinColor() {
    LOG_ERROR(Lib_Hmd, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionSetUserEventEnd(Kernel::OrbisKernelEqueue eq, s32 id) {
    RegisterUserEvent(end_event, eq, id, "sceHmdReprojectionSetUserEventEnd");
    TriggerUserEvent(end_event, "sceHmdReprojectionSetUserEventEnd/bootstrap-end");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionSetUserEventStart(Kernel::OrbisKernelEqueue eq, s32 id) {
    RegisterUserEvent(start_event, eq, id, "sceHmdReprojectionSetUserEventStart");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionStart(const u64* eye_data, const void* frame_info,
                                            u64 frame_index, u64 flags) {
    LogAstroReprojectionStart(eye_data, frame_info, frame_index, flags);
    TriggerUserEvent(start_event, "sceHmdReprojectionStart/start");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionStart2dVr(
    u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5) {
    LogRawReprojectionArgs("sceHmdReprojectionStart2dVr", a0, a1, a2, a3, a4, a5);
    TriggerUserEvent(start_event, "sceHmdReprojectionStart2dVr/start");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionStartCapture() {
    LOG_ERROR(Lib_Hmd, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionStartLiveCapture() {
    LOG_ERROR(Lib_Hmd, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionStartMultilayer2(
    u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5) {
    LogRawReprojectionArgs("sceHmdReprojectionStartMultilayer2", a0, a1, a2, a3, a4, a5);
    TriggerUserEvent(start_event, "sceHmdReprojectionStartMultilayer2/start");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionStartWideNear(
    u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5) {
    LogRawReprojectionArgs("sceHmdReprojectionStartWideNear", a0, a1, a2, a3, a4, a5);
    TriggerUserEvent(start_event, "sceHmdReprojectionStartWideNear/start");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionStartWideNearWithOverlay(
    u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5) {
    LogRawReprojectionArgs("sceHmdReprojectionStartWideNearWithOverlay", a0, a1, a2, a3, a4,
                           a5);
    TriggerUserEvent(start_event, "sceHmdReprojectionStartWideNearWithOverlay/start");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionStartWithOverlay(
    u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5) {
    LogRawReprojectionArgs("sceHmdReprojectionStartWithOverlay", a0, a1, a2, a3, a4, a5);
    TriggerUserEvent(start_event, "sceHmdReprojectionStartWithOverlay/start");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionStop() {
    TriggerUserEvent(end_event, "sceHmdReprojectionStop/end");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionStopCapture() {
    LOG_ERROR(Lib_Hmd, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionStopLiveCapture() {
    LOG_ERROR(Lib_Hmd, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionUnsetCallback() {
    LOG_ERROR(Lib_Hmd, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceHmdReprojectionUnsetDisplayBuffers() {
    LOG_ERROR(Lib_Hmd, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI Func_A31A0320D80EAD99() {
    LOG_ERROR(Lib_Hmd, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI Func_B9A6FA0735EC7E49() {
    LOG_ERROR(Lib_Hmd, "(STUBBED) called");
    return ORBIS_OK;
}

void RegisterReprojection(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("8gH1aLgty5I", "libsceHmdReprojectionMultilayer", 1, "libSceHmd",
                 sceHmdReprojectionStartMultilayer);
    LIB_FUNCTION("NTIbBpSH9ik", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionAddDisplayBuffer);
    LIB_FUNCTION("94+Ggm38KCg", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionClearUserEventEnd);
    LIB_FUNCTION("mdyFbaJj66M", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionClearUserEventStart);
    LIB_FUNCTION("MdV0akauNow", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionDebugGetLastInfo);
    LIB_FUNCTION("ymiwVjPB5+k", "libSceHmd", 1, "libSceHmd",
                 sceHmdReprojectionDebugGetLastInfoMultilayer);
    LIB_FUNCTION("ZrV5YIqD09I", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionFinalize);
    LIB_FUNCTION("utHD2Ab-Ixo", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionFinalizeCapture);
    LIB_FUNCTION("OuygGEWkins", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionInitialize);
    LIB_FUNCTION("BTrQnC6fcAk", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionInitializeCapture);
    LIB_FUNCTION("TkcANcGM0s8", "libSceHmd", 1, "libSceHmd",
                 sceHmdReprojectionQueryGarlicBuffAlign);
    LIB_FUNCTION("z0KtN1vqF2E", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionQueryGarlicBuffSize);
    LIB_FUNCTION("IWybWbR-xvA", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionQueryOnionBuffAlign);
    LIB_FUNCTION("kLUAkN6a1e8", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionQueryOnionBuffSize);
    LIB_FUNCTION("6CRWGc-evO4", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionSetCallback);
    LIB_FUNCTION("E+dPfjeQLHI", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionSetDisplayBuffers);
    LIB_FUNCTION("LjdLRysHU6Y", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionSetOutputMinColor);
    LIB_FUNCTION("knyIhlkpLgE", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionSetUserEventEnd);
    LIB_FUNCTION("7as0CjXW1B8", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionSetUserEventStart);
    LIB_FUNCTION("dntZTJ7meIU", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionStart);
    LIB_FUNCTION("q3e8+nEguyE", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionStart2dVr);
    LIB_FUNCTION("RrvyU1pjb9A", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionStartCapture);
    LIB_FUNCTION("XZ5QUzb4ae0", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionStartLiveCapture);
    LIB_FUNCTION("8gH1aLgty5I", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionStartMultilayer);
    LIB_FUNCTION("gqAG7JYeE7A", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionStartMultilayer2);
    LIB_FUNCTION("3JyuejcNhC0", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionStartWideNear);
    LIB_FUNCTION("mKa8scOc4-k", "libSceHmd", 1, "libSceHmd",
                 sceHmdReprojectionStartWideNearWithOverlay);
    LIB_FUNCTION("kcldQ7zLYQQ", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionStartWithOverlay);
    LIB_FUNCTION("vzMEkwBQciM", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionStop);
    LIB_FUNCTION("F7Sndm5teWw", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionStopCapture);
    LIB_FUNCTION("PAa6cUL5bR4", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionStopLiveCapture);
    LIB_FUNCTION("0wnZViigP9o", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionUnsetCallback);
    LIB_FUNCTION("iGNNpDDjcwo", "libSceHmd", 1, "libSceHmd", sceHmdReprojectionUnsetDisplayBuffers);
    LIB_FUNCTION("oxoDINgOrZk", "libSceHmd", 1, "libSceHmd", Func_A31A0320D80EAD99);
    LIB_FUNCTION("uab6BzXsfkk", "libSceHmd", 1, "libSceHmd", Func_B9A6FA0735EC7E49);
}
} // namespace Libraries::Hmd
