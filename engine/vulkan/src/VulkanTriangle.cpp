#include <owl/vulkan/VulkanTriangle.h>

#include "SDLWindowAccess.h"
#include "VulkanAllocator.h"
#include "VulkanDevice.h"
#include "VulkanFrame.h"
#include "VulkanImGuiRenderer.h"
#include "VulkanInstance.h"
#include "VulkanSurface.h"
#include "VulkanSwapchain.h"
#include "VulkanTexturedQuadPipeline.h"
#include "VulkanTrianglePipeline.h"

#include <SDL3/SDL_video.h>
#include <owl/foundation/Log.h>
#include <owl/platform/Window.h>

#include <cstdio>
#include <exception>
#include <limits>
#include <utility>

namespace owl::vulkan
{
    struct VulkanTriangle::Impl
    {
        enum class SampleMode
        {
            Clear,
            Triangle,
            Texture,
        };

        owl::platform::Window* window = nullptr;
        VulkanInstance instance;
        VulkanSurface surface;
        VulkanDevice device;
        VulkanAllocator allocator;
        VulkanSwapchain swapchain;
        VulkanFrameResources frames;
        VulkanTrianglePipeline triangle;
        VulkanTexturedQuadPipeline texture;
        VulkanImGuiRenderer debugUi;
        SampleMode mode = SampleMode::Clear;
        VulkanTriangleStats stats;
        std::uint64_t timestampMask = 0;
        double timestampPeriodNs = 0.0;
        VkExtent2D lastRequestedExtent{};
        std::size_t frameIndex = 0;
        bool recreateRequested = true;
        bool failed = false;
        bool deviceLost = false;
        std::string failure;

        ~Impl() noexcept
        {
            bool drained = false;
            try
            {
                std::string error;
                drained = WaitIdle(error);
            }
            catch (...)
            {
                // The native final drain below does not allocate or emit C++ diagnostics.
            }
            if (!drained && DrainForDestructionNoexcept() == DestructionDrain::Unresolved)
            {
                std::fputs("OwlEngine fatal: unresolved Vulkan work during renderer teardown\n",
                           stderr);
                std::terminate();
            }
        }

        enum class DestructionDrain
        {
            Complete,
            DeviceLost,
            Unresolved,
        };

