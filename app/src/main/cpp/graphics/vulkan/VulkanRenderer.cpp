#ifndef VK_USE_PLATFORM_ANDROID_KHR
#define VK_USE_PLATFORM_ANDROID_KHR
#endif

#include "../RendererTypes.h"
#include "../common/DiskCache.h"
#include "../common/TestTexture.h"
#include "../performance/PerformanceController.h"
#include "../streaming/TextureUploadQueue.h"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstddef>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <limits>
#include <sstream>
#include <thread>
#include <utility>

namespace ogx::graphics {
namespace {

const char* ResultName(VkResult result) {
    switch (result) {
        case VK_SUCCESS: return "VK_SUCCESS";
        case VK_NOT_READY: return "VK_NOT_READY";
        case VK_TIMEOUT: return "VK_TIMEOUT";
        case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
        case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
        case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
        case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
        case VK_ERROR_MEMORY_MAP_FAILED: return "VK_ERROR_MEMORY_MAP_FAILED";
        case VK_ERROR_LAYER_NOT_PRESENT: return "VK_ERROR_LAYER_NOT_PRESENT";
        case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
        case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
        case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
        case VK_ERROR_SURFACE_LOST_KHR: return "VK_ERROR_SURFACE_LOST_KHR";
        case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR: return "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR";
        case VK_SUBOPTIMAL_KHR: return "VK_SUBOPTIMAL_KHR";
        case VK_ERROR_OUT_OF_DATE_KHR: return "VK_ERROR_OUT_OF_DATE_KHR";
        default: return "VK_UNKNOWN_RESULT";
    }
}

std::string ResultMessage(const char* operation, VkResult result) {
    std::ostringstream out;
    out << operation << " failed: " << ResultName(result)
        << " (" << static_cast<int>(result) << ").";
    return out.str();
}

bool HasDeviceExtension(VkPhysicalDevice device, const char* extensionName) {
    uint32_t count = 0;
    if (vkEnumerateDeviceExtensionProperties(device, nullptr, &count, nullptr) != VK_SUCCESS) {
        return false;
    }
    std::vector<VkExtensionProperties> extensions(count);
    if (vkEnumerateDeviceExtensionProperties(device, nullptr, &count, extensions.data()) != VK_SUCCESS) {
        return false;
    }
    return std::any_of(extensions.begin(), extensions.end(), [extensionName](const auto& item) {
        return std::strcmp(item.extensionName, extensionName) == 0;
    });
}


class VulkanSession {
public:
    bool Initialize(ANativeWindow* window,
                    const RendererConfig& config,
                    const std::vector<uint32_t>& vertexSpirv,
                    const std::vector<uint32_t>& fragmentSpirv,
                    std::string* error) {
        window_ = window;
        requestedInternalWidth_ = std::clamp(config.internalWidth, 320, 3840);
        requestedInternalHeight_ = std::clamp(config.internalHeight, 180, 2160);
        dynamicResolutionEnabled_ = config.dynamicResolutionEnabled;
        memoryBudget_ = performance::GpuMemoryBudget(config.gpuMemoryBudgetBytes);
        cacheDirectory_ = cache::MakeCacheDirectory(config.cacheDirectory);
        if (window_ == nullptr) {
            *error = "Android native window is null.";
            return false;
        }
        if (vertexSpirv.empty() || fragmentSpirv.empty()) {
            *error = "Vulkan SPIR-V shader assets are missing or empty.";
            return false;
        }

        if (!CreateInstance(error)) return false;
        if (!CreateSurface(error)) return false;
        if (!SelectPhysicalDevice(error)) return false;
        if (!CreateLogicalDevice(error)) return false;
        if (!CreateCommandPool(error)) return false;
        if (!CreateSyncObjects(error)) return false;
        if (!CreatePipelineCache(error)) return false;
        if (!CreateDiagnosticTextureResources(error)) return false;
        if (!CreateSwapchainAndPipeline(vertexSpirv, fragmentSpirv, error)) return false;
        return true;
    }

