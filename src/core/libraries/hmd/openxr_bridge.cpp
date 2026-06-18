// SPDX-FileCopyrightText: Copyright 2026 shadVR contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#include "core/libraries/hmd/openxr_bridge.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sstream>
#include <string_view>
#include <thread>
#include <vector>

#ifdef SHADVR_ENABLE_OPENXR
// Reuse shadPS4's dynamically loaded Vulkan dispatcher instead of linking the Vulkan loader
// directly. vk_common.h exposes the Vulkan C types while keeping VK_NO_PROTOTYPES enabled.
#include "video_core/renderer_vulkan/vk_common.h"

#define XR_USE_GRAPHICS_API_VULKAN
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

// vulkan.h may include Xlib depending on the platform defines. Remove its most intrusive macros
// before including any more C++ headers.
#ifdef None
#undef None
#endif
#ifdef True
#undef True
#endif
#ifdef False
#undef False
#endif
#endif

#include "common/logging/log.h"

namespace Libraries::Hmd::OpenXR {
namespace {

std::mutex g_mutex;
bool g_initialized = false;
State g_state{};
std::chrono::steady_clock::time_point g_next_retry{};

constexpr auto RetryDelay = std::chrono::seconds(2);
constexpr u32 StereoViewCount = 2;

bool EnvEnabled() {
    const char* value = std::getenv("SHADVR_OPENXR");
    if (value == nullptr) {
        return false;
    }
    return value[0] == '1' || value[0] == 't' || value[0] == 'T' || value[0] == 'y' ||
           value[0] == 'Y';
}

#ifdef SHADVR_ENABLE_OPENXR
struct SwapchainData {
    XrSwapchain handle = XR_NULL_HANDLE;
    u32 width = 0;
    u32 height = 0;
    VkFormat format = VK_FORMAT_UNDEFINED;
    std::vector<XrSwapchainImageVulkanKHR> images;
};

XrInstance g_instance = XR_NULL_HANDLE;
XrSystemId g_system = XR_NULL_SYSTEM_ID;
XrSession g_session = XR_NULL_HANDLE;
XrSpace g_local_space = XR_NULL_HANDLE;
XrSpace g_view_space = XR_NULL_HANDLE;
XrSessionState g_session_state = XR_SESSION_STATE_UNKNOWN;
bool g_session_running = false;
bool g_logged_source_frame = false;
bool g_logged_pump_entry = false;
bool g_logged_wait_frame_entry = false;
bool g_logged_wait_frame_return = false;
bool g_logged_begin_frame_return = false;
bool g_logged_locate_views_return = false;
bool g_logged_rendered_frame = false;
bool g_logged_end_frame = false;
bool g_logged_eye_copy_failure = false;

std::vector<XrViewConfigurationView> g_view_configs;
std::array<SwapchainData, StereoViewCount> g_swapchains;

PFN_xrGetVulkanInstanceExtensionsKHR g_get_vulkan_instance_extensions = nullptr;
PFN_xrGetVulkanDeviceExtensionsKHR g_get_vulkan_device_extensions = nullptr;
PFN_xrGetVulkanGraphicsRequirementsKHR g_get_vulkan_graphics_requirements = nullptr;
PFN_xrGetVulkanGraphicsDeviceKHR g_get_vulkan_graphics_device = nullptr;

std::vector<std::string> g_required_instance_extensions;
std::vector<std::string> g_required_device_extensions;

VkInstance g_vk_instance = VK_NULL_HANDLE;
VkPhysicalDevice g_vk_physical_device = VK_NULL_HANDLE;
VkDevice g_vk_device = VK_NULL_HANDLE;
VkQueue g_vk_queue = VK_NULL_HANDLE;
u32 g_vk_queue_family = 0;
u32 g_vk_queue_index = 0;
std::mutex* g_vk_queue_submit_mutex = nullptr;
VkCommandPool g_command_pool = VK_NULL_HANDLE;
VkCommandBuffer g_command_buffer = VK_NULL_HANDLE;
VkFence g_command_fence = VK_NULL_HANDLE;
std::mutex g_command_mutex;

// Some PSVR titles stop using normal VideoOut flips after entering reprojection mode. Cache the
// most recent completed presenter image and keep OpenXR paced from a dedicated thread.
std::mutex g_source_mutex;
std::condition_variable g_source_cv;
VkImage g_mirror_source_image = VK_NULL_HANDLE;
VkDeviceMemory g_mirror_source_memory = VK_NULL_HANDLE;
u32 g_mirror_source_width = 0;
u32 g_mirror_source_height = 0;
VkFormat g_mirror_source_format = VK_FORMAT_UNDEFINED;
VkImage g_latest_source_image = VK_NULL_HANDLE;
u32 g_latest_source_width = 0;
u32 g_latest_source_height = 0;
VkFormat g_latest_source_format = VK_FORMAT_UNDEFINED;
u64 g_source_generation = 0;
u64 g_consumed_source_generation = 0;
std::atomic<bool> g_frame_thread_stop{false};
std::thread g_frame_thread;
u64 g_submitted_frame_count = 0;

bool XrSucceeded(XrResult result, const char* call) {
    if (XR_SUCCEEDED(result)) {
        return true;
    }
    LOG_WARNING(Lib_Hmd, "OpenXR {} failed with result {}", call, static_cast<s32>(result));
    return false;
}

bool VkSucceeded(VkResult result, const char* call) {
    if (result == VK_SUCCESS) {
        return true;
    }
    LOG_WARNING(Lib_Hmd, "OpenXR Vulkan {} failed with result {}", call,
                static_cast<s32>(result));
    return false;
}

u32 FindMemoryType(u32 type_bits, VkMemoryPropertyFlags properties) {
    VkPhysicalDeviceMemoryProperties memory_properties{};
    VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPhysicalDeviceMemoryProperties(
        g_vk_physical_device, &memory_properties);

    for (u32 i = 0; i < memory_properties.memoryTypeCount; ++i) {
        if ((type_bits & (1u << i)) != 0 &&
            (memory_properties.memoryTypes[i].propertyFlags & properties) == properties) {
            return i;
        }
    }
    return UINT32_MAX;
}

void DestroyMirrorSourceImageLocked() {
    if (g_vk_device != VK_NULL_HANDLE) {
        if (g_mirror_source_image != VK_NULL_HANDLE) {
            VULKAN_HPP_DEFAULT_DISPATCHER.vkDestroyImage(g_vk_device, g_mirror_source_image,
                                                          nullptr);
        }
        if (g_mirror_source_memory != VK_NULL_HANDLE) {
            VULKAN_HPP_DEFAULT_DISPATCHER.vkFreeMemory(g_vk_device, g_mirror_source_memory,
                                                        nullptr);
        }
    }

    g_mirror_source_image = VK_NULL_HANDLE;
    g_mirror_source_memory = VK_NULL_HANDLE;
    g_mirror_source_width = 0;
    g_mirror_source_height = 0;
    g_mirror_source_format = VK_FORMAT_UNDEFINED;
}

bool EnsureMirrorSourceImageLocked(u32 width, u32 height, VkFormat format) {
    if (g_mirror_source_image != VK_NULL_HANDLE && g_mirror_source_width == width &&
        g_mirror_source_height == height && g_mirror_source_format == format) {
        return true;
    }

    DestroyMirrorSourceImageLocked();

    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = format;
    image_info.extent = {width, height, 1};
    image_info.mipLevels = 1;
    image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                       VK_IMAGE_USAGE_SAMPLED_BIT;
    image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    if (!VkSucceeded(VULKAN_HPP_DEFAULT_DISPATCHER.vkCreateImage(
                         g_vk_device, &image_info, nullptr, &g_mirror_source_image),
                     "vkCreateImage(mirror source)")) {
        DestroyMirrorSourceImageLocked();
        return false;
    }

    VkMemoryRequirements requirements{};
    VULKAN_HPP_DEFAULT_DISPATCHER.vkGetImageMemoryRequirements(
        g_vk_device, g_mirror_source_image, &requirements);
    const u32 memory_type =
        FindMemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (memory_type == UINT32_MAX) {
        LOG_WARNING(Lib_Hmd, "OpenXR could not find device-local memory for mirror source image");
        DestroyMirrorSourceImageLocked();
        return false;
    }

    VkMemoryAllocateInfo allocate_info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate_info.allocationSize = requirements.size;
    allocate_info.memoryTypeIndex = memory_type;
    if (!VkSucceeded(VULKAN_HPP_DEFAULT_DISPATCHER.vkAllocateMemory(
                         g_vk_device, &allocate_info, nullptr, &g_mirror_source_memory),
                     "vkAllocateMemory(mirror source)") ||
        !VkSucceeded(VULKAN_HPP_DEFAULT_DISPATCHER.vkBindImageMemory(
                         g_vk_device, g_mirror_source_image, g_mirror_source_memory, 0),
                     "vkBindImageMemory(mirror source)")) {
        DestroyMirrorSourceImageLocked();
        return false;
    }

    g_mirror_source_width = width;
    g_mirror_source_height = height;
    g_mirror_source_format = format;
    LOG_INFO(Lib_Hmd, "OpenXR mirror source image created: {}x{}, Vulkan format {}", width, height,
             static_cast<u32>(format));
    return true;
}

bool CopyPresenterFrameToMirror(VkImage presenter_image, u32 width, u32 height, VkFormat format) {
    std::scoped_lock command_lock{g_command_mutex};
    if (!EnsureMirrorSourceImageLocked(width, height, format)) {
        return false;
    }

    const VkImageSubresourceRange range{
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };

    if (!VkSucceeded(VULKAN_HPP_DEFAULT_DISPATCHER.vkWaitForFences(
                         g_vk_device, 1, &g_command_fence, VK_TRUE, UINT64_MAX),
                     "vkWaitForFences(mirror copy)") ||
        !VkSucceeded(VULKAN_HPP_DEFAULT_DISPATCHER.vkResetCommandBuffer(g_command_buffer, 0),
                     "vkResetCommandBuffer(mirror copy)")) {
        return false;
    }

    VkCommandBufferBeginInfo begin_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (!VkSucceeded(VULKAN_HPP_DEFAULT_DISPATCHER.vkBeginCommandBuffer(
                         g_command_buffer, &begin_info),
                     "vkBeginCommandBuffer(mirror copy)")) {
        return false;
    }

    VkImageMemoryBarrier presenter_to_transfer{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    presenter_to_transfer.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
    presenter_to_transfer.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    presenter_to_transfer.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    presenter_to_transfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    presenter_to_transfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    presenter_to_transfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    presenter_to_transfer.image = presenter_image;
    presenter_to_transfer.subresourceRange = range;

    VkImageMemoryBarrier mirror_to_transfer{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    mirror_to_transfer.srcAccessMask = 0;
    mirror_to_transfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mirror_to_transfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    mirror_to_transfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    mirror_to_transfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    mirror_to_transfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    mirror_to_transfer.image = g_mirror_source_image;
    mirror_to_transfer.subresourceRange = range;

    const std::array pre_barriers{presenter_to_transfer, mirror_to_transfer};
    VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdPipelineBarrier(
        g_command_buffer, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
        0, nullptr, 0, nullptr, static_cast<u32>(pre_barriers.size()), pre_barriers.data());

    VkImageCopy copy{};
    copy.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.srcSubresource.layerCount = 1;
    copy.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.dstSubresource.layerCount = 1;
    copy.extent = {width, height, 1};
    VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdCopyImage(
        g_command_buffer, presenter_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        g_mirror_source_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);

    VkImageMemoryBarrier presenter_to_shader{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    presenter_to_shader.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    presenter_to_shader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    presenter_to_shader.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    presenter_to_shader.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    presenter_to_shader.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    presenter_to_shader.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    presenter_to_shader.image = presenter_image;
    presenter_to_shader.subresourceRange = range;

    VkImageMemoryBarrier mirror_to_shader{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    mirror_to_shader.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mirror_to_shader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    mirror_to_shader.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    mirror_to_shader.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    mirror_to_shader.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    mirror_to_shader.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    mirror_to_shader.image = g_mirror_source_image;
    mirror_to_shader.subresourceRange = range;

    const std::array post_barriers{presenter_to_shader, mirror_to_shader};
    VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdPipelineBarrier(
        g_command_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
        0, nullptr, 0, nullptr, static_cast<u32>(post_barriers.size()), post_barriers.data());

    if (!VkSucceeded(VULKAN_HPP_DEFAULT_DISPATCHER.vkEndCommandBuffer(g_command_buffer),
                     "vkEndCommandBuffer(mirror copy)") ||
        !VkSucceeded(VULKAN_HPP_DEFAULT_DISPATCHER.vkResetFences(g_vk_device, 1, &g_command_fence),
                     "vkResetFences(mirror copy)")) {
        return false;
    }

    VkSubmitInfo submit_info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &g_command_buffer;
    {
        std::scoped_lock queue_lock{*g_vk_queue_submit_mutex};
        if (!VkSucceeded(VULKAN_HPP_DEFAULT_DISPATCHER.vkQueueSubmit(
                             g_vk_queue, 1, &submit_info, g_command_fence),
                         "vkQueueSubmit(mirror copy)")) {
            return false;
        }
    }

    return VkSucceeded(VULKAN_HPP_DEFAULT_DISPATCHER.vkWaitForFences(
                           g_vk_device, 1, &g_command_fence, VK_TRUE, UINT64_MAX),
                       "vkWaitForFences(mirror copy submitted)");
}

template <typename T>
bool LoadXrProc(const char* name, T& out) {
    PFN_xrVoidFunction function = nullptr;
    if (!XrSucceeded(xrGetInstanceProcAddr(g_instance, name, &function), name) ||
        function == nullptr) {
        return false;
    }
    out = reinterpret_cast<T>(function);
    return true;
}

std::vector<std::string> SplitExtensionString(const std::vector<char>& buffer) {
    std::vector<std::string> result;
    if (buffer.empty() || buffer.front() == '\0') {
        return result;
    }

    std::istringstream stream(buffer.data());
    std::string extension;
    while (stream >> extension) {
        result.emplace_back(std::move(extension));
    }
    return result;
}

template <typename Function>
std::vector<std::string> QueryVulkanExtensions(Function function, const char* call) {
    if (function == nullptr) {
        return {};
    }

    u32 size = 0;
    if (!XrSucceeded(function(g_instance, g_system, 0, &size, nullptr), call) || size == 0) {
        return {};
    }

    std::vector<char> buffer(size, '\0');
    if (!XrSucceeded(function(g_instance, g_system, size, &size, buffer.data()), call)) {
        return {};
    }
    return SplitExtensionString(buffer);
}

Pose ToPose(const XrPosef& pose) {
    return {
        .position_x = pose.position.x,
        .position_y = pose.position.y,
        .position_z = pose.position.z,
        .orientation_x = pose.orientation.x,
        .orientation_y = pose.orientation.y,
        .orientation_z = pose.orientation.z,
        .orientation_w = pose.orientation.w,
    };
}

void DestroyVulkanCommandResourcesLocked() {
    DestroyMirrorSourceImageLocked();

    if (g_vk_device != VK_NULL_HANDLE) {
        if (g_command_fence != VK_NULL_HANDLE) {
            VULKAN_HPP_DEFAULT_DISPATCHER.vkWaitForFences(
                g_vk_device, 1, &g_command_fence, VK_TRUE, UINT64_MAX);
            VULKAN_HPP_DEFAULT_DISPATCHER.vkDestroyFence(g_vk_device, g_command_fence,
                                                          nullptr);
        }
        if (g_command_pool != VK_NULL_HANDLE) {
            VULKAN_HPP_DEFAULT_DISPATCHER.vkDestroyCommandPool(
                g_vk_device, g_command_pool, nullptr);
        }
    }

    g_command_fence = VK_NULL_HANDLE;
    g_command_buffer = VK_NULL_HANDLE;
    g_command_pool = VK_NULL_HANDLE;
    g_vk_instance = VK_NULL_HANDLE;
    g_vk_physical_device = VK_NULL_HANDLE;
    g_vk_device = VK_NULL_HANDLE;
    g_vk_queue = VK_NULL_HANDLE;
    g_vk_queue_family = 0;
    g_vk_queue_index = 0;
    g_vk_queue_submit_mutex = nullptr;
}

void DestroySessionLocked() {
    DestroyVulkanCommandResourcesLocked();

    for (auto& swapchain : g_swapchains) {
        if (swapchain.handle != XR_NULL_HANDLE) {
            xrDestroySwapchain(swapchain.handle);
        }
        swapchain = {};
    }

    if (g_view_space != XR_NULL_HANDLE) {
        xrDestroySpace(g_view_space);
        g_view_space = XR_NULL_HANDLE;
    }
    if (g_local_space != XR_NULL_HANDLE) {
        xrDestroySpace(g_local_space);
        g_local_space = XR_NULL_HANDLE;
    }
    if (g_session != XR_NULL_HANDLE) {
        if (g_session_running) {
            xrEndSession(g_session);
        }
        xrDestroySession(g_session);
        g_session = XR_NULL_HANDLE;
    }

    g_session_state = XR_SESSION_STATE_UNKNOWN;
    g_session_running = false;
    {
        std::scoped_lock source_lock{g_source_mutex};
        g_latest_source_image = VK_NULL_HANDLE;
        g_latest_source_width = 0;
        g_latest_source_height = 0;
        g_latest_source_format = VK_FORMAT_UNDEFINED;
        g_source_generation = 0;
        g_consumed_source_generation = 0;
        g_logged_pump_entry = false;
    }
    g_source_cv.notify_all();
    g_submitted_frame_count = 0;
    g_logged_source_frame = false;
    g_logged_wait_frame_entry = false;
    g_logged_wait_frame_return = false;
    g_logged_begin_frame_return = false;
    g_logged_locate_views_return = false;
    g_logged_rendered_frame = false;
    g_logged_end_frame = false;
    g_state.session_ready = false;
    g_state.session_running = false;
}

void CleanupLocked() {
    DestroySessionLocked();

    if (g_instance != XR_NULL_HANDLE) {
        xrDestroyInstance(g_instance);
        g_instance = XR_NULL_HANDLE;
    }
    g_system = XR_NULL_SYSTEM_ID;
    g_view_configs.clear();
    g_required_instance_extensions.clear();
    g_required_device_extensions.clear();
    g_get_vulkan_instance_extensions = nullptr;
    g_get_vulkan_device_extensions = nullptr;
    g_get_vulkan_graphics_requirements = nullptr;
    g_get_vulkan_graphics_device = nullptr;
}

bool InitializeLocked() {
    if (g_initialized && g_state.available) {
        return true;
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

    CleanupLocked();

    u32 extension_count = 0;
    if (!XrSucceeded(xrEnumerateInstanceExtensionProperties(nullptr, 0, &extension_count, nullptr),
                     "xrEnumerateInstanceExtensionProperties(count)")) {
        g_next_retry = now + RetryDelay;
        return false;
    }

    std::vector<XrExtensionProperties> extension_properties(
        extension_count, XrExtensionProperties{XR_TYPE_EXTENSION_PROPERTIES});
    if (!XrSucceeded(xrEnumerateInstanceExtensionProperties(
                        nullptr, extension_count, &extension_count, extension_properties.data()),
                    "xrEnumerateInstanceExtensionProperties")) {
        g_next_retry = now + RetryDelay;
        return false;
    }

    const bool has_vulkan_enable =
        std::ranges::any_of(extension_properties, [](const XrExtensionProperties& property) {
            return std::string_view(property.extensionName) ==
                   XR_KHR_VULKAN_ENABLE_EXTENSION_NAME;
        });
    if (!has_vulkan_enable) {
        LOG_WARNING(Lib_Hmd, "OpenXR runtime does not provide {}",
                    XR_KHR_VULKAN_ENABLE_EXTENSION_NAME);
        g_next_retry = now + RetryDelay;
        return false;
    }

    const char* enabled_extensions[] = {XR_KHR_VULKAN_ENABLE_EXTENSION_NAME};
    XrInstanceCreateInfo create_info{XR_TYPE_INSTANCE_CREATE_INFO};
    std::copy_n("shadVR", 7, create_info.applicationInfo.applicationName);
    create_info.applicationInfo.applicationVersion = 1;
    std::copy_n("shadPS4", 8, create_info.applicationInfo.engineName);
    create_info.applicationInfo.engineVersion = 1;
    create_info.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    create_info.enabledExtensionCount = 1;
    create_info.enabledExtensionNames = enabled_extensions;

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

    if (!LoadXrProc("xrGetVulkanInstanceExtensionsKHR", g_get_vulkan_instance_extensions) ||
        !LoadXrProc("xrGetVulkanDeviceExtensionsKHR", g_get_vulkan_device_extensions) ||
        !LoadXrProc("xrGetVulkanGraphicsRequirementsKHR", g_get_vulkan_graphics_requirements) ||
        !LoadXrProc("xrGetVulkanGraphicsDeviceKHR", g_get_vulkan_graphics_device)) {
        CleanupLocked();
        g_initialized = false;
        g_next_retry = now + RetryDelay;
        return false;
    }

    g_required_instance_extensions = QueryVulkanExtensions(
        g_get_vulkan_instance_extensions, "xrGetVulkanInstanceExtensionsKHR");
    g_required_device_extensions =
        QueryVulkanExtensions(g_get_vulkan_device_extensions, "xrGetVulkanDeviceExtensionsKHR");

    u32 view_count = 0;
    if (!XrSucceeded(xrEnumerateViewConfigurationViews(
                        g_instance, g_system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0,
                        &view_count, nullptr),
                    "xrEnumerateViewConfigurationViews(count)") ||
        view_count < StereoViewCount) {
        CleanupLocked();
        g_initialized = false;
        g_next_retry = now + RetryDelay;
        return false;
    }

    g_view_configs.assign(view_count,
                          XrViewConfigurationView{XR_TYPE_VIEW_CONFIGURATION_VIEW});
    if (!XrSucceeded(xrEnumerateViewConfigurationViews(
                        g_instance, g_system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                        view_count, &view_count, g_view_configs.data()),
                    "xrEnumerateViewConfigurationViews")) {
        CleanupLocked();
        g_initialized = false;
        g_next_retry = now + RetryDelay;
        return false;
    }

    g_state.recommended_width = g_view_configs[0].recommendedImageRectWidth;
    g_state.recommended_height = g_view_configs[0].recommendedImageRectHeight;

    XrSystemProperties properties{XR_TYPE_SYSTEM_PROPERTIES};
    if (XrSucceeded(xrGetSystemProperties(g_instance, g_system, &properties),
                    "xrGetSystemProperties")) {
        LOG_INFO(Lib_Hmd, "OpenXR runtime detected HMD: {}", properties.systemName);
    }

    g_state.available = true;
    g_next_retry = {};
    if (!was_enabled) {
        LOG_INFO(Lib_Hmd, "OpenXR requires {} Vulkan instance extensions and {} device extensions",
                 g_required_instance_extensions.size(), g_required_device_extensions.size());
    }
    return true;
}

bool CreateCommandResourcesLocked() {
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = g_vk_queue_family;
    if (!VkSucceeded(VULKAN_HPP_DEFAULT_DISPATCHER.vkCreateCommandPool(
                         g_vk_device, &pool_info, nullptr, &g_command_pool),
                     "vkCreateCommandPool")) {
        return false;
    }

    VkCommandBufferAllocateInfo allocate_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate_info.commandPool = g_command_pool;
    allocate_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate_info.commandBufferCount = 1;
    if (!VkSucceeded(VULKAN_HPP_DEFAULT_DISPATCHER.vkAllocateCommandBuffers(
                         g_vk_device, &allocate_info, &g_command_buffer),
                     "vkAllocateCommandBuffers")) {
        return false;
    }

    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    return VkSucceeded(VULKAN_HPP_DEFAULT_DISPATCHER.vkCreateFence(
                           g_vk_device, &fence_info, nullptr, &g_command_fence),
                       "vkCreateFence");
}

bool CreateSwapchainsLocked() {
    u32 format_count = 0;
    if (!XrSucceeded(xrEnumerateSwapchainFormats(g_session, 0, &format_count, nullptr),
                     "xrEnumerateSwapchainFormats(count)") ||
        format_count == 0) {
        return false;
    }

    std::vector<s64> formats(format_count);
    if (!XrSucceeded(
            xrEnumerateSwapchainFormats(g_session, format_count, &format_count, formats.data()),
            "xrEnumerateSwapchainFormats")) {
        return false;
    }

    constexpr std::array preferred_formats = {
        static_cast<s64>(VK_FORMAT_B8G8R8A8_UNORM),
        static_cast<s64>(VK_FORMAT_B8G8R8A8_SRGB),
        static_cast<s64>(VK_FORMAT_R8G8B8A8_UNORM),
        static_cast<s64>(VK_FORMAT_R8G8B8A8_SRGB),
    };

    s64 selected_format = formats.front();
    for (const s64 preferred : preferred_formats) {
        if (std::ranges::find(formats, preferred) != formats.end()) {
            selected_format = preferred;
            break;
        }
    }

    for (u32 eye = 0; eye < StereoViewCount; ++eye) {
        auto& swapchain = g_swapchains[eye];
        const auto& config = g_view_configs[eye];

        XrSwapchainCreateInfo create_info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        create_info.usageFlags =
            XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
        create_info.format = selected_format;
        create_info.sampleCount = 1;
        create_info.width = config.recommendedImageRectWidth;
        create_info.height = config.recommendedImageRectHeight;
        create_info.faceCount = 1;
        create_info.arraySize = 1;
        create_info.mipCount = 1;

        if (!XrSucceeded(xrCreateSwapchain(g_session, &create_info, &swapchain.handle),
                         "xrCreateSwapchain")) {
            return false;
        }
        swapchain.width = create_info.width;
        swapchain.height = create_info.height;
        swapchain.format = static_cast<VkFormat>(selected_format);

        u32 image_count = 0;
        if (!XrSucceeded(xrEnumerateSwapchainImages(swapchain.handle, 0, &image_count, nullptr),
                         "xrEnumerateSwapchainImages(count)")) {
            return false;
        }

        swapchain.images.assign(
            image_count, XrSwapchainImageVulkanKHR{XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR});
        if (!XrSucceeded(xrEnumerateSwapchainImages(
                            swapchain.handle, image_count, &image_count,
                            reinterpret_cast<XrSwapchainImageBaseHeader*>(swapchain.images.data())),
                        "xrEnumerateSwapchainImages")) {
            return false;
        }
    }

    LOG_INFO(Lib_Hmd, "OpenXR stereo swapchains created: {}x{} per eye, Vulkan format {}",
             g_swapchains[0].width, g_swapchains[0].height, selected_format);
    return true;
}

void PollEventsLocked() {
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (xrPollEvent(g_instance, &event) == XR_SUCCESS) {
        if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            const auto& changed = *reinterpret_cast<const XrEventDataSessionStateChanged*>(&event);
            g_session_state = changed.state;
            LOG_INFO(Lib_Hmd, "OpenXR session state changed to {}", static_cast<s32>(changed.state));

            if (changed.state == XR_SESSION_STATE_READY && !g_session_running) {
                XrSessionBeginInfo begin_info{XR_TYPE_SESSION_BEGIN_INFO};
                begin_info.primaryViewConfigurationType =
                    XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                if (XrSucceeded(xrBeginSession(g_session, &begin_info), "xrBeginSession")) {
                    g_session_running = true;
                }
            } else if (changed.state == XR_SESSION_STATE_STOPPING && g_session_running) {
                if (XrSucceeded(xrEndSession(g_session), "xrEndSession")) {
                    g_session_running = false;
                }
            } else if (changed.state == XR_SESSION_STATE_EXITING ||
                       changed.state == XR_SESSION_STATE_LOSS_PENDING) {
                g_session_running = false;
            }
        } else if (event.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
            LOG_WARNING(Lib_Hmd, "OpenXR runtime reported instance loss pending");
            g_session_running = false;
        }

        event = {XR_TYPE_EVENT_DATA_BUFFER};
    }
    {
        // OpenXR frame thread must not hold g_mutex across xrWaitFrame. Only lock briefly
        // while publishing the state snapshot consumed by guest HMD/tracker calls.
        std::scoped_lock state_lock{g_mutex};
        g_state.session_running = g_session_running;
    }
}

bool RenderSwapchainImageLocked(SwapchainData& swapchain, VkImage source_image,
                                     u32 source_width, u32 source_height,
                                     VkFormat source_format, const XrColor4f& fallback_color) {
    std::scoped_lock command_lock{g_command_mutex};

    u32 image_index = 0;
    XrSwapchainImageAcquireInfo acquire_info{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    if (!XrSucceeded(xrAcquireSwapchainImage(swapchain.handle, &acquire_info, &image_index),
                     "xrAcquireSwapchainImage")) {
        return false;
    }

    const auto release_image = [&] {
        XrSwapchainImageReleaseInfo release_info{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        XrSucceeded(xrReleaseSwapchainImage(swapchain.handle, &release_info),
                    "xrReleaseSwapchainImage");
    };

    XrSwapchainImageWaitInfo wait_info{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wait_info.timeout = XR_INFINITE_DURATION;
    if (!XrSucceeded(xrWaitSwapchainImage(swapchain.handle, &wait_info),
                     "xrWaitSwapchainImage")) {
        release_image();
        return false;
    }

    if (!VkSucceeded(VULKAN_HPP_DEFAULT_DISPATCHER.vkWaitForFences(
                         g_vk_device, 1, &g_command_fence, VK_TRUE, UINT64_MAX),
                     "vkWaitForFences") ||
        !VkSucceeded(VULKAN_HPP_DEFAULT_DISPATCHER.vkResetCommandBuffer(g_command_buffer, 0),
                     "vkResetCommandBuffer")) {
        release_image();
        return false;
    }

    VkCommandBufferBeginInfo begin_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (!VkSucceeded(VULKAN_HPP_DEFAULT_DISPATCHER.vkBeginCommandBuffer(
                         g_command_buffer, &begin_info),
                     "vkBeginCommandBuffer")) {
        release_image();
        return false;
    }

    const VkImage target_image = swapchain.images[image_index].image;
    const VkImageSubresourceRange range{
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };

    const bool has_source = source_image != VK_NULL_HANDLE && source_width > 0 &&
                            source_height > 0 && source_format != VK_FORMAT_UNDEFINED;

    VkImageMemoryBarrier target_to_transfer{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    target_to_transfer.srcAccessMask = 0;
    target_to_transfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    target_to_transfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    target_to_transfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    target_to_transfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    target_to_transfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    target_to_transfer.image = target_image;
    target_to_transfer.subresourceRange = range;

    if (has_source) {
        VkImageMemoryBarrier source_to_transfer{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        source_to_transfer.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        source_to_transfer.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        source_to_transfer.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        source_to_transfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        source_to_transfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        source_to_transfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        source_to_transfer.image = source_image;
        source_to_transfer.subresourceRange = range;

        const std::array pre_barriers{source_to_transfer, target_to_transfer};
        VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdPipelineBarrier(
            g_command_buffer, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr,
            static_cast<u32>(pre_barriers.size()), pre_barriers.data());

        VkImageBlit blit{};
        blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blit.srcSubresource.mipLevel = 0;
        blit.srcSubresource.baseArrayLayer = 0;
        blit.srcSubresource.layerCount = 1;
        blit.srcOffsets[1] = {
            static_cast<s32>(source_width), static_cast<s32>(source_height), 1};
        blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blit.dstSubresource.mipLevel = 0;
        blit.dstSubresource.baseArrayLayer = 0;
        blit.dstSubresource.layerCount = 1;
        blit.dstOffsets[1] = {
            static_cast<s32>(swapchain.width), static_cast<s32>(swapchain.height), 1};

        VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdBlitImage(
            g_command_buffer, source_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            target_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);

        VkImageMemoryBarrier source_to_shader{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        source_to_shader.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        source_to_shader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        source_to_shader.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        source_to_shader.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        source_to_shader.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        source_to_shader.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        source_to_shader.image = source_image;
        source_to_shader.subresourceRange = range;

        VkImageMemoryBarrier target_to_runtime{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        target_to_runtime.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        target_to_runtime.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                                          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        target_to_runtime.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        target_to_runtime.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        target_to_runtime.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        target_to_runtime.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        target_to_runtime.image = target_image;
        target_to_runtime.subresourceRange = range;

        const std::array post_barriers{source_to_shader, target_to_runtime};
        VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdPipelineBarrier(
            g_command_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            0, 0, nullptr, 0, nullptr, static_cast<u32>(post_barriers.size()),
            post_barriers.data());
    } else {
        VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdPipelineBarrier(
            g_command_buffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
            &target_to_transfer);

        const VkClearColorValue clear_color{{fallback_color.r, fallback_color.g,
                                              fallback_color.b, fallback_color.a}};
        VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdClearColorImage(
            g_command_buffer, target_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            &clear_color, 1, &range);

        VkImageMemoryBarrier target_to_runtime{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        target_to_runtime.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        target_to_runtime.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                                          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        target_to_runtime.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        target_to_runtime.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        target_to_runtime.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        target_to_runtime.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        target_to_runtime.image = target_image;
        target_to_runtime.subresourceRange = range;

        VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdPipelineBarrier(
            g_command_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr,
            1, &target_to_runtime);
    }

    if (!VkSucceeded(VULKAN_HPP_DEFAULT_DISPATCHER.vkEndCommandBuffer(g_command_buffer),
                     "vkEndCommandBuffer")) {
        release_image();
        return false;
    }

    if (!VkSucceeded(
            VULKAN_HPP_DEFAULT_DISPATCHER.vkResetFences(g_vk_device, 1, &g_command_fence),
            "vkResetFences")) {
        release_image();
        return false;
    }

    VkSubmitInfo submit_info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &g_command_buffer;
    {
        std::scoped_lock queue_lock{*g_vk_queue_submit_mutex};
        if (!VkSucceeded(VULKAN_HPP_DEFAULT_DISPATCHER.vkQueueSubmit(
                             g_vk_queue, 1, &submit_info, g_command_fence),
                         "vkQueueSubmit")) {
            VULKAN_HPP_DEFAULT_DISPATCHER.vkDestroyFence(g_vk_device, g_command_fence,
                                                          nullptr);
            VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            g_command_fence = VK_NULL_HANDLE;
            VULKAN_HPP_DEFAULT_DISPATCHER.vkCreateFence(
                g_vk_device, &fence_info, nullptr, &g_command_fence);
            release_image();
            return false;
        }
    }

    if (!VkSucceeded(VULKAN_HPP_DEFAULT_DISPATCHER.vkWaitForFences(
                         g_vk_device, 1, &g_command_fence, VK_TRUE, UINT64_MAX),
                     "vkWaitForFences(submitted)")) {
        release_image();
        return false;
    }

    release_image();
    return true;
}

bool RunOpenXRFrameLocked() {
    if (g_session == XR_NULL_HANDLE) {
        return false;
    }

    PollEventsLocked();
    if (!g_session_running) {
        return false;
    }

    XrFrameWaitInfo wait_info{XR_TYPE_FRAME_WAIT_INFO};
    XrFrameState frame_state{XR_TYPE_FRAME_STATE};
    if (!g_logged_wait_frame_entry) {
        LOG_INFO(Lib_Hmd, "OpenXR entering xrWaitFrame");
        g_logged_wait_frame_entry = true;
    }
    if (!XrSucceeded(xrWaitFrame(g_session, &wait_info, &frame_state), "xrWaitFrame")) {
        return false;
    }
    if (!g_logged_wait_frame_return) {
        LOG_INFO(Lib_Hmd, "OpenXR xrWaitFrame returned: shouldRender={}",
                 frame_state.shouldRender != XR_FALSE);
        g_logged_wait_frame_return = true;
    }

    XrFrameBeginInfo begin_info{XR_TYPE_FRAME_BEGIN_INFO};
    if (!XrSucceeded(xrBeginFrame(g_session, &begin_info), "xrBeginFrame")) {
        return false;
    }
    if (!g_logged_begin_frame_return) {
        LOG_INFO(Lib_Hmd, "OpenXR xrBeginFrame returned");
        g_logged_begin_frame_return = true;
    }

    std::array<XrView, StereoViewCount> views = {
        XrView{XR_TYPE_VIEW},
        XrView{XR_TYPE_VIEW},
    };
    XrViewState view_state{XR_TYPE_VIEW_STATE};
    XrViewLocateInfo locate_info{XR_TYPE_VIEW_LOCATE_INFO};
    locate_info.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    locate_info.displayTime = frame_state.predictedDisplayTime;
    locate_info.space = g_local_space;
    u32 view_count = 0;
    const bool located_views =
        XrSucceeded(xrLocateViews(g_session, &locate_info, &view_state, StereoViewCount,
                                  &view_count, views.data()),
                    "xrLocateViews") &&
        view_count == StereoViewCount;
    if (!g_logged_locate_views_return) {
        LOG_INFO(Lib_Hmd, "OpenXR xrLocateViews returned: located={}, viewCount={}",
                 located_views, view_count);
        g_logged_locate_views_return = true;
    }

    if (located_views) {
        std::scoped_lock state_lock{g_mutex};
        g_state.left_eye_pose = ToPose(views[0].pose);
        g_state.right_eye_pose = ToPose(views[1].pose);
    }

    XrSpaceLocation head_location{XR_TYPE_SPACE_LOCATION};
    if (XrSucceeded(xrLocateSpace(g_view_space, g_local_space, frame_state.predictedDisplayTime,
                                  &head_location),
                    "xrLocateSpace(view)") &&
        (head_location.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0 &&
        (head_location.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) != 0) {
        std::scoped_lock state_lock{g_mutex};
        g_state.head_pose = ToPose(head_location.pose);
    }

    std::array<XrCompositionLayerProjectionView, StereoViewCount> projection_views = {
        XrCompositionLayerProjectionView{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
        XrCompositionLayerProjectionView{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
    };

    bool rendered = frame_state.shouldRender && located_views;
    constexpr XrColor4f clear_color{0.015f, 0.02f, 0.04f, 1.0f};
    const char* test_clear_env = std::getenv("SHADVR_OPENXR_TEST_CLEAR");
    const bool test_clear =
        test_clear_env != nullptr &&
        (test_clear_env[0] == '1' || test_clear_env[0] == 't' ||
         test_clear_env[0] == 'T' || test_clear_env[0] == 'y' ||
         test_clear_env[0] == 'Y');
    VkImage source_image = VK_NULL_HANDLE;
    u32 source_width = 0;
    u32 source_height = 0;
    VkFormat source_format = VK_FORMAT_UNDEFINED;
    u64 source_generation = 0;
    {
        std::scoped_lock source_lock{g_source_mutex};
        source_image = g_latest_source_image;
        source_width = g_latest_source_width;
        source_height = g_latest_source_height;
        source_format = g_latest_source_format;
        source_generation = g_source_generation;
    }
    if (source_image != VK_NULL_HANDLE && !g_logged_source_frame) {
        LOG_INFO(Lib_Hmd, "OpenXR mirroring presenter frame: {}x{}, Vulkan format {}",
                 source_width, source_height, static_cast<u32>(source_format));
        g_logged_source_frame = true;
    }

    if (rendered) {
        for (u32 eye = 0; eye < StereoViewCount; ++eye) {
            // This diagnostic bypasses the presenter image entirely. Seeing magenta in the
            // left eye and cyan in the right proves that swapchain acquisition, Vulkan writes,
            // layer submission, and the OpenXR compositor path are functioning.
            const VkImage eye_source = test_clear ? VK_NULL_HANDLE : source_image;
            const XrColor4f eye_clear =
                test_clear ? (eye == 0 ? XrColor4f{1.0f, 0.0f, 1.0f, 1.0f}
                                       : XrColor4f{0.0f, 1.0f, 1.0f, 1.0f})
                           : clear_color;
            if (!RenderSwapchainImageLocked(g_swapchains[eye], eye_source, source_width,
                                            source_height, source_format, eye_clear)) {
                if (!g_logged_eye_copy_failure) {
                    LOG_WARNING(Lib_Hmd,
                                "OpenXR failed rendering eye {} swapchain with source image {}",
                                eye, source_image != VK_NULL_HANDLE);
                    g_logged_eye_copy_failure = true;
                }
                rendered = false;
                break;
            }

            projection_views[eye].pose = views[eye].pose;
            projection_views[eye].fov = views[eye].fov;
            projection_views[eye].subImage.swapchain = g_swapchains[eye].handle;
            projection_views[eye].subImage.imageRect.offset = {0, 0};
            projection_views[eye].subImage.imageRect.extent = {
                static_cast<s32>(g_swapchains[eye].width),
                static_cast<s32>(g_swapchains[eye].height),
            };
            projection_views[eye].subImage.imageArrayIndex = 0;
        }
        if (rendered && !g_logged_rendered_frame) {
            LOG_INFO(Lib_Hmd, "OpenXR rendered both eye swapchains");
            g_logged_rendered_frame = true;
        }
    }

    // The presenter's VkImage belongs to a reusable frame pool. RenderSwapchainImageLocked()
    // waits for both eye blits to finish, so it is now safe to let Present() recycle this frame.
    if (rendered && source_image != VK_NULL_HANDLE && source_generation != 0) {
        {
            std::scoped_lock source_lock{g_source_mutex};
            if (source_generation > g_consumed_source_generation) {
                g_consumed_source_generation = source_generation;
            }
        }
        g_source_cv.notify_all();
    }

    XrCompositionLayerProjection layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    layer.space = g_local_space;
    layer.viewCount = StereoViewCount;
    layer.views = projection_views.data();

    const XrCompositionLayerBaseHeader* layers[] = {
        reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer),
    };
    XrFrameEndInfo end_info{XR_TYPE_FRAME_END_INFO};
    end_info.displayTime = frame_state.predictedDisplayTime;
    end_info.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    end_info.layerCount = rendered ? 1 : 0;
    end_info.layers = rendered ? layers : nullptr;
    {
        // The OpenXR runtime may submit work to the graphics queue while ending the frame.
        std::scoped_lock queue_lock{*g_vk_queue_submit_mutex};
        const bool ended = XrSucceeded(xrEndFrame(g_session, &end_info), "xrEndFrame");
        if (ended) {
            ++g_submitted_frame_count;
            if (!g_logged_end_frame) {
                LOG_INFO(Lib_Hmd, "OpenXR xrEndFrame submitted: layerCount={}",
                         end_info.layerCount);
                g_logged_end_frame = true;
            } else if ((g_submitted_frame_count % 300) == 0) {
                LOG_INFO(Lib_Hmd, "OpenXR background loop submitted {} frames",
                         g_submitted_frame_count);
            }
        }
    }
    return true;
}

void OpenXRFrameThreadMain() {
    LOG_INFO(Lib_Hmd, "OpenXR background frame loop started");
    while (!g_frame_thread_stop.load(std::memory_order_acquire)) {
        if (g_frame_thread_stop.load(std::memory_order_relaxed)) {
            break;
        }

        // Session lifetime is safe here: DetachVulkan()/Shutdown() stop and join this thread
        // before destroying the OpenXR session. Holding g_mutex across xrWaitFrame starves
        // guest calls such as sceVrTrackerGetResult/GpuSubmit that need GetState().
        const bool runtime_paced = RunOpenXRFrameLocked();

        // xrWaitFrame paces the loop while the session is running. Before READY (and after
        // STOPPING), keep polling events without burning a CPU core.
        if (!runtime_paced) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    LOG_INFO(Lib_Hmd, "OpenXR background frame loop stopped");
}

void StartOpenXRFrameThreadLocked() {
    if (g_frame_thread.joinable()) {
        return;
    }
    g_frame_thread_stop.store(false, std::memory_order_release);
    g_frame_thread = std::thread{OpenXRFrameThreadMain};
}

void StopOpenXRFrameThread() {
    g_frame_thread_stop.store(true, std::memory_order_release);
    g_source_cv.notify_all();
    if (g_frame_thread.joinable()) {
        g_frame_thread.join();
    }
}
#endif

} // namespace

bool IsEnabled() {
    return EnvEnabled();
}

bool Initialize() {
    std::scoped_lock lock{g_mutex};
#ifndef SHADVR_ENABLE_OPENXR
    const bool was_enabled = g_state.enabled;
    g_state = State{};
    g_state.enabled = EnvEnabled();
    if (g_state.enabled && !was_enabled) {
        LOG_WARNING(Lib_Hmd, "SHADVR_OPENXR is set, but this build was compiled without OpenXR");
    }
    return false;
#else
    return InitializeLocked();
#endif
}

void Shutdown() {
#ifdef SHADVR_ENABLE_OPENXR
    StopOpenXRFrameThread();
#endif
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

std::vector<std::string> GetRequiredVulkanInstanceExtensions() {
#ifdef SHADVR_ENABLE_OPENXR
    std::scoped_lock lock{g_mutex};
    if (!InitializeLocked()) {
        return {};
    }
    return g_required_instance_extensions;
#else
    return {};
#endif
}

std::vector<std::string> GetRequiredVulkanDeviceExtensions() {
#ifdef SHADVR_ENABLE_OPENXR
    std::scoped_lock lock{g_mutex};
    if (!InitializeLocked()) {
        return {};
    }
    return g_required_device_extensions;
#else
    return {};
#endif
}

bool AttachVulkan(void* instance_handle, void* physical_device_handle, void* device_handle,
                  void* queue_handle, u32 queue_family_index, u32 queue_index,
                  std::mutex* queue_submit_mutex) {
#ifndef SHADVR_ENABLE_OPENXR
    return false;
#else
    const auto instance = static_cast<VkInstance>(instance_handle);
    const auto physical_device = static_cast<VkPhysicalDevice>(physical_device_handle);
    const auto device = static_cast<VkDevice>(device_handle);
    const auto queue = static_cast<VkQueue>(queue_handle);
    std::scoped_lock lock{g_mutex};
    if (!InitializeLocked()) {
        return false;
    }
    if (g_session != XR_NULL_HANDLE) {
        StartOpenXRFrameThreadLocked();
        return true;
    }
    if (instance == VK_NULL_HANDLE || physical_device == VK_NULL_HANDLE ||
        device == VK_NULL_HANDLE || queue == VK_NULL_HANDLE || queue_submit_mutex == nullptr) {
        LOG_WARNING(Lib_Hmd, "OpenXR Vulkan attachment received an invalid Vulkan handle");
        return false;
    }

    XrGraphicsRequirementsVulkanKHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN_KHR};
    if (!XrSucceeded(g_get_vulkan_graphics_requirements(g_instance, g_system, &requirements),
                     "xrGetVulkanGraphicsRequirementsKHR")) {
        return false;
    }

    VkPhysicalDevice runtime_device = VK_NULL_HANDLE;
    if (!XrSucceeded(g_get_vulkan_graphics_device(g_instance, g_system, instance, &runtime_device),
                     "xrGetVulkanGraphicsDeviceKHR")) {
        return false;
    }
    if (runtime_device != physical_device) {
        LOG_WARNING(Lib_Hmd,
                    "OpenXR runtime selected a different Vulkan physical device than shadPS4");
        return false;
    }

    constexpr XrVersion api_version = XR_MAKE_VERSION(1, 3, 0);
    if (api_version < requirements.minApiVersionSupported) {
        LOG_WARNING(Lib_Hmd,
                    "OpenXR requires Vulkan {}.{}.{}, but shadPS4 targets {}.{}.{}",
                    XR_VERSION_MAJOR(requirements.minApiVersionSupported),
                    XR_VERSION_MINOR(requirements.minApiVersionSupported),
                    XR_VERSION_PATCH(requirements.minApiVersionSupported),
                    XR_VERSION_MAJOR(api_version), XR_VERSION_MINOR(api_version),
                    XR_VERSION_PATCH(api_version));
        return false;
    }
    if (api_version > requirements.maxApiVersionSupported) {
        LOG_INFO(Lib_Hmd,
                 "shadPS4 Vulkan {}.{}.{} is newer than the runtime-tested maximum {}.{}.{}",
                 XR_VERSION_MAJOR(api_version), XR_VERSION_MINOR(api_version),
                 XR_VERSION_PATCH(api_version),
                 XR_VERSION_MAJOR(requirements.maxApiVersionSupported),
                 XR_VERSION_MINOR(requirements.maxApiVersionSupported),
                 XR_VERSION_PATCH(requirements.maxApiVersionSupported));
    }

    XrGraphicsBindingVulkanKHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
    binding.instance = instance;
    binding.physicalDevice = physical_device;
    binding.device = device;
    binding.queueFamilyIndex = queue_family_index;
    binding.queueIndex = queue_index;

    XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO};
    session_info.next = &binding;
    session_info.systemId = g_system;
    if (!XrSucceeded(xrCreateSession(g_instance, &session_info, &g_session), "xrCreateSession")) {
        return false;
    }

    XrReferenceSpaceCreateInfo space_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    space_info.poseInReferenceSpace.orientation.w = 1.0f;
    space_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    if (!XrSucceeded(xrCreateReferenceSpace(g_session, &space_info, &g_local_space),
                     "xrCreateReferenceSpace(local)")) {
        DestroySessionLocked();
        return false;
    }
    space_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    if (!XrSucceeded(xrCreateReferenceSpace(g_session, &space_info, &g_view_space),
                     "xrCreateReferenceSpace(view)")) {
        DestroySessionLocked();
        return false;
    }

    g_vk_instance = instance;
    g_vk_physical_device = physical_device;
    g_vk_device = device;
    g_vk_queue = queue;
    g_vk_queue_family = queue_family_index;
    g_vk_queue_index = queue_index;
    g_vk_queue_submit_mutex = queue_submit_mutex;

    if (!CreateCommandResourcesLocked() || !CreateSwapchainsLocked()) {
        DestroySessionLocked();
        return false;
    }

    g_state.session_ready = true;
    StartOpenXRFrameThreadLocked();
    LOG_INFO(Lib_Hmd, "OpenXR Vulkan session created successfully");
    return true;
#endif
}

void DetachVulkan() {
#ifdef SHADVR_ENABLE_OPENXR
    StopOpenXRFrameThread();
    std::scoped_lock lock{g_mutex};
    DestroySessionLocked();
#endif
}

void PumpFrame(void* source_image_handle, u32 source_width, u32 source_height,
               u32 source_format_value) {
#ifdef SHADVR_ENABLE_OPENXR
    if (source_image_handle == nullptr || source_width == 0 || source_height == 0) {
        return;
    }

    const VkImage presenter_image = static_cast<VkImage>(source_image_handle);
    const VkFormat source_format = static_cast<VkFormat>(source_format_value);
    if (!CopyPresenterFrameToMirror(presenter_image, source_width, source_height, source_format)) {
        LOG_WARNING(Lib_Hmd, "OpenXR failed to copy presenter frame into mirror source image");
        return;
    }

    std::unique_lock source_lock{g_source_mutex};
    g_latest_source_image = g_mirror_source_image;
    g_latest_source_width = source_width;
    g_latest_source_height = source_height;
    g_latest_source_format = source_format;
    const u64 generation = ++g_source_generation;

    if (!g_logged_pump_entry) {
        LOG_INFO(Lib_Hmd, "OpenXR cached presenter frame: {}x{}, Vulkan format {}",
                 source_width, source_height, source_format_value);
        g_logged_pump_entry = true;
    }

    const bool consumed = g_source_cv.wait_for(
        source_lock, std::chrono::milliseconds(250), [&] {
            return g_consumed_source_generation >= generation ||
                   g_frame_thread_stop.load(std::memory_order_acquire);
        });
    if (!consumed) {
        LOG_WARNING(Lib_Hmd,
                    "OpenXR kept presenter frame generation {} cached after copy wait timed out",
                    generation);
    }
#endif
}

} // namespace Libraries::Hmd::OpenXR