        DestructionDrain DrainForDestructionNoexcept() noexcept
        {
            if (!device.IsValid())
                return triangle.DrainUploadForDestruction() == VK_SUCCESS &&
                               texture.DrainUploadForDestruction() == VK_SUCCESS
                           ? DestructionDrain::Complete
                           : DestructionDrain::Unresolved;
            if (deviceLost)
            {
                triangle.MarkUploadDeviceLostForDestruction();
                texture.MarkUploadDeviceLostForDestruction();
                return DestructionDrain::DeviceLost;
            }

            const auto classify = [&](const VkResult result)
            {
                if (result == VK_ERROR_DEVICE_LOST)
                {
                    deviceLost = true;
                    triangle.MarkUploadDeviceLostForDestruction();
                    texture.MarkUploadDeviceLostForDestruction();
                    return DestructionDrain::DeviceLost;
                }
                return result == VK_SUCCESS ? DestructionDrain::Complete
                                            : DestructionDrain::Unresolved;
            };

            bool unresolved = false;
            if (const auto result = triangle.DrainUploadForDestruction(); result != VK_SUCCESS)
            {
                if (classify(result) == DestructionDrain::DeviceLost)
                    return DestructionDrain::DeviceLost;
                unresolved = true;
            }
            if (const auto result = texture.DrainUploadForDestruction(); result != VK_SUCCESS)
            {
                if (classify(result) == DestructionDrain::DeviceLost)
                    return DestructionDrain::DeviceLost;
                unresolved = true;
            }

            const auto drainFence = [&](const VkFence fence, const bool pending)
            {
                if (!pending)
                    return DestructionDrain::Complete;
                if (fence == VK_NULL_HANDLE)
                    return DestructionDrain::Unresolved;
                const auto result = vkWaitForFences(device.Get(), 1, &fence, VK_TRUE,
                                                    std::numeric_limits<std::uint64_t>::max());
                return classify(result);
            };
            const auto submitted = frames.progress.SubmittedSerial();
            if (submitted > frames.progress.CompletedSerial())
            {
                const auto result = frames.WaitForSubmission(submitted);
                if (classify(result) == DestructionDrain::DeviceLost)
                    return DestructionDrain::DeviceLost;
                frames.progress.RecordCompletion(submitted, result);
                unresolved = unresolved || result != VK_SUCCESS;
            }
            for (auto& slot : frames.slots)
            {
                const auto status = drainFence(slot.acquired, slot.acquisitionPending);
                if (status == DestructionDrain::DeviceLost)
                    return status;
                if (status == DestructionDrain::Complete)
                    slot.acquisitionPending = false;
                unresolved = unresolved || status == DestructionDrain::Unresolved;
            }
            for (auto& image : frames.images)
            {
                if (image.presentPending && !device.HasPresentFences())
                {
                    unresolved = true;
                    continue;
                }
                const auto status = drainFence(image.released, image.presentPending);
                if (status == DestructionDrain::DeviceLost)
                    return status;
                if (status == DestructionDrain::Complete)
                    image.presentPending = false;
                unresolved = unresolved || status == DestructionDrain::Unresolved;
            }
            if (!unresolved)
                return DestructionDrain::Complete;

            const auto idleStatus = classify(vkDeviceWaitIdle(device.Get()));
            if (idleStatus != DestructionDrain::Complete)
                return idleStatus;
            // Device idle proves graphics submissions, including the startup copy and draw
            // submissions. Acquire and present fences still need their own WSI completion proof.
            triangle.MarkUploadCompleteAfterQueueIdleForDestruction();
            texture.MarkUploadCompleteAfterQueueIdleForDestruction();
            frames.progress.RecordCompletion(submitted, VK_SUCCESS);
            for (auto& slot : frames.slots)
            {
                const auto status = drainFence(slot.acquired, slot.acquisitionPending);
                if (status != DestructionDrain::Complete)
                    return status;
                slot.acquisitionPending = false;
            }
            for (auto& image : frames.images)
            {
                if (!device.HasPresentFences())
                {
                    // Existing compatibility contract: device idle is the best available proof.
                    image.presentPending = false;
                    continue;
                }
                const auto status = drainFence(image.released, image.presentPending);
                if (status != DestructionDrain::Complete)
                    return status;
                image.presentPending = false;
            }
            return DestructionDrain::Complete;
        }

        bool Check(const VkResult result, const char* operation, std::string& error)
        {
            if (result == VK_SUCCESS)
                return true;
            failed = true;
            deviceLost = deviceLost || result == VK_ERROR_DEVICE_LOST;
            failure = std::string{operation} + " failed with VkResult " +
                      std::to_string(static_cast<int>(result));
            error = failure;
            owl::foundation::LogMessage(owl::foundation::LogLevel::Error, "Vulkan", error);
            return false;
        }

        bool WaitFence(const VkFence fence, const char* operation, std::string& error)
        {
            return Check(vkWaitForFences(device.Get(), 1, &fence, VK_TRUE,
                                         std::numeric_limits<std::uint64_t>::max()),
                         operation, error);
        }