    bool DrawFrame(bool* requestRecreate, bool* didRender, std::string* error) {
        *requestRecreate = false;
        *didRender = false;
        VkResult waitResult = vkWaitForFences(device_, 1, &frameFence_, VK_TRUE, 100'000'000ULL);
        if (waitResult == VK_TIMEOUT) return true;
        if (waitResult != VK_SUCCESS) {
            *error = ResultMessage("vkWaitForFences", waitResult);
            return false;
        }

        uint32_t imageIndex = 0;
        VkResult acquireResult = vkAcquireNextImageKHR(
                device_, swapchain_, 100'000'000ULL,
                imageAvailable_, VK_NULL_HANDLE, &imageIndex);
        if (acquireResult == VK_ERROR_OUT_OF_DATE_KHR) {
            *requestRecreate = true;
            return true;
        }
        if (acquireResult == VK_TIMEOUT || acquireResult == VK_NOT_READY) {
            return true;
        }
        if (acquireResult != VK_SUCCESS && acquireResult != VK_SUBOPTIMAL_KHR) {
            *error = ResultMessage("vkAcquireNextImageKHR", acquireResult);
            return false;
        }
        if (acquireResult == VK_SUBOPTIMAL_KHR) *requestRecreate = true;

        VkResult resetFenceResult = vkResetFences(device_, 1, &frameFence_);
        if (resetFenceResult != VK_SUCCESS) {
            *error = ResultMessage("vkResetFences", resetFenceResult);
            return false;
        }
        VkResult resetCommandResult = vkResetCommandBuffer(commandBuffer_, 0);
        if (resetCommandResult != VK_SUCCESS) {
            *error = ResultMessage("vkResetCommandBuffer", resetCommandResult);
            return false;
        }

        VkCommandBufferBeginInfo beginInfo{};
        beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        VkResult beginResult = vkBeginCommandBuffer(commandBuffer_, &beginInfo);
        if (beginResult != VK_SUCCESS) {
            *error = ResultMessage("vkBeginCommandBuffer", beginResult);
            return false;
        }

        VkClearValue clearValue{};
        clearValue.color.float32[0] = 0.012f;
        clearValue.color.float32[1] = 0.026f;
        clearValue.color.float32[2] = 0.070f;
        clearValue.color.float32[3] = 1.0f;

        // Stage 2B: render at the selected internal resolution, not at the
        // Android surface resolution. The offscreen image is scaled on-GPU below.
        VkRenderPassBeginInfo renderPassBegin{};
        renderPassBegin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        renderPassBegin.renderPass = renderPass_;
        renderPassBegin.framebuffer = internalFramebuffer_;
        renderPassBegin.renderArea.offset = {0, 0};
        renderPassBegin.renderArea.extent = internalExtent_;
        renderPassBegin.clearValueCount = 1;
        renderPassBegin.pClearValues = &clearValue;
        vkCmdBeginRenderPass(commandBuffer_, &renderPassBegin, VK_SUBPASS_CONTENTS_INLINE);

        VkViewport viewport{};
        viewport.x = 0.0f;
        viewport.y = 0.0f;
        viewport.width = static_cast<float>(internalExtent_.width);
        viewport.height = static_cast<float>(internalExtent_.height);
        viewport.minDepth = 0.0f;
        viewport.maxDepth = 1.0f;
        VkRect2D scissor{{0, 0}, internalExtent_};
        vkCmdSetViewport(commandBuffer_, 0, 1, &viewport);
        vkCmdSetScissor(commandBuffer_, 0, 1, &scissor);
        vkCmdBindPipeline(commandBuffer_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
        vkCmdBindDescriptorSets(commandBuffer_, VK_PIPELINE_BIND_POINT_GRAPHICS,
                pipelineLayout_, 0, 1, &textureDescriptorSet_, 0, nullptr);
        vkCmdDraw(commandBuffer_, 3, 1, 0, 0);
        vkCmdEndRenderPass(commandBuffer_);

        VkImageMemoryBarrier sourceReady{};
        sourceReady.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        sourceReady.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        sourceReady.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        sourceReady.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        sourceReady.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        sourceReady.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        sourceReady.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        sourceReady.image = internalImage_;
        sourceReady.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        sourceReady.subresourceRange.baseMipLevel = 0;
        sourceReady.subresourceRange.levelCount = 1;
        sourceReady.subresourceRange.baseArrayLayer = 0;
        sourceReady.subresourceRange.layerCount = 1;
        vkCmdPipelineBarrier(commandBuffer_, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &sourceReady);

        VkImageMemoryBarrier destinationReady{};
        destinationReady.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        destinationReady.srcAccessMask = 0;
        destinationReady.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        destinationReady.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        destinationReady.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        destinationReady.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        destinationReady.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        destinationReady.image = swapchainImages_[imageIndex];
        destinationReady.subresourceRange = sourceReady.subresourceRange;
        vkCmdPipelineBarrier(commandBuffer_, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &destinationReady);

        VkClearColorValue background{};
        background.float32[0] = 0.006f;
        background.float32[1] = 0.010f;
        background.float32[2] = 0.022f;
        background.float32[3] = 1.0f;
        vkCmdClearColorImage(commandBuffer_, swapchainImages_[imageIndex],
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &background, 1,
                &destinationReady.subresourceRange);

        const VkRect2D destinationRect = FitAspectRect(swapchainExtent_, internalExtent_);
        VkImageBlit blit{};
        blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blit.srcSubresource.mipLevel = 0;
        blit.srcSubresource.baseArrayLayer = 0;
        blit.srcSubresource.layerCount = 1;
        blit.srcOffsets[0] = {0, 0, 0};
        blit.srcOffsets[1] = {static_cast<int32_t>(internalExtent_.width),
                static_cast<int32_t>(internalExtent_.height), 1};
        blit.dstSubresource = blit.srcSubresource;
        blit.dstOffsets[0] = {destinationRect.offset.x, destinationRect.offset.y, 0};
        blit.dstOffsets[1] = {
                destinationRect.offset.x + static_cast<int32_t>(destinationRect.extent.width),
                destinationRect.offset.y + static_cast<int32_t>(destinationRect.extent.height), 1};
        vkCmdBlitImage(commandBuffer_, internalImage_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                swapchainImages_[imageIndex], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                1, &blit, blitFilter_);

        VkImageMemoryBarrier presentReady{};
        presentReady.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        presentReady.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        presentReady.dstAccessMask = 0;
        presentReady.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        presentReady.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        presentReady.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        presentReady.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        presentReady.image = swapchainImages_[imageIndex];
        presentReady.subresourceRange = sourceReady.subresourceRange;
        vkCmdPipelineBarrier(commandBuffer_, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &presentReady);

        VkResult endResult = vkEndCommandBuffer(commandBuffer_);
        if (endResult != VK_SUCCESS) {
            *error = ResultMessage("vkEndCommandBuffer", endResult);
            return false;
        }

        const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        VkSubmitInfo submitInfo{};
        submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submitInfo.waitSemaphoreCount = 1;
        submitInfo.pWaitSemaphores = &imageAvailable_;
        submitInfo.pWaitDstStageMask = &waitStage;
        submitInfo.commandBufferCount = 1;
        submitInfo.pCommandBuffers = &commandBuffer_;
        submitInfo.signalSemaphoreCount = 1;
        submitInfo.pSignalSemaphores = &renderFinished_;
        VkResult submitResult = vkQueueSubmit(graphicsQueue_, 1, &submitInfo, frameFence_);
        if (submitResult != VK_SUCCESS) {
            *error = ResultMessage("vkQueueSubmit", submitResult);
            return false;
        }

        VkPresentInfoKHR presentInfo{};
        presentInfo.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        presentInfo.waitSemaphoreCount = 1;
        presentInfo.pWaitSemaphores = &renderFinished_;
        presentInfo.swapchainCount = 1;
        presentInfo.pSwapchains = &swapchain_;
        presentInfo.pImageIndices = &imageIndex;
        VkResult presentResult = vkQueuePresentKHR(presentQueue_, &presentInfo);
        if (presentResult == VK_ERROR_OUT_OF_DATE_KHR || presentResult == VK_SUBOPTIMAL_KHR) {
            *requestRecreate = true;
            return true;
        }
        if (presentResult != VK_SUCCESS) {
            *error = ResultMessage("vkQueuePresentKHR", presentResult);
            return false;
        }
        *didRender = true;
        return true;
    }

    bool Recreate(const std::vector<uint32_t>& vertexSpirv,
                  const std::vector<uint32_t>& fragmentSpirv,
                  std::string* error) {
        if (device_ == VK_NULL_HANDLE) return false;
        vkDeviceWaitIdle(device_);
        CleanupSwapchain();
        return CreateSwapchainAndPipeline(vertexSpirv, fragmentSpirv, error);
    }

    bool ResizeInternalTarget(int width, int height, std::string* error) {
        if (device_ == VK_NULL_HANDLE || width <= 0 || height <= 0) {
            if (error) *error = "Invalid Vulkan internal-resolution resize request.";
            return false;
        }
        vkDeviceWaitIdle(device_);
        const int previousWidth = requestedInternalWidth_;
        const int previousHeight = requestedInternalHeight_;
        DestroyInternalTarget();
        requestedInternalWidth_ = std::clamp(width, 320, 3840);
        requestedInternalHeight_ = std::clamp(height, 180, 2160);
        std::string resizeError;
        if (CreateInternalRenderTarget(&resizeError)
                && CreateInternalFramebuffer(&resizeError)) {
            return true;
        }

        DestroyInternalTarget();
        requestedInternalWidth_ = previousWidth;
        requestedInternalHeight_ = previousHeight;
        std::string restoreError;
        if (!CreateInternalRenderTarget(&restoreError)
                || !CreateInternalFramebuffer(&restoreError)) {
            if (error) *error = "Vulkan target resize failed (" + resizeError
                    + ") and previous target could not be restored (" + restoreError + ").";
            return false;
        }
        if (error) *error = "Vulkan target resize rejected; previous render target restored: " + resizeError;
        return false;
    }

    VkExtent2D InternalExtent() const { return internalExtent_; }
    bool DynamicResolutionEnabled() const { return dynamicResolutionEnabled_; }

    std::string DeviceName() const {
        std::ostringstream out;
        out << deviceProperties_.deviceName << " | Vulkan "
            << VK_VERSION_MAJOR(deviceProperties_.apiVersion) << '.'
            << VK_VERSION_MINOR(deviceProperties_.apiVersion) << '.'
            << VK_VERSION_PATCH(deviceProperties_.apiVersion)
            << " | internal " << internalExtent_.width << 'x' << internalExtent_.height
            << " -> surface " << swapchainExtent_.width << 'x' << swapchainExtent_.height
            << " | blit " << (blitFilter_ == VK_FILTER_LINEAR ? "linear" : "nearest")
            << " | pipeline cache " << pipelineCacheStatus_
            << " | texture asset cache " << textureCacheEntryCount_ << " item(s), "
            << textureCacheBytes_ / 1024U << " KiB payload ("
            << (textureFilter_ == VK_FILTER_LINEAR ? "linear" : "nearest") << ")"
            << " | OGX GPU budget " << (memoryBudget_.UsedBytes() / (1024U * 1024U))
            << "/" << (memoryBudget_.BudgetBytes() / (1024U * 1024U)) << " MiB";
        if (internalExtent_.width != static_cast<uint32_t>(requestedInternalWidth_)
                || internalExtent_.height != static_cast<uint32_t>(requestedInternalHeight_)) {
            out << " | target clamped by GPU limits";
        }
        return out.str();
    }

    void Destroy() {
        if (device_ != VK_NULL_HANDLE) {
            vkDeviceWaitIdle(device_);
            CleanupSwapchain();
            SavePipelineCache();
            DestroyDiagnosticTextureResources();
            if (pipelineCache_ != VK_NULL_HANDLE) {
                vkDestroyPipelineCache(device_, pipelineCache_, nullptr);
                pipelineCache_ = VK_NULL_HANDLE;
            }
            if (commandBuffer_ != VK_NULL_HANDLE && commandPool_ != VK_NULL_HANDLE) {
                vkFreeCommandBuffers(device_, commandPool_, 1, &commandBuffer_);
                commandBuffer_ = VK_NULL_HANDLE;
            }
            if (imageAvailable_ != VK_NULL_HANDLE) vkDestroySemaphore(device_, imageAvailable_, nullptr);
            if (renderFinished_ != VK_NULL_HANDLE) vkDestroySemaphore(device_, renderFinished_, nullptr);
            if (frameFence_ != VK_NULL_HANDLE) vkDestroyFence(device_, frameFence_, nullptr);
            if (commandPool_ != VK_NULL_HANDLE) vkDestroyCommandPool(device_, commandPool_, nullptr);
            vkDestroyDevice(device_, nullptr);
            device_ = VK_NULL_HANDLE;
        }
        if (surface_ != VK_NULL_HANDLE && instance_ != VK_NULL_HANDLE) {
            vkDestroySurfaceKHR(instance_, surface_, nullptr);
            surface_ = VK_NULL_HANDLE;
        }
        if (instance_ != VK_NULL_HANDLE) {
            vkDestroyInstance(instance_, nullptr);
            instance_ = VK_NULL_HANDLE;
        }
    }

    ~VulkanSession() { Destroy(); }

private:
#pragma pack(push, 1)
    struct PipelineCacheDiskHeader {
        char magic[8];
        uint32_t version;
        uint32_t vendorId;
        uint32_t deviceId;
        uint32_t driverVersion;
        uint8_t pipelineCacheUuid[VK_UUID_SIZE];
        uint64_t payloadBytes;
    };
#pragma pack(pop)
    static_assert(sizeof(PipelineCacheDiskHeader) == 48);

    bool CreatePipelineCache(std::string* error) {
        std::string cachePath;
        if (!cacheDirectory_.empty()) cachePath = cache::JoinPath(cacheDirectory_, "vulkan_pipeline_cache.bin");

        std::vector<uint8_t> diskBytes;
        VkPipelineCacheCreateInfo createInfo{};
        createInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
        if (!cachePath.empty() && cache::ReadFile(cachePath, &diskBytes)
                && diskBytes.size() >= sizeof(PipelineCacheDiskHeader)) {
            PipelineCacheDiskHeader header{};
            std::memcpy(&header, diskBytes.data(), sizeof(header));
            const bool valid = std::memcmp(header.magic, "OGXVKPC1", 8) == 0
                    && header.version == 1U
                    && header.vendorId == deviceProperties_.vendorID
                    && header.deviceId == deviceProperties_.deviceID
                    && header.driverVersion == deviceProperties_.driverVersion
                    && std::memcmp(header.pipelineCacheUuid, deviceProperties_.pipelineCacheUUID,
                            VK_UUID_SIZE) == 0
                    && header.payloadBytes == diskBytes.size() - sizeof(header)
                    && header.payloadBytes <= 64U * 1024U * 1024U;
            if (valid && header.payloadBytes > 0U) {
                createInfo.initialDataSize = static_cast<size_t>(header.payloadBytes);
                createInfo.pInitialData = diskBytes.data() + sizeof(header);
            }
        }

        VkResult result = vkCreatePipelineCache(device_, &createInfo, nullptr, &pipelineCache_);
        if (result != VK_SUCCESS && createInfo.initialDataSize != 0) {
            // A driver may still reject a cache blob after the vendor/device/UUID checks.
            // Treat it as a cache miss and create a clean cache instead of failing rendering.
            if (pipelineCache_ != VK_NULL_HANDLE) {
                vkDestroyPipelineCache(device_, pipelineCache_, nullptr);
                pipelineCache_ = VK_NULL_HANDLE;
            }
            createInfo.initialDataSize = 0;
            createInfo.pInitialData = nullptr;
            result = vkCreatePipelineCache(device_, &createInfo, nullptr, &pipelineCache_);
        }
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkCreatePipelineCache", result);
            return false;
        }
        pipelineCacheStatus_ = createInfo.initialDataSize > 0 ? "HIT" : "MISS";
        return true;
    }