        bool WaitSlot(VulkanFrameSlot& slot, std::string& error)
        {
            if (frames.progress.CompletedSerial() < frames.progress.SubmittedSerial())
            {
                std::uint64_t observed = 0;
                if (!Check(vkGetSemaphoreCounterValue(device.Get(), frames.submissionTimeline,
                                                      &observed),
                           "vkGetSemaphoreCounterValue(frame)", error))
                    return false;
                frames.progress.RecordCompletion(observed, VK_SUCCESS);
                if (slot.submissionSerial > frames.progress.CompletedSerial())
                {
                    if (!Check(frames.WaitForSubmission(slot.submissionSerial),
                               "vkWaitSemaphores(frame)", error))
                        return false;
                    frames.progress.RecordCompletion(slot.submissionSerial, VK_SUCCESS);
                }
                texture.CollectRetiredTextures(frames.progress.CompletedSerial());
            }
            // A completed slot owns these results until its next command buffer resets the pair.
            // WaitIdle can visit slots out of serial order. Publish only newer measurements.
            if (frames.timestampQueries && slot.submissionSerial > stats.gpuTimingSerial)
            {
                std::array<std::uint64_t, 2> ticks{};
                const auto result = vkGetQueryPoolResults(
                    device.Get(), frames.timestampQueries, slot.firstTimestampQuery, 2,
                    sizeof(ticks), ticks.data(), sizeof(ticks[0]), VK_QUERY_RESULT_64_BIT);
                if (result == VK_SUCCESS)
                {
                    const auto elapsedTicks = (ticks[1] - ticks[0]) & timestampMask;
                    stats.gpuFrameMilliseconds =
                        static_cast<double>(elapsedTicks) * timestampPeriodNs / 1'000'000.0;
                    stats.gpuTimingSerial = slot.submissionSerial;
                }
                else if (result != VK_NOT_READY)
                    return Check(result, "vkGetQueryPoolResults(frame timestamps)", error);
            }
            if (slot.acquisitionPending)
            {
                if (!WaitFence(slot.acquired, "vkWaitForFences(acquire)", error) ||
                    !Check(vkResetFences(device.Get(), 1, &slot.acquired), "vkResetFences(acquire)",
                           error))
                    return false;
                slot.acquisitionPending = false;
            }
            return true;
        }

        bool WaitPresent(VulkanPresentImage& image, std::string& error)
        {
            if (image.presentPending && device.HasPresentFences())
            {
                if (!WaitFence(image.released, "vkWaitForFences(present)", error) ||
                    !Check(vkResetFences(device.Get(), 1, &image.released),
                           "vkResetFences(present)", error))
                    return false;
                image.presentPending = false;
            }
            return true;
        }

        bool WaitIdle(std::string& error)
        {
            error.clear();
            if (!device.IsValid())
                return true;
            if (deviceLost)
            {
                error = failure;
                return false;
            }
            auto uploadResult = triangle.WaitForUpload(error);
            if (uploadResult == VK_SUCCESS)
                uploadResult = texture.WaitForUpload(error);
            if (uploadResult != VK_SUCCESS)
            {
                failed = true;
                deviceLost = deviceLost || uploadResult == VK_ERROR_DEVICE_LOST;
                if (deviceLost)
                    failure = error;
                return false;
            }
            for (auto& slot : frames.slots)
                if (!WaitSlot(slot, error))
                    return false;
            if (!failed && mode == SampleMode::Texture &&
                !Check(texture.ProcessTextureReplacement(
                           device, frames.progress.CompletedSerial(), error),
                       "ProcessTextureReplacement", error))
                return false;
            bool anyPresent = false;
            for (auto& image : frames.images)
            {
                anyPresent = anyPresent || image.presentPending;
                if (!WaitPresent(image, error))
                    return false;
            }
            if (anyPresent && !device.HasPresentFences())
            {
                // Compatibility only: core WaitIdle does not strictly prove WSI resource release.
                if (!Check(vkDeviceWaitIdle(device.Get()), "vkDeviceWaitIdle(present fallback)",
                           error))
                    return false;
                for (auto& image : frames.images)
                    image.presentPending = false;
            }
            return true;
        }

        SwapchainUpdateResult Recreate(const VkExtent2D extent, std::string& error)
        {
            if (!WaitIdle(error))
                return SwapchainUpdateResult::Failed;
            const auto result = swapchain.CreateOrRecreate(device, surface, extent, error);
            if (result != SwapchainUpdateResult::Ready)
            {
                if (result == SwapchainUpdateResult::Failed)
                {
                    failed = true;
                    failure = error;
                }
                return result;
            }
            // Deferred/preflight failure preserves the old chain and its matching sync objects.
            if (mode == SampleMode::Triangle &&
                !triangle.SetColorFormat(swapchain.SurfaceFormat().format, error))
            {
                failed = true;
                failure = error;
                return SwapchainUpdateResult::Failed;
            }
            if (mode == SampleMode::Texture &&
                !texture.SetColorFormat(swapchain.SurfaceFormat().format, error))
            {
                failed = true;
                failure = error;
                return SwapchainUpdateResult::Failed;
            }
            if (!Check(debugUi.SetColorFormat(instance.Get(), device,
                                              swapchain.SurfaceFormat().format,
                                              static_cast<std::uint32_t>(frames.slots.size())),
                       "Initialize ImGui Vulkan pipeline", error))
                return SwapchainUpdateResult::Failed;
            frames.ResetPresentResources();
            if (!frames.CreatePresentResources(swapchain.Images().size(), device.HasPresentFences(),
                                               error))
            {
                failed = true;
                failure = error;
                return SwapchainUpdateResult::Failed;
            }
            lastRequestedExtent = extent;
            stats.width = swapchain.Extent().width;
            stats.height = swapchain.Extent().height;
            ++stats.swapchainGeneration;
            recreateRequested = false;
            return SwapchainUpdateResult::Ready;
        }