    void SavePipelineCache() {
        if (device_ == VK_NULL_HANDLE || pipelineCache_ == VK_NULL_HANDLE || cacheDirectory_.empty()) return;
        size_t dataSize = 0;
        VkResult result = vkGetPipelineCacheData(device_, pipelineCache_, &dataSize, nullptr);
        if (result != VK_SUCCESS || dataSize == 0 || dataSize > 64U * 1024U * 1024U) return;
        std::vector<uint8_t> payload(dataSize);
        result = vkGetPipelineCacheData(device_, pipelineCache_, &dataSize, payload.data());
        if (result != VK_SUCCESS || dataSize == 0) return;
        payload.resize(dataSize);

        PipelineCacheDiskHeader header{};
        std::memcpy(header.magic, "OGXVKPC1", 8);
        header.version = 1U;
        header.vendorId = deviceProperties_.vendorID;
        header.deviceId = deviceProperties_.deviceID;
        header.driverVersion = deviceProperties_.driverVersion;
        std::memcpy(header.pipelineCacheUuid, deviceProperties_.pipelineCacheUUID, VK_UUID_SIZE);
        header.payloadBytes = payload.size();
        std::vector<uint8_t> bytes(sizeof(header) + payload.size());
        std::memcpy(bytes.data(), &header, sizeof(header));
        std::memcpy(bytes.data() + sizeof(header), payload.data(), payload.size());
        const std::string path = cache::JoinPath(cacheDirectory_, "vulkan_pipeline_cache.bin");
        if (cache::WriteFileAtomically(path, bytes.data(), bytes.size())) {
            pipelineCacheStatus_ += " (saved)";
        }
    }