        bool RecordFrame(VulkanFrameSlot& slot, const std::uint32_t imageIndex, std::string& error,
                         const TextureDrawParameters& parameters)
        {
            if (slot.uploadArena &&
                !slot.uploadArena->CanBegin(frames.progress.CompletedSerial()))
            {
                failed = true;
                failure = error = "Frame upload storage is still in use";
                return false;
            }
            // Completion is checked before invalidating commands that reference the old batch.
            if (!Check(vkResetCommandPool(device.Get(), slot.commandPool, 0), "vkResetCommandPool",
                       error))
                return false;
            if (slot.uploadArena &&
                !slot.uploadArena->Begin(frames.progress.CompletedSerial(), error))
            {
                failed = true;
                failure = error;
                return false;
            }
            const VkCommandBufferBeginInfo begin{
                .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
            };
            if (!Check(vkBeginCommandBuffer(slot.commandBuffer, &begin), "vkBeginCommandBuffer",
                       error))
                return false;
            if (frames.timestampQueries)
            {
                vkCmdResetQueryPool(slot.commandBuffer, frames.timestampQueries,
                                    slot.firstTimestampQuery, 2);
                vkCmdWriteTimestamp2(slot.commandBuffer, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
                                     frames.timestampQueries, slot.firstTimestampQuery);
            }
            if (slot.uploadArena)
            {
                if (!texture.RecordGeometryUpload(slot.commandBuffer, frameIndex, *slot.uploadArena,
                                                  parameters, error))
                {
                    failed = true;
                    failure = error;
                    return false;
                }
                if (!slot.uploadArena->Seal())
                {
                    failed = true;
                    failure = error = "Frame upload batch could not be sealed";
                    return false;
                }
            }
            // Match the acquire semaphore wait stage so the layout transition happens after it.
            // Discarding the previous contents does not remove this execution dependency.
            VkImageMemoryBarrier2 barrier{
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                .srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                .srcAccessMask = VK_ACCESS_2_NONE,
                .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                .dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = swapchain.Images()[imageIndex],
                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
            };
            const VkDependencyInfo dependency{
                .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                .imageMemoryBarrierCount = 1,
                .pImageMemoryBarriers = &barrier,
            };
            vkCmdPipelineBarrier2(slot.commandBuffer, &dependency);
            VkRenderingAttachmentInfo attachment{
                .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                .imageView = swapchain.ImageViews()[imageIndex],
                .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                .clearValue = {.color = {{0.02F, 0.35F, 0.18F, 1.0F}}},
            };
            const VkRenderingInfo rendering{
                .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                .renderArea = {{0, 0}, swapchain.Extent()},
                .layerCount = 1,
                .colorAttachmentCount = 1,
                .pColorAttachments = &attachment,
            };
            vkCmdBeginRendering(slot.commandBuffer, &rendering);
            if (mode == SampleMode::Triangle)
                triangle.RecordDraw(slot.commandBuffer, swapchain.Extent());
            else if (mode == SampleMode::Texture)
            {
                if (slot.uploadArena)
                    texture.RecordStreamedDraw(slot.commandBuffer, swapchain.Extent(), parameters,
                                               frameIndex);
                else
                    texture.RecordDraw(slot.commandBuffer, swapchain.Extent(), parameters);
            }
            vkCmdEndRendering(slot.commandBuffer);
            if (debugUi.IsAttached())
            {
                // The UI loads/blends the scene color in a separate dynamic-rendering scope.
                barrier.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
                barrier.dstAccessMask =
                    VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
                barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                vkCmdPipelineBarrier2(slot.commandBuffer, &dependency);
                attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                vkCmdBeginRendering(slot.commandBuffer, &rendering);
                debugUi.RecordDraw(slot.commandBuffer);
                vkCmdEndRendering(slot.commandBuffer);
            }
            barrier.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
            barrier.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
            barrier.dstStageMask = VK_PIPELINE_STAGE_2_NONE;
            barrier.dstAccessMask = VK_ACCESS_2_NONE;
            barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            vkCmdPipelineBarrier2(slot.commandBuffer, &dependency);
            if (frames.timestampQueries)
                vkCmdWriteTimestamp2(slot.commandBuffer, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,
                                     frames.timestampQueries, slot.firstTimestampQuery + 1);
            return Check(vkEndCommandBuffer(slot.commandBuffer), "vkEndCommandBuffer", error);
        }