    bool CreateDiagnosticTextureResources(std::string* error) {
        const RgbaTextureData sourceTexture = MakeDiagnosticTexture();
        streaming::TextureUploadQueue uploadQueue(2U * 1024U * 1024U);
        streaming::TextureUploadRequest uploadRequest;
        uploadRequest.key = cache::Hash64(sourceTexture.pixels.data(), sourceTexture.pixels.size());
        uploadRequest.width = sourceTexture.width;
        uploadRequest.height = sourceTexture.height;
        uploadRequest.rgba8 = sourceTexture.pixels;
        if (!uploadQueue.Enqueue(std::move(uploadRequest))) {
            *error = "Vulkan texture staging queue rejected the diagnostic texture.";
            return false;
        }
        streaming::TextureUploadRequest queuedTexture;
        if (!uploadQueue.TryPop(&queuedTexture)) {
            *error = "Vulkan texture staging queue unexpectedly returned empty.";
            return false;
        }
        RgbaTextureData texture;
        texture.width = queuedTexture.width;
        texture.height = queuedTexture.height;
        texture.pixels = std::move(queuedTexture.rgba8);
        textureCacheBytes_ = texture.pixels.size();
        textureCacheEntryCount_ = 1;
        if (textureCacheBytes_ > textureMemoryBudgetBytes_) {
            *error = "Diagnostic texture exceeds the configured Vulkan texture budget.";
            return false;
        }
        if (!memoryBudget_.Reserve("diagnostic-texture", textureCacheBytes_)) {
            *error = "Diagnostic texture exceeds OGX's tracked GPU-memory budget.";
            return false;
        }

        VkFormatProperties formatProperties{};
        vkGetPhysicalDeviceFormatProperties(physicalDevice_, VK_FORMAT_R8G8B8A8_UNORM,
                &formatProperties);
        if ((formatProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) == 0) {
            *error = "Selected Vulkan device does not support sampled RGBA8 textures.";
            return false;
        }
        textureFilter_ = (formatProperties.optimalTilingFeatures
                & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0
                ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;

        VkBuffer stagingBuffer = VK_NULL_HANDLE;
        VkDeviceMemory stagingMemory = VK_NULL_HANDLE;
        VkBufferCreateInfo bufferInfo{};
        bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufferInfo.size = texture.pixels.size();
        bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VkResult result = vkCreateBuffer(device_, &bufferInfo, nullptr, &stagingBuffer);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkCreateBuffer(texture staging)", result);
            return false;
        }

        VkMemoryRequirements bufferRequirements{};
        vkGetBufferMemoryRequirements(device_, stagingBuffer, &bufferRequirements);
        uint32_t hostMemoryType = FindMemoryType(bufferRequirements.memoryTypeBits,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        bool stagingCoherent = true;
        if (hostMemoryType == UINT32_MAX) {
            hostMemoryType = FindMemoryType(bufferRequirements.memoryTypeBits,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
            stagingCoherent = false;
        }
        if (hostMemoryType == UINT32_MAX) {
            vkDestroyBuffer(device_, stagingBuffer, nullptr);
            *error = "No host-visible Vulkan memory type is available for texture staging.";
            return false;
        }
        VkMemoryAllocateInfo stagingAllocation{};
        stagingAllocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        stagingAllocation.allocationSize = bufferRequirements.size;
        stagingAllocation.memoryTypeIndex = hostMemoryType;
        result = vkAllocateMemory(device_, &stagingAllocation, nullptr, &stagingMemory);
        if (result != VK_SUCCESS) {
            vkDestroyBuffer(device_, stagingBuffer, nullptr);
            *error = ResultMessage("vkAllocateMemory(texture staging)", result);
            return false;
        }
        result = vkBindBufferMemory(device_, stagingBuffer, stagingMemory, 0);
        if (result != VK_SUCCESS) {
            vkFreeMemory(device_, stagingMemory, nullptr);
            vkDestroyBuffer(device_, stagingBuffer, nullptr);
            *error = ResultMessage("vkBindBufferMemory(texture staging)", result);
            return false;
        }
        void* mapped = nullptr;
        result = vkMapMemory(device_, stagingMemory, 0, VK_WHOLE_SIZE, 0, &mapped);
        if (result != VK_SUCCESS || mapped == nullptr) {
            vkFreeMemory(device_, stagingMemory, nullptr);
            vkDestroyBuffer(device_, stagingBuffer, nullptr);
            *error = ResultMessage("vkMapMemory(texture staging)", result);
            return false;
        }
        std::memcpy(mapped, texture.pixels.data(), texture.pixels.size());
        if (!stagingCoherent) {
            VkMappedMemoryRange flushRange{};
            flushRange.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
            flushRange.memory = stagingMemory;
            flushRange.offset = 0;
            flushRange.size = VK_WHOLE_SIZE;
            result = vkFlushMappedMemoryRanges(device_, 1, &flushRange);
            if (result != VK_SUCCESS) {
                vkUnmapMemory(device_, stagingMemory);
                vkFreeMemory(device_, stagingMemory, nullptr);
                vkDestroyBuffer(device_, stagingBuffer, nullptr);
                *error = ResultMessage("vkFlushMappedMemoryRanges(texture staging)", result);
                return false;
            }
        }
        vkUnmapMemory(device_, stagingMemory);

        VkImageCreateInfo imageInfo{};
        imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        imageInfo.imageType = VK_IMAGE_TYPE_2D;
        imageInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
        imageInfo.extent = {texture.width, texture.height, 1};
        imageInfo.mipLevels = 1;
        imageInfo.arrayLayers = 1;
        imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
        imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
        imageInfo.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        result = vkCreateImage(device_, &imageInfo, nullptr, &diagnosticTextureImage_);
        if (result != VK_SUCCESS) {
            vkFreeMemory(device_, stagingMemory, nullptr);
            vkDestroyBuffer(device_, stagingBuffer, nullptr);
            *error = ResultMessage("vkCreateImage(diagnostic texture)", result);
            return false;
        }
        VkMemoryRequirements imageRequirements{};
        vkGetImageMemoryRequirements(device_, diagnosticTextureImage_, &imageRequirements);
        if (!memoryBudget_.Reserve("diagnostic-texture", imageRequirements.size)) {
            vkFreeMemory(device_, stagingMemory, nullptr);
            vkDestroyBuffer(device_, stagingBuffer, nullptr);
            *error = "Vulkan diagnostic texture allocation exceeds OGX's tracked GPU-memory budget.";
            return false;
        }
        uint32_t deviceMemoryType = FindMemoryType(imageRequirements.memoryTypeBits,
                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (deviceMemoryType == UINT32_MAX) deviceMemoryType = FindMemoryType(imageRequirements.memoryTypeBits, 0);
        if (deviceMemoryType == UINT32_MAX) {
            vkFreeMemory(device_, stagingMemory, nullptr);
            vkDestroyBuffer(device_, stagingBuffer, nullptr);
            *error = "No compatible Vulkan memory type for diagnostic texture.";
            return false;
        }
        VkMemoryAllocateInfo imageAllocation{};
        imageAllocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        imageAllocation.allocationSize = imageRequirements.size;
        imageAllocation.memoryTypeIndex = deviceMemoryType;
        result = vkAllocateMemory(device_, &imageAllocation, nullptr, &diagnosticTextureMemory_);
        if (result != VK_SUCCESS) {
            vkFreeMemory(device_, stagingMemory, nullptr);
            vkDestroyBuffer(device_, stagingBuffer, nullptr);
            *error = ResultMessage("vkAllocateMemory(diagnostic texture)", result);
            return false;
        }
        result = vkBindImageMemory(device_, diagnosticTextureImage_, diagnosticTextureMemory_, 0);
        if (result != VK_SUCCESS) {
            vkFreeMemory(device_, stagingMemory, nullptr);
            vkDestroyBuffer(device_, stagingBuffer, nullptr);
            *error = ResultMessage("vkBindImageMemory(diagnostic texture)", result);
            return false;
        }

        VkCommandBuffer uploadCommand = VK_NULL_HANDLE;
        VkCommandBufferAllocateInfo commandAllocate{};
        commandAllocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        commandAllocate.commandPool = commandPool_;
        commandAllocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        commandAllocate.commandBufferCount = 1;
        result = vkAllocateCommandBuffers(device_, &commandAllocate, &uploadCommand);
        if (result != VK_SUCCESS) {
            vkFreeMemory(device_, stagingMemory, nullptr);
            vkDestroyBuffer(device_, stagingBuffer, nullptr);
            *error = ResultMessage("vkAllocateCommandBuffers(texture upload)", result);
            return false;
        }
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        result = vkBeginCommandBuffer(uploadCommand, &begin);
        if (result == VK_SUCCESS) {
            VkImageMemoryBarrier toTransfer{};
            toTransfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            toTransfer.srcAccessMask = 0;
            toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            toTransfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            toTransfer.image = diagnosticTextureImage_;
            toTransfer.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(uploadCommand, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &toTransfer);

            VkBufferImageCopy copy{};
            copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.imageExtent = {texture.width, texture.height, 1};
            vkCmdCopyBufferToImage(uploadCommand, stagingBuffer, diagnosticTextureImage_,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);

            VkImageMemoryBarrier toShader{};
            toShader.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            toShader.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            toShader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            toShader.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            toShader.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            toShader.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            toShader.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            toShader.image = diagnosticTextureImage_;
            toShader.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(uploadCommand, VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &toShader);
            result = vkEndCommandBuffer(uploadCommand);
        }
        if (result == VK_SUCCESS) {
            VkSubmitInfo submit{};
            submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &uploadCommand;
            result = vkQueueSubmit(graphicsQueue_, 1, &submit, VK_NULL_HANDLE);
            if (result == VK_SUCCESS) result = vkQueueWaitIdle(graphicsQueue_);
        }
        vkFreeCommandBuffers(device_, commandPool_, 1, &uploadCommand);
        vkFreeMemory(device_, stagingMemory, nullptr);
        vkDestroyBuffer(device_, stagingBuffer, nullptr);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("Vulkan diagnostic texture upload", result);
            return false;
        }

        VkImageViewCreateInfo viewInfo{};
        viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewInfo.image = diagnosticTextureImage_;
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
        viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        result = vkCreateImageView(device_, &viewInfo, nullptr, &diagnosticTextureView_);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkCreateImageView(diagnostic texture)", result);
            return false;
        }

        VkSamplerCreateInfo samplerInfo{};
        samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        samplerInfo.magFilter = textureFilter_;
        samplerInfo.minFilter = textureFilter_;
        samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        samplerInfo.maxAnisotropy = 1.0f;
        samplerInfo.maxLod = 0.0f;
        result = vkCreateSampler(device_, &samplerInfo, nullptr, &diagnosticTextureSampler_);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkCreateSampler(diagnostic texture)", result);
            return false;
        }

        VkDescriptorSetLayoutBinding binding{};
        binding.binding = 0;
        binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        binding.descriptorCount = 1;
        binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        VkDescriptorSetLayoutCreateInfo layoutInfo{};
        layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        layoutInfo.bindingCount = 1;
        layoutInfo.pBindings = &binding;
        result = vkCreateDescriptorSetLayout(device_, &layoutInfo, nullptr, &textureDescriptorSetLayout_);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkCreateDescriptorSetLayout(texture)", result);
            return false;
        }