        FrameResult RenderFrame(std::string& error, const TextureDrawParameters& parameters)
        {
            error.clear();
            if (failed)
            {
                error = failure;
                return FrameResult::Failed;
            }
            const auto pixels = window->GetFramebufferExtent();
            SDL_Window* native = owl::platform::SDLWindowAccess::Get(*window);
            if (!pixels || native == nullptr)
            {
                failed = true;
                failure = error = "Cannot query the renderer window framebuffer extent";
                return FrameResult::Failed;
            }
            if ((SDL_GetWindowFlags(native) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN)) != 0 ||
                pixels->width <= 0 || pixels->height <= 0)
            {
                recreateRequested = true;
                return FrameResult::Deferred;
            }
            const VkExtent2D extent{static_cast<std::uint32_t>(pixels->width),
                                    static_cast<std::uint32_t>(pixels->height)};
            if (extent.width != lastRequestedExtent.width ||
                extent.height != lastRequestedExtent.height)
                recreateRequested = true;
            if (recreateRequested)
            {
                const auto result = Recreate(extent, error);
                if (result == SwapchainUpdateResult::Deferred)
                    return FrameResult::Deferred;
                if (result == SwapchainUpdateResult::Failed)
                    return FrameResult::Failed;
            }

            auto& slot = frames.slots[frameIndex];
            if (!WaitSlot(slot, error))
                return FrameResult::Failed;
            if (mode == SampleMode::Texture &&
                !Check(texture.ProcessTextureReplacement(
                           device, frames.progress.CompletedSerial(), error),
                       "ProcessTextureReplacement", error))
                return FrameResult::Failed;
            if (!frames.progress.CanSubmit(slot))
            {
                failed = true;
                failure = error =
                    "Graphics submission requires a reusable slot and a nonzero serial";
                owl::foundation::LogMessage(owl::foundation::LogLevel::Error, "Vulkan", error);
                return FrameResult::Failed;
            }
            const auto nextUploadedBytes = detail::NextFrameUploadedBytes(
                stats.frameUploadedBytes,
                slot.uploadArena ? VulkanTexturedQuadPipeline::StreamedGeometryBytes : 0);
            if (!nextUploadedBytes)
            {
                failed = true;
                failure = error = "Frame uploaded-byte counter exhausted";
                return FrameResult::Failed;
            }
            std::uint32_t imageIndex = 0;
            constexpr std::uint64_t AcquireTimeoutNs = 16'000'000;
            const VkResult acquire =
                vkAcquireNextImageKHR(device.Get(), swapchain.Get(), AcquireTimeoutNs,
                                      slot.imageAvailable, slot.acquired, &imageIndex);
            switch (detail::ClassifyAcquireResult(acquire))
            {
            case detail::AcquireAction::Recreate:
                recreateRequested = true;
                return FrameResult::Deferred;
            case detail::AcquireAction::Defer:
                return FrameResult::Deferred;
            case detail::AcquireAction::Fail:
                static_cast<void>(Check(acquire, "vkAcquireNextImageKHR", error));
                return FrameResult::Failed;
            case detail::AcquireAction::Render:
                break;
            }
            slot.acquisitionPending = true;
            recreateRequested = acquire == VK_SUBOPTIMAL_KHR;
            auto& image = frames.images[imageIndex];
            if (!WaitPresent(image, error))
                return FrameResult::Failed;
            if (debugUi.IsAttached() && !debugUi.BuildFrame(error))
            {
                failed = true;
                failure = error;
                return FrameResult::Failed;
            }
            if (!RecordFrame(slot, imageIndex, error, parameters))
                return FrameResult::Failed;