        VkDescriptorPoolSize poolSize{};
        poolSize.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        poolSize.descriptorCount = 1;
        VkDescriptorPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        poolInfo.maxSets = 1;
        poolInfo.poolSizeCount = 1;
        poolInfo.pPoolSizes = &poolSize;
        result = vkCreateDescriptorPool(device_, &poolInfo, nullptr, &textureDescriptorPool_);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkCreateDescriptorPool(texture)", result);
            return false;
        }
        VkDescriptorSetAllocateInfo setAllocate{};
        setAllocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        setAllocate.descriptorPool = textureDescriptorPool_;
        setAllocate.descriptorSetCount = 1;
        setAllocate.pSetLayouts = &textureDescriptorSetLayout_;
        result = vkAllocateDescriptorSets(device_, &setAllocate, &textureDescriptorSet_);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkAllocateDescriptorSets(texture)", result);
            return false;
        }
        VkDescriptorImageInfo imageDescriptor{};
        imageDescriptor.sampler = diagnosticTextureSampler_;
        imageDescriptor.imageView = diagnosticTextureView_;
        imageDescriptor.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = textureDescriptorSet_;
        write.dstBinding = 0;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &imageDescriptor;
        vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
        return true;
    }

    void DestroyDiagnosticTextureResources() {
        if (device_ == VK_NULL_HANDLE) return;
        if (textureDescriptorPool_ != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(device_, textureDescriptorPool_, nullptr);
            textureDescriptorPool_ = VK_NULL_HANDLE;
            textureDescriptorSet_ = VK_NULL_HANDLE;
        }
        if (textureDescriptorSetLayout_ != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(device_, textureDescriptorSetLayout_, nullptr);
            textureDescriptorSetLayout_ = VK_NULL_HANDLE;
        }
        if (diagnosticTextureSampler_ != VK_NULL_HANDLE) {
            vkDestroySampler(device_, diagnosticTextureSampler_, nullptr);
            diagnosticTextureSampler_ = VK_NULL_HANDLE;
        }
        if (diagnosticTextureView_ != VK_NULL_HANDLE) {
            vkDestroyImageView(device_, diagnosticTextureView_, nullptr);
            diagnosticTextureView_ = VK_NULL_HANDLE;
        }
        if (diagnosticTextureImage_ != VK_NULL_HANDLE) {
            vkDestroyImage(device_, diagnosticTextureImage_, nullptr);
            diagnosticTextureImage_ = VK_NULL_HANDLE;
        }
        if (diagnosticTextureMemory_ != VK_NULL_HANDLE) {
            vkFreeMemory(device_, diagnosticTextureMemory_, nullptr);
            diagnosticTextureMemory_ = VK_NULL_HANDLE;
        }
        memoryBudget_.Release("diagnostic-texture");
        textureCacheBytes_ = 0;
        textureCacheEntryCount_ = 0;
    }

    bool CreateInstance(std::string* error) {
        const char* extensions[] = {
            VK_KHR_SURFACE_EXTENSION_NAME,
            VK_KHR_ANDROID_SURFACE_EXTENSION_NAME
        };
        VkApplicationInfo appInfo{};
        appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        appInfo.pApplicationName = "OGX Mobile Renderer Test";
        appInfo.applicationVersion = VK_MAKE_VERSION(0, 2, 0);
        appInfo.pEngineName = "OGX Graphics Foundation";
        appInfo.engineVersion = VK_MAKE_VERSION(0, 2, 0);
        appInfo.apiVersion = VK_API_VERSION_1_0;

        VkInstanceCreateInfo createInfo{};
        createInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        createInfo.pApplicationInfo = &appInfo;
        createInfo.enabledExtensionCount = 2;
        createInfo.ppEnabledExtensionNames = extensions;

        VkResult result = vkCreateInstance(&createInfo, nullptr, &instance_);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkCreateInstance", result);
            return false;
        }
        return true;
    }

    bool CreateSurface(std::string* error) {
        VkAndroidSurfaceCreateInfoKHR createInfo{};
        createInfo.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR;
        createInfo.window = window_;
        VkResult result = vkCreateAndroidSurfaceKHR(instance_, &createInfo, nullptr, &surface_);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkCreateAndroidSurfaceKHR", result);
            return false;
        }
        return true;
    }

    bool SelectPhysicalDevice(std::string* error) {
        uint32_t deviceCount = 0;
        VkResult result = vkEnumeratePhysicalDevices(instance_, &deviceCount, nullptr);
        if (result != VK_SUCCESS || deviceCount == 0) {
            *error = result == VK_SUCCESS
                    ? "No Vulkan physical devices were reported by this Android device."
                    : ResultMessage("vkEnumeratePhysicalDevices", result);
            return false;
        }

        std::vector<VkPhysicalDevice> devices(deviceCount);
        result = vkEnumeratePhysicalDevices(instance_, &deviceCount, devices.data());
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkEnumeratePhysicalDevices(list)", result);
            return false;
        }

        for (VkPhysicalDevice candidate : devices) {
            if (!HasDeviceExtension(candidate, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) continue;

            uint32_t familyCount = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &familyCount, nullptr);
            std::vector<VkQueueFamilyProperties> families(familyCount);
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &familyCount, families.data());

            // Stage 2 intentionally requires one queue family for both graphics and presentation.
            // This keeps the single-frame synchronization model simple and portable. A device
            // without a common family can still use the OpenGL ES backend or a later multi-queue path.
            for (uint32_t i = 0; i < familyCount; ++i) {
                if (families[i].queueCount == 0
                        || (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0) continue;
                VkBool32 canPresent = VK_FALSE;
                if (vkGetPhysicalDeviceSurfaceSupportKHR(candidate, i, surface_, &canPresent) == VK_SUCCESS
                        && canPresent == VK_TRUE) {
                    physicalDevice_ = candidate;
                    graphicsQueueFamily_ = i;
                    presentQueueFamily_ = i;
                    vkGetPhysicalDeviceProperties(physicalDevice_, &deviceProperties_);
                    return true;
                }
            }
        }

        *error = "No Vulkan GPU found with a queue family that supports both graphics and Android surface presentation plus VK_KHR_swapchain.";
        return false;
    }

    bool CreateLogicalDevice(std::string* error) {
        const float priority = 1.0f;
        VkDeviceQueueCreateInfo queueInfo{};
        queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queueInfo.queueFamilyIndex = graphicsQueueFamily_;
        queueInfo.queueCount = 1;
        queueInfo.pQueuePriorities = &priority;

        const char* extensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
        VkPhysicalDeviceFeatures features{};
        VkDeviceCreateInfo createInfo{};
        createInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        createInfo.queueCreateInfoCount = 1;
        createInfo.pQueueCreateInfos = &queueInfo;
        createInfo.enabledExtensionCount = 1;
        createInfo.ppEnabledExtensionNames = extensions;
        createInfo.pEnabledFeatures = &features;

        VkResult result = vkCreateDevice(physicalDevice_, &createInfo, nullptr, &device_);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkCreateDevice", result);
            return false;
        }
        vkGetDeviceQueue(device_, graphicsQueueFamily_, 0, &graphicsQueue_);
        presentQueue_ = graphicsQueue_;
        if (graphicsQueue_ == VK_NULL_HANDLE) {
            *error = "Vulkan returned a null graphics/presentation queue.";
            return false;
        }
        return true;
    }

    bool CreateCommandPool(std::string* error) {
        VkCommandPoolCreateInfo createInfo{};
        createInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        createInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        createInfo.queueFamilyIndex = graphicsQueueFamily_;
        VkResult result = vkCreateCommandPool(device_, &createInfo, nullptr, &commandPool_);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkCreateCommandPool", result);
            return false;
        }

        VkCommandBufferAllocateInfo allocateInfo{};
        allocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocateInfo.commandPool = commandPool_;
        allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocateInfo.commandBufferCount = 1;
        result = vkAllocateCommandBuffers(device_, &allocateInfo, &commandBuffer_);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkAllocateCommandBuffers", result);
            return false;
        }
        return true;
    }

    bool CreateSyncObjects(std::string* error) {
        VkSemaphoreCreateInfo semaphoreInfo{};
        semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        VkResult result = vkCreateSemaphore(device_, &semaphoreInfo, nullptr, &imageAvailable_);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkCreateSemaphore(imageAvailable)", result);
            return false;
        }
        result = vkCreateSemaphore(device_, &semaphoreInfo, nullptr, &renderFinished_);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkCreateSemaphore(renderFinished)", result);
            return false;
        }
        VkFenceCreateInfo fenceInfo{};
        fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        result = vkCreateFence(device_, &fenceInfo, nullptr, &frameFence_);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkCreateFence", result);
            return false;
        }
        return true;
    }

    bool CreateSwapchainAndPipeline(const std::vector<uint32_t>& vertexSpirv,
                                    const std::vector<uint32_t>& fragmentSpirv,
                                    std::string* error) {
        VkSurfaceCapabilitiesKHR capabilities{};
        VkResult result = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
                physicalDevice_, surface_, &capabilities);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkGetPhysicalDeviceSurfaceCapabilitiesKHR", result);
            return false;
        }
        if ((capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) == 0) {
            *error = "The selected Android surface does not support transfer-destination swapchain images; offscreen scaling is unavailable.";
            return false;
        }

        uint32_t formatCount = 0;
        result = vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice_, surface_, &formatCount, nullptr);
        if (result != VK_SUCCESS || formatCount == 0) {
            *error = result == VK_SUCCESS ? "The Android surface exposes no Vulkan formats."
                                          : ResultMessage("vkGetPhysicalDeviceSurfaceFormatsKHR", result);
            return false;
        }
        std::vector<VkSurfaceFormatKHR> formats(formatCount);
        result = vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice_, surface_, &formatCount, formats.data());
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkGetPhysicalDeviceSurfaceFormatsKHR(list)", result);
            return false;
        }

        VkSurfaceFormatKHR chosenFormat = formats.front();
        for (const auto& format : formats) {
            if (format.format == VK_FORMAT_R8G8B8A8_UNORM
                    || format.format == VK_FORMAT_B8G8R8A8_UNORM) {
                chosenFormat = format;
                break;
            }
        }
        if (formats.size() == 1 && formats[0].format == VK_FORMAT_UNDEFINED) {
            chosenFormat.format = VK_FORMAT_R8G8B8A8_UNORM;
            chosenFormat.colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        }
        swapchainFormat_ = chosenFormat.format;

        VkExtent2D extent{};
        if (capabilities.currentExtent.width != UINT32_MAX) {
            extent = capabilities.currentExtent;
        } else {
            extent.width = static_cast<uint32_t>(std::max(1, ANativeWindow_getWidth(window_)));
            extent.height = static_cast<uint32_t>(std::max(1, ANativeWindow_getHeight(window_)));
            extent.width = std::clamp(extent.width,
                    capabilities.minImageExtent.width, capabilities.maxImageExtent.width);
            extent.height = std::clamp(extent.height,
                    capabilities.minImageExtent.height, capabilities.maxImageExtent.height);
        }
        if (extent.width == 0 || extent.height == 0) {
            *error = "Android surface currently has zero width or height.";
            return false;
        }
        swapchainExtent_ = extent;

        uint32_t imageCount = capabilities.minImageCount + 1;
        if (capabilities.maxImageCount > 0 && imageCount > capabilities.maxImageCount) {
            imageCount = capabilities.maxImageCount;
        }
        if (imageCount < capabilities.minImageCount) imageCount = capabilities.minImageCount;

        VkCompositeAlphaFlagBitsKHR compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        const VkCompositeAlphaFlagBitsKHR compositeCandidates[] = {
            VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
            VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
            VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR,
            VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR
        };
        for (VkCompositeAlphaFlagBitsKHR candidate : compositeCandidates) {
            if ((capabilities.supportedCompositeAlpha & candidate) != 0) {
                compositeAlpha = candidate;
                break;
            }
        }

        uint32_t familyIndices[] = {graphicsQueueFamily_, presentQueueFamily_};
        VkSwapchainCreateInfoKHR swapchainInfo{};
        swapchainInfo.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
        swapchainInfo.surface = surface_;
        swapchainInfo.minImageCount = imageCount;
        swapchainInfo.imageFormat = swapchainFormat_;
        swapchainInfo.imageColorSpace = chosenFormat.colorSpace;
        swapchainInfo.imageExtent = swapchainExtent_;
        swapchainInfo.imageArrayLayers = 1;
        swapchainInfo.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (graphicsQueueFamily_ != presentQueueFamily_) {
            swapchainInfo.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
            swapchainInfo.queueFamilyIndexCount = 2;
            swapchainInfo.pQueueFamilyIndices = familyIndices;
        } else {
            swapchainInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        }
        swapchainInfo.preTransform = capabilities.currentTransform;
        swapchainInfo.compositeAlpha = compositeAlpha;
        swapchainInfo.presentMode = VK_PRESENT_MODE_FIFO_KHR;
        swapchainInfo.clipped = VK_TRUE;
        swapchainInfo.oldSwapchain = VK_NULL_HANDLE;
        result = vkCreateSwapchainKHR(device_, &swapchainInfo, nullptr, &swapchain_);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkCreateSwapchainKHR", result);
            return false;
        }

        uint32_t swapImageCount = 0;
        result = vkGetSwapchainImagesKHR(device_, swapchain_, &swapImageCount, nullptr);
        if (result != VK_SUCCESS || swapImageCount == 0) {
            *error = result == VK_SUCCESS ? "Vulkan created a swapchain without images."
                                          : ResultMessage("vkGetSwapchainImagesKHR", result);
            return false;
        }
        swapchainImages_.resize(swapImageCount);
        result = vkGetSwapchainImagesKHR(device_, swapchain_, &swapImageCount, swapchainImages_.data());
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkGetSwapchainImagesKHR(list)", result);
            return false;
        }

        if (!CreateRenderPass(error)) return false;
        if (!CreateInternalRenderTarget(error)) return false;
        if (!CreateInternalFramebuffer(error)) return false;
        if (!CreateGraphicsPipeline(vertexSpirv, fragmentSpirv, error)) return false;
        return true;
    }

    bool CreateRenderPass(std::string* error) {
        VkAttachmentDescription colorAttachment{};
        colorAttachment.format = swapchainFormat_;
        colorAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
        colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        colorAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        colorAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        colorAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        colorAttachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

        VkAttachmentReference colorReference{};
        colorReference.attachment = 0;
        colorReference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &colorReference;

        VkSubpassDependency dependency{};
        dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
        dependency.dstSubpass = 0;
        dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

        VkRenderPassCreateInfo createInfo{};
        createInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        createInfo.attachmentCount = 1;
        createInfo.pAttachments = &colorAttachment;
        createInfo.subpassCount = 1;
        createInfo.pSubpasses = &subpass;
        createInfo.dependencyCount = 1;
        createInfo.pDependencies = &dependency;
        VkResult result = vkCreateRenderPass(device_, &createInfo, nullptr, &renderPass_);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkCreateRenderPass", result);
            return false;
        }
        return true;
    }

    uint32_t FindMemoryType(uint32_t typeFilter, VkMemoryPropertyFlags properties) const {
        VkPhysicalDeviceMemoryProperties memoryProperties{};
        vkGetPhysicalDeviceMemoryProperties(physicalDevice_, &memoryProperties);
        for (uint32_t i = 0; i < memoryProperties.memoryTypeCount; ++i) {
            const bool typeMatches = (typeFilter & (1U << i)) != 0;
            const bool propertiesMatch = (memoryProperties.memoryTypes[i].propertyFlags & properties)
                    == properties;
            if (typeMatches && propertiesMatch) return i;
        }
        return UINT32_MAX;
    }

    static VkRect2D FitAspectRect(VkExtent2D surface, VkExtent2D source) {
        if (surface.width == 0 || surface.height == 0 || source.width == 0 || source.height == 0) {
            return VkRect2D{{0, 0}, {1, 1}};
        }
        const double sourceAspect = static_cast<double>(source.width) / source.height;
        const double surfaceAspect = static_cast<double>(surface.width) / surface.height;
        uint32_t width = surface.width;
        uint32_t height = surface.height;
        if (surfaceAspect > sourceAspect) {
            width = static_cast<uint32_t>(static_cast<double>(surface.height) * sourceAspect);
        } else {
            height = static_cast<uint32_t>(static_cast<double>(surface.width) / sourceAspect);
        }
        width = std::max(1U, width);
        height = std::max(1U, height);
        return VkRect2D{
            {static_cast<int32_t>((surface.width - width) / 2U),
             static_cast<int32_t>((surface.height - height) / 2U)},
            {width, height}
        };
    }

    bool CreateInternalRenderTarget(std::string* error) {
        VkFormatProperties formatProperties{};
        vkGetPhysicalDeviceFormatProperties(physicalDevice_, swapchainFormat_, &formatProperties);
        const VkFormatFeatureFlags features = formatProperties.optimalTilingFeatures;
        if ((features & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) == 0
                || (features & VK_FORMAT_FEATURE_BLIT_SRC_BIT) == 0
                || (features & VK_FORMAT_FEATURE_BLIT_DST_BIT) == 0) {
            *error = "Selected Vulkan surface format does not support color-attachment and blit operations.";
            return false;
        }
        blitFilter_ = (features & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0
                ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;

        VkImageFormatProperties imageProperties{};
        const VkResult imageSupport = vkGetPhysicalDeviceImageFormatProperties(
                physicalDevice_, swapchainFormat_, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                0, &imageProperties);
        if (imageSupport != VK_SUCCESS) {
            *error = ResultMessage("vkGetPhysicalDeviceImageFormatProperties(internal target)", imageSupport);
            return false;
        }
        const uint32_t maxImageDimension = deviceProperties_.limits.maxImageDimension2D;
        const uint32_t maxViewportWidth = deviceProperties_.limits.maxViewportDimensions[0];
        const uint32_t maxViewportHeight = deviceProperties_.limits.maxViewportDimensions[1];
        const uint32_t maxWidth = std::min({maxImageDimension, maxViewportWidth,
                deviceProperties_.limits.maxFramebufferWidth, imageProperties.maxExtent.width});
        const uint32_t maxHeight = std::min({maxImageDimension, maxViewportHeight,
                deviceProperties_.limits.maxFramebufferHeight, imageProperties.maxExtent.height});
        const size_t requestedBytes = static_cast<size_t>(requestedInternalWidth_)
                * static_cast<size_t>(requestedInternalHeight_) * 4U;
        const size_t availableBudget = memoryBudget_.AvailableBytes();
        const float budgetScale = requestedBytes == 0 || requestedBytes <= availableBudget
                ? 1.0f : static_cast<float>(std::sqrt(
                    static_cast<double>(availableBudget) / static_cast<double>(requestedBytes)));
        const float scale = std::min({1.0f,
                static_cast<float>(maxWidth) / static_cast<float>(requestedInternalWidth_),
                static_cast<float>(maxHeight) / static_cast<float>(requestedInternalHeight_),
                budgetScale});
        internalExtent_.width = std::max(1U, static_cast<uint32_t>(requestedInternalWidth_ * scale));
        internalExtent_.height = std::max(1U, static_cast<uint32_t>(requestedInternalHeight_ * scale));
        const size_t internalBytes = static_cast<size_t>(internalExtent_.width)
                * static_cast<size_t>(internalExtent_.height) * 4U;
        if (!memoryBudget_.Reserve("offscreen-render-target", internalBytes)) {
            *error = "Vulkan offscreen target exceeds OGX's tracked GPU-memory budget.";
            return false;
        }

        VkImageCreateInfo imageInfo{};
        imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        imageInfo.imageType = VK_IMAGE_TYPE_2D;
        imageInfo.format = swapchainFormat_;
        imageInfo.extent = {internalExtent_.width, internalExtent_.height, 1};
        imageInfo.mipLevels = 1;
        imageInfo.arrayLayers = 1;
        imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
        imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
        imageInfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkResult result = vkCreateImage(device_, &imageInfo, nullptr, &internalImage_);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkCreateImage(internal render target)", result);
            return false;
        }

        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(device_, internalImage_, &requirements);
        if (!memoryBudget_.Reserve("offscreen-render-target", requirements.size)) {
            *error = "Vulkan image memory requirements exceed OGX's tracked GPU-memory budget.";
            return false;
        }
        uint32_t memoryType = FindMemoryType(requirements.memoryTypeBits,
                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (memoryType == UINT32_MAX) {
            // Some integrated/mobile drivers expose only a compatible unified-memory type.
            // Use it as a portability fallback rather than rejecting the device outright.
            memoryType = FindMemoryType(requirements.memoryTypeBits, 0);
        }
        if (memoryType == UINT32_MAX) {
            *error = "No compatible Vulkan memory type is available for the internal render target.";
            return false;
        }
        VkMemoryAllocateInfo allocation{};
        allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = memoryType;
        result = vkAllocateMemory(device_, &allocation, nullptr, &internalImageMemory_);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkAllocateMemory(internal render target)", result);
            return false;
        }
        result = vkBindImageMemory(device_, internalImage_, internalImageMemory_, 0);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkBindImageMemory(internal render target)", result);
            return false;
        }

        VkImageViewCreateInfo viewInfo{};
        viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewInfo.image = internalImage_;
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = swapchainFormat_;
        viewInfo.components = {
            VK_COMPONENT_SWIZZLE_IDENTITY,
            VK_COMPONENT_SWIZZLE_IDENTITY,
            VK_COMPONENT_SWIZZLE_IDENTITY,
            VK_COMPONENT_SWIZZLE_IDENTITY
        };
        viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        viewInfo.subresourceRange.baseMipLevel = 0;
        viewInfo.subresourceRange.levelCount = 1;
        viewInfo.subresourceRange.baseArrayLayer = 0;
        viewInfo.subresourceRange.layerCount = 1;
        result = vkCreateImageView(device_, &viewInfo, nullptr, &internalImageView_);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkCreateImageView(internal render target)", result);
            return false;
        }
        return true;
    }

    bool CreateInternalFramebuffer(std::string* error) {
        VkFramebufferCreateInfo framebufferInfo{};
        framebufferInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        framebufferInfo.renderPass = renderPass_;
        framebufferInfo.attachmentCount = 1;
        framebufferInfo.pAttachments = &internalImageView_;
        framebufferInfo.width = internalExtent_.width;
        framebufferInfo.height = internalExtent_.height;
        framebufferInfo.layers = 1;
        VkResult result = vkCreateFramebuffer(device_, &framebufferInfo, nullptr,
                &internalFramebuffer_);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkCreateFramebuffer(internal render target)", result);
            return false;
        }
        return true;
    }

    bool CreateGraphicsPipeline(const std::vector<uint32_t>& vertexSpirv,
                                const std::vector<uint32_t>& fragmentSpirv,
                                std::string* error) {
        VkShaderModule vertexShader = VK_NULL_HANDLE;
        VkShaderModule fragmentShader = VK_NULL_HANDLE;
        auto createShader = [this, error](const std::vector<uint32_t>& code,
                                          VkShaderModule* output,
                                          const char* label) -> bool {
            VkShaderModuleCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
            info.codeSize = code.size() * sizeof(uint32_t);
            info.pCode = code.data();
            VkResult result = vkCreateShaderModule(device_, &info, nullptr, output);
            if (result != VK_SUCCESS) {
                *error = ResultMessage(label, result);
                return false;
            }
            return true;
        };

        if (!createShader(vertexSpirv, &vertexShader, "vkCreateShaderModule(vertex)")) return false;
        if (!createShader(fragmentSpirv, &fragmentShader, "vkCreateShaderModule(fragment)")) {
            vkDestroyShaderModule(device_, vertexShader, nullptr);
            return false;
        }

        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vertexShader;
        stages[0].pName = "main";
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = fragmentShader;
        stages[1].pName = "main";

        VkPipelineVertexInputStateCreateInfo vertexInput{};
        vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
        inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

        VkPipelineViewportStateCreateInfo viewportState{};
        viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        viewportState.viewportCount = 1;
        viewportState.scissorCount = 1;

        VkPipelineRasterizationStateCreateInfo rasterization{};
        rasterization.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rasterization.polygonMode = VK_POLYGON_MODE_FILL;
        rasterization.cullMode = VK_CULL_MODE_NONE;
        rasterization.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rasterization.lineWidth = 1.0f;

        VkPipelineMultisampleStateCreateInfo multisample{};
        multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

        VkPipelineColorBlendAttachmentState blendAttachment{};
        blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT
                | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo colorBlend{};
        colorBlend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        colorBlend.attachmentCount = 1;
        colorBlend.pAttachments = &blendAttachment;

        const VkDynamicState dynamicStates[] = {
            VK_DYNAMIC_STATE_VIEWPORT,
            VK_DYNAMIC_STATE_SCISSOR
        };
        VkPipelineDynamicStateCreateInfo dynamicState{};
        dynamicState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dynamicState.dynamicStateCount = 2;
        dynamicState.pDynamicStates = dynamicStates;

        VkPipelineLayoutCreateInfo layoutInfo{};
        layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        layoutInfo.setLayoutCount = 1;
        layoutInfo.pSetLayouts = &textureDescriptorSetLayout_;
        VkResult result = vkCreatePipelineLayout(device_, &layoutInfo, nullptr, &pipelineLayout_);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkCreatePipelineLayout", result);
            vkDestroyShaderModule(device_, vertexShader, nullptr);
            vkDestroyShaderModule(device_, fragmentShader, nullptr);
            return false;
        }

        VkGraphicsPipelineCreateInfo pipelineInfo{};
        pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        pipelineInfo.stageCount = 2;
        pipelineInfo.pStages = stages;
        pipelineInfo.pVertexInputState = &vertexInput;
        pipelineInfo.pInputAssemblyState = &inputAssembly;
        pipelineInfo.pViewportState = &viewportState;
        pipelineInfo.pRasterizationState = &rasterization;
        pipelineInfo.pMultisampleState = &multisample;
        pipelineInfo.pColorBlendState = &colorBlend;
        pipelineInfo.pDynamicState = &dynamicState;
        pipelineInfo.layout = pipelineLayout_;
        pipelineInfo.renderPass = renderPass_;
        pipelineInfo.subpass = 0;

        result = vkCreateGraphicsPipelines(device_, pipelineCache_, 1,
                &pipelineInfo, nullptr, &pipeline_);
        vkDestroyShaderModule(device_, vertexShader, nullptr);
        vkDestroyShaderModule(device_, fragmentShader, nullptr);
        if (result != VK_SUCCESS) {
            *error = ResultMessage("vkCreateGraphicsPipelines", result);
            return false;
        }
        return true;
    }

    void DestroyInternalTarget() {
        if (device_ == VK_NULL_HANDLE) return;
        if (internalFramebuffer_ != VK_NULL_HANDLE) {
            vkDestroyFramebuffer(device_, internalFramebuffer_, nullptr);
            internalFramebuffer_ = VK_NULL_HANDLE;
        }
        if (internalImageView_ != VK_NULL_HANDLE) {
            vkDestroyImageView(device_, internalImageView_, nullptr);
            internalImageView_ = VK_NULL_HANDLE;
        }
        if (internalImage_ != VK_NULL_HANDLE) {
            vkDestroyImage(device_, internalImage_, nullptr);
            internalImage_ = VK_NULL_HANDLE;
        }
        if (internalImageMemory_ != VK_NULL_HANDLE) {
            vkFreeMemory(device_, internalImageMemory_, nullptr);
            internalImageMemory_ = VK_NULL_HANDLE;
        }
        memoryBudget_.Release("offscreen-render-target");
    }

    void CleanupSwapchain() {
        if (device_ == VK_NULL_HANDLE) return;
        DestroyInternalTarget();
        if (pipeline_ != VK_NULL_HANDLE) {
            vkDestroyPipeline(device_, pipeline_, nullptr);
            pipeline_ = VK_NULL_HANDLE;
        }
        if (pipelineLayout_ != VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(device_, pipelineLayout_, nullptr);
            pipelineLayout_ = VK_NULL_HANDLE;
        }
        if (renderPass_ != VK_NULL_HANDLE) {
            vkDestroyRenderPass(device_, renderPass_, nullptr);
            renderPass_ = VK_NULL_HANDLE;
        }
        swapchainImages_.clear();
        if (swapchain_ != VK_NULL_HANDLE) {
            vkDestroySwapchainKHR(device_, swapchain_, nullptr);
            swapchain_ = VK_NULL_HANDLE;
        }
    }

    ANativeWindow* window_ = nullptr;
    std::string cacheDirectory_;
    std::string pipelineCacheStatus_ = "disabled";
    size_t textureMemoryBudgetBytes_ = 8U * 1024U * 1024U;
    size_t textureCacheBytes_ = 0;
    size_t textureCacheEntryCount_ = 0;
    VkFilter textureFilter_ = VK_FILTER_LINEAR;
    performance::GpuMemoryBudget memoryBudget_{64U * 1024U * 1024U};
    bool dynamicResolutionEnabled_ = false;
    VkInstance instance_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice physicalDevice_ = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties deviceProperties_{};
    uint32_t graphicsQueueFamily_ = 0;
    uint32_t presentQueueFamily_ = 0;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue graphicsQueue_ = VK_NULL_HANDLE;
    VkQueue presentQueue_ = VK_NULL_HANDLE;
    VkCommandPool commandPool_ = VK_NULL_HANDLE;
    VkCommandBuffer commandBuffer_ = VK_NULL_HANDLE;
    VkSemaphore imageAvailable_ = VK_NULL_HANDLE;
    VkSemaphore renderFinished_ = VK_NULL_HANDLE;
    VkFence frameFence_ = VK_NULL_HANDLE;
    VkPipelineCache pipelineCache_ = VK_NULL_HANDLE;
    VkImage diagnosticTextureImage_ = VK_NULL_HANDLE;
    VkDeviceMemory diagnosticTextureMemory_ = VK_NULL_HANDLE;
    VkImageView diagnosticTextureView_ = VK_NULL_HANDLE;
    VkSampler diagnosticTextureSampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout textureDescriptorSetLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool textureDescriptorPool_ = VK_NULL_HANDLE;
    VkDescriptorSet textureDescriptorSet_ = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat swapchainFormat_ = VK_FORMAT_UNDEFINED;
    VkExtent2D swapchainExtent_{};
    VkExtent2D internalExtent_{};
    int requestedInternalWidth_ = 924;
    int requestedInternalHeight_ = 520;
    VkFilter blitFilter_ = VK_FILTER_LINEAR;
    std::vector<VkImage> swapchainImages_;
    VkImage internalImage_ = VK_NULL_HANDLE;
    VkDeviceMemory internalImageMemory_ = VK_NULL_HANDLE;
    VkImageView internalImageView_ = VK_NULL_HANDLE;
    VkFramebuffer internalFramebuffer_ = VK_NULL_HANDLE;
    VkRenderPass renderPass_ = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
};

}  // namespace