            const auto nextSerial =
                detail::NextSubmissionSerial(frames.progress.SubmittedSerial());
            if (!nextSerial || !frames.progress.CanSubmit(slot) ||
                (slot.uploadArena && !slot.uploadArena->CanSubmit(*nextSerial)))
            {
                failed = true;
                failure = error = "Frame upload batch is not ready for graphics submission";
                return FrameResult::Failed;
            }

            const VkSemaphoreSubmitInfo wait{
                .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                .semaphore = slot.imageAvailable,
                .stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
            };
            const VkSemaphoreSubmitInfo signals[]{
                {
                    .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                    .semaphore = image.renderFinished,
                    .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                },
                {
                    .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                    .semaphore = frames.submissionTimeline,
                    .value = *nextSerial,
                    .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                },
            };
            const VkCommandBufferSubmitInfo command{
                .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
                .commandBuffer = slot.commandBuffer,
            };
            const VkSubmitInfo2 submit{
                .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                .waitSemaphoreInfoCount = 1,
                .pWaitSemaphoreInfos = &wait,
                .commandBufferInfoCount = 1,
                .pCommandBufferInfos = &command,
                .signalSemaphoreInfoCount = 2,
                .pSignalSemaphoreInfos = signals,
            };
            const auto submitResult =
                vkQueueSubmit2(device.GraphicsQueue(), 1, &submit, VK_NULL_HANDLE);
            frames.progress.RecordSubmitResult(slot, submitResult);
            if (submitResult == VK_SUCCESS)
            {
                // Keep successful native work owned before diagnostics or Present can fail.
                if (slot.uploadArena)
                    slot.uploadArena->MarkSubmitted(slot.submissionSerial);
                if (mode == SampleMode::Texture)
                    texture.RecordTextureSubmit(slot.submissionSerial);
                stats.frameUploadedBytes = *nextUploadedBytes;
            }
            if (!Check(submitResult, "vkQueueSubmit2", error))
                return FrameResult::Failed;
            ++stats.submittedFrames;
            if (mode != SampleMode::Clear)
                ++stats.indexedDraws;