bool VulkanRenderer::Run(ANativeWindow* window,
                         const RendererConfig& config,
                         const std::vector<uint32_t>& vertexSpirv,
                         const std::vector<uint32_t>& fragmentSpirv,
                         const StopPredicate& shouldStop,
                         const StatusCallback& status) {
    VulkanSession session;
    std::string error;
    if (!session.Initialize(window, config, vertexSpirv, fragmentSpirv, &error)) {
        if (status) status("Vulkan initialization failed: " + error);
        return false;
    }

    const int fpsLimit = (config.fpsLimit >= 15 && config.fpsLimit <= 120)
            ? config.fpsLimit : 30;
    const VkExtent2D initialExtent = session.InternalExtent();
    const size_t budgetForResolution = config.gpuMemoryBudgetBytes > 16U * 1024U
            ? config.gpuMemoryBudgetBytes - 16U * 1024U : config.gpuMemoryBudgetBytes;
    performance::AdaptiveResolutionController resolutionController(
            static_cast<int>(initialExtent.width), static_cast<int>(initialExtent.height),
            fpsLimit, config.dynamicResolutionEnabled, budgetForResolution);
    performance::FramePacer framePacer(fpsLimit, config.enableFramePacing);

    std::string deviceName = session.DeviceName();
    if (status) status("RUNNING | Vulkan | " + deviceName);
    auto fpsWindowStart = std::chrono::steady_clock::now();
    uint32_t frameCount = 0;
    double latestFrameMs = 0.0;

    while (!shouldStop()) {
        const auto frameStart = std::chrono::steady_clock::now();
        bool recreate = false;
        bool didRender = false;
        if (!session.DrawFrame(&recreate, &didRender, &error)) {
            if (status) status("Vulkan rendering stopped: " + error);
            return false;
        }
        if (recreate) {
            if (ANativeWindow_getWidth(window) <= 0 || ANativeWindow_getHeight(window) <= 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
                continue;
            }
            if (!session.Recreate(vertexSpirv, fragmentSpirv, &error)) {
                if (status) status("Vulkan swapchain recreation failed: " + error);
                return false;
            }
            deviceName = session.DeviceName();
        }

        if (didRender) {
            ++frameCount;
            const auto renderedAt = std::chrono::steady_clock::now();
            latestFrameMs = std::chrono::duration<double, std::milli>(renderedAt - frameStart).count();
            const performance::ResolutionDecision decision =
                    resolutionController.ObserveFrame(latestFrameMs);
            if (decision.changed) {
                std::string resizeError;
                if (session.ResizeInternalTarget(decision.width, decision.height, &resizeError)) {
                    deviceName = session.DeviceName();
                    if (status) status("INFO | Vulkan adaptive internal resolution changed to "
                            + std::to_string(decision.width) + "x"
                            + std::to_string(decision.height) + ".");
                } else {
                    resolutionController.Disable();
                    if (status) status("WARNING | Vulkan DRS resize rejected; " + resizeError
                            + " | DRS disabled to preserve the last valid target.");
                }
            }
        }

        const auto now = std::chrono::steady_clock::now();
        if (now - fpsWindowStart >= std::chrono::seconds(1)) {
            const double fps = static_cast<double>(frameCount)
                    / std::chrono::duration<double>(now - fpsWindowStart).count();
            std::ostringstream text;
            text.setf(std::ios::fixed);
            text.precision(1);
            const VkExtent2D extent = session.InternalExtent();
            text << "RUNNING | Vulkan | " << deviceName << " | " << fps << " FPS"
                 << " | frame " << latestFrameMs << " ms"
                 << " | DRS " << (resolutionController.Enabled() ? "ON" : "OFF")
                 << " " << (resolutionController.Scale() * 100.0f) << "%"
                 << " | internal " << extent.width << 'x' << extent.height;
            if (status) status(text.str());
            frameCount = 0;
            fpsWindowStart = now;
        }
        framePacer.Pace();
    }

    if (status) status("STOPPED | Vulkan renderer released.");
    return true;
}

}  // namespace ogx::graphics