            const VkSwapchainKHR chain = swapchain.Get();
            const VkSwapchainPresentFenceInfoKHR presentFence{
                .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR,
                .swapchainCount = 1,
                .pFences = &image.released,
            };
            const VkPresentInfoKHR present{
                .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                .pNext = device.HasPresentFences() ? &presentFence : nullptr,
                .waitSemaphoreCount = 1,
                .pWaitSemaphores = &image.renderFinished,
                .swapchainCount = 1,
                .pSwapchains = &chain,
                .pImageIndices = &imageIndex,
            };
            const VkResult result = vkQueuePresentKHR(device.PresentQueue(), &present);
            const auto decision = detail::ClassifyPresentResult(result);
            image.presentPending = decision.enqueued;
            recreateRequested = recreateRequested || decision.recreate;
            frameIndex = (frameIndex + 1) % frames.slots.size();
            if (decision.failed)
            {
                static_cast<void>(Check(result, "vkQueuePresentKHR", error));
                return FrameResult::Failed;
            }
            if (result == VK_ERROR_OUT_OF_DATE_KHR)
                return FrameResult::Deferred;
            ++stats.presentedFrames;
            return FrameResult::Presented;
        }
    };
    bool VulkanDebugUiAccess::Attach(VulkanTriangle& renderer, ImGuiContext* context,
                                     const BuildFrame builder, void* userdata, std::string& error)
    {
        if (!renderer.IsValid() || renderer.impl_->stats.swapchainGeneration != 0)
        {
            error = "Debug UI must attach to a valid renderer before its first drawable frame";
            return false;
        }
        return renderer.impl_->debugUi.Attach(context, builder, userdata, error);
    }

    VulkanTriangle::VulkanTriangle() noexcept = default;
    VulkanTriangle::~VulkanTriangle() = default;
    VulkanTriangle::VulkanTriangle(VulkanTriangle&&) noexcept = default;
    VulkanTriangle& VulkanTriangle::operator=(VulkanTriangle&&) noexcept = default;
    VulkanTriangle::VulkanTriangle(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}
    std::optional<VulkanTriangle> VulkanTriangle::Create(owl::platform::Window& window,
                                                         std::string& error,
                                                         const VulkanTriangleOptions options)
    {
        if (options.triangleShaders && options.textureShaders)
        {
            error = "Cannot select triangle and texture samples simultaneously";
            return std::nullopt;
        }
        if (options.streamTextureGeometry &&
            (!options.textureShaders || (options.textureMipMode != TextureMipMode::Generate &&
                                         options.textureMipMode != TextureMipMode::ForceCpu)))
        {
            error = "Geometry streaming requires generated-mip texture shaders";
            return std::nullopt;
        }
        if (options.textureMipMode != TextureMipMode::SingleLevel && !options.textureShaders)
        {
            error = "Mip generation requires the texture sample shaders";
            return std::nullopt;
        }
        SDL_Window* native = owl::platform::SDLWindowAccess::Get(window);
        if (!window.IsValid() || native == nullptr ||
            (SDL_GetWindowFlags(native) & SDL_WINDOW_VULKAN) == 0)
        {
            error = "Vulkan renderer requires a valid Vulkan-capable window";
            return std::nullopt;
        }
        auto impl = std::make_unique<Impl>();
        impl->window = &window;
        auto instance = VulkanInstance::Create(error);
        if (!instance)
            return std::nullopt;
        impl->instance = std::move(*instance);
        auto surface = VulkanSurface::Create(impl->instance, window, error);
        if (!surface)
            return std::nullopt;
        impl->surface = std::move(*surface);
        const auto selection =
            VulkanDeviceSelection::Select(impl->instance.Get(), impl->surface.Get(), error);
        if (!selection)
            return std::nullopt;
        const auto presentationSupport = options.enablePresentFences
                                             ? impl->instance.PresentationSupport()
                                             : detail::PresentationSupportCapabilities{};
        auto device = VulkanDevice::Create(*selection, error, presentationSupport);
        if (!device)
            return std::nullopt;
        impl->device = std::move(*device);
        if (options.triangleShaders || options.textureShaders)
        {
            auto allocator = VulkanAllocator::Create(impl->instance.Get(), impl->device, error);
            if (!allocator)
                return std::nullopt;
            impl->allocator = std::move(*allocator);
            if (options.triangleShaders)
            {
                if (!impl->triangle.Initialize(impl->device, impl->allocator,
                                               *options.triangleShaders, error))
                    return std::nullopt;
                impl->mode = Impl::SampleMode::Triangle;
            }
            else
            {
                if (!impl->texture.Initialize(
                        impl->device, impl->allocator, *options.textureShaders, error,
                        options.textureMipMode,
                        options.streamTextureGeometry ? impl->frames.slots.size() : 0))
                    return std::nullopt;
                impl->mode = Impl::SampleMode::Texture;
                impl->stats.textureMipLevels = impl->texture.MipLevels();
                impl->stats.textureGpuMipGeneration = impl->texture.UsesGpuMipGeneration();
            }
        }
        const auto timestampBits = selection->GraphicsTimestampValidBits();
        impl->timestampPeriodNs = selection->Properties().limits.timestampPeriod;
        impl->stats.gpuTimingSupported = timestampBits > 0 && impl->timestampPeriodNs > 0.0;
        if (impl->stats.gpuTimingSupported)
            impl->timestampMask = std::numeric_limits<std::uint64_t>::max() >> (64 - timestampBits);
        if (!impl->frames.Initialize(impl->device.Get(), *impl->device.QueueFamilies().graphicsFamily,
                                     error, impl->stats.gpuTimingSupported))
            return std::nullopt;
        if (options.streamTextureGeometry)
        {
            constexpr VkDeviceSize UploadCapacityPerSlot = 64 * 1024;
            if (!impl->frames.CreateUploadArenas(impl->allocator, UploadCapacityPerSlot, error))
                return std::nullopt;
            for (const auto& slot : impl->frames.slots)
                impl->stats.frameUploadCapacityBytes += slot.uploadArena->Capacity();
        }
        impl->stats.presentFencesEnabled = impl->device.HasPresentFences();
        impl->stats.validationEnabled = impl->instance.ValidationEnabled();
        owl::foundation::LogMessage(
            impl->device.HasPresentFences() ? owl::foundation::LogLevel::Info
                                            : owl::foundation::LogLevel::Warning,
            "Vulkan",
            impl->device.HasPresentFences()
                ? "Renderer uses per-image present fences for resource release"
                : "Renderer uses WaitIdle compatibility fallback for WSI cleanup; strict "
                  "presentation resource release is not guaranteed");
        error.clear();
        return VulkanTriangle{std::move(impl)};
    }
    bool VulkanTriangle::IsValid() const noexcept
    {
        return impl_ != nullptr && !impl_->failed;
    }
    FrameResult VulkanTriangle::RenderFrame(std::string& error,
                                            const TextureDrawParameters& parameters)
    {
        if (!impl_)
        {
            error = "Cannot render with an empty Vulkan renderer";
            return FrameResult::Failed;
        }
        if (impl_->mode == Impl::SampleMode::Texture &&
            (!detail::IsTextureDrawParametersValid(parameters, impl_->texture.MipLevels()) ||
             (impl_->texture.MipLevels() == 1 && parameters.scale != 1.0F)))
        {
            error = "Texture draw requires a finite scale in (0, 1] and LOD inside the mip view";
            return FrameResult::Failed;
        }
        impl_->allocator.SetCurrentFrameIndex(
            static_cast<std::uint32_t>(impl_->stats.submittedFrames));
        return impl_->RenderFrame(error, parameters);
    }
    TextureReplacementResult
    VulkanTriangle::RequestTextureReplacement(const std::span<const std::byte> rgba8,
                                              std::string& error)
    {
        if (!IsValid() || impl_->mode != Impl::SampleMode::Texture)
        {
            error = "Texture replacement requires a valid textured renderer";
            return TextureReplacementResult::Failed;
        }
        return impl_->texture.RequestTextureReplacement(impl_->device, impl_->allocator, rgba8,
                                                        error);
    }
    bool VulkanTriangle::WaitIdle(std::string& error)
    {
        error.clear();
        if (!impl_)
            return true;
        if (!impl_->WaitIdle(error))
            return false;
        impl_->allocator.SetCurrentFrameIndex(
            static_cast<std::uint32_t>(impl_->stats.submittedFrames));
        return true;
    }
    std::optional<VulkanMemoryStats> VulkanTriangle::QueryMemoryStats() const noexcept
    {
        if (!IsValid())
            return std::nullopt;
        return impl_->allocator.QueryMemoryStats();
    }

    std::optional<VulkanMemoryBudgetStats> VulkanTriangle::QueryMemoryBudgetStats() const noexcept
    {
        if (!IsValid())
            return std::nullopt;
        return impl_->allocator.QueryMemoryBudgetStats();
    }

    std::optional<VulkanResourceStats> VulkanTriangle::QueryResourceStats() const noexcept
    {
        if (!IsValid() || !impl_->allocator.IsValid())
            return std::nullopt;
        auto result = impl_->triangle.ResourceStats();
        result += impl_->texture.ResourceStats();
        for (const auto& slot : impl_->frames.slots)
        {
            if (slot.uploadArena)
                result += slot.uploadArena->ResourceStats();
        }
        return result;
    }

    VulkanTriangleStats VulkanTriangle::Stats() const noexcept
    {
        if (!impl_)
            return {};
        auto snapshot = impl_->stats;
        snapshot.submittedSerial = impl_->frames.progress.SubmittedSerial();
        snapshot.completedSerial = impl_->frames.progress.CompletedSerial();
        snapshot.textureReplacements = impl_->texture.TextureReplacements();
        snapshot.textureLastUseSerial = impl_->texture.TextureLastUseSerial();
        snapshot.pendingTextureRetirements = impl_->texture.PendingTextureRetirements();
        snapshot.textureReplacementPending = impl_->texture.TextureReplacementPending();
        if (impl_->mode == Impl::SampleMode::Texture)
            snapshot.textureGpuMipGeneration = impl_->texture.UsesGpuMipGeneration();
        return snapshot;
    }
} // namespace owl::vulkan
