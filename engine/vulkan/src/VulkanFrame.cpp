#include "VulkanFrame.h"

#include "VulkanAllocator.h"

#include <owl/foundation/Log.h>

#include <algorithm>
#include <exception>
#include <limits>
#include <utility>

namespace owl::vulkan
{
    namespace detail
    {
        std::optional<std::uint64_t> NextFrameUploadedBytes(const std::uint64_t uploaded,
                                                            const std::uint64_t bytes) noexcept
        {
            if (bytes > std::numeric_limits<std::uint64_t>::max() - uploaded)
                return std::nullopt;
            return uploaded + bytes;
        }

        std::optional<std::uint64_t> NextSubmissionSerial(const std::uint64_t submitted) noexcept
        {
            if (submitted == std::numeric_limits<std::uint64_t>::max())
                return std::nullopt;
            return submitted + 1;
        }

        AcquireAction ClassifyAcquireResult(const VkResult result) noexcept
        {
            switch (result)
            {
            case VK_SUCCESS:
            case VK_SUBOPTIMAL_KHR:
                return AcquireAction::Render;
            case VK_ERROR_OUT_OF_DATE_KHR:
                return AcquireAction::Recreate;
            case VK_TIMEOUT:
            case VK_NOT_READY:
                return AcquireAction::Defer;
            default:
                return AcquireAction::Fail;
            }
        }

        PresentDecision ClassifyPresentResult(const VkResult result) noexcept
        {
            switch (result)
            {
            case VK_SUCCESS:
                return {true, false, false};
            case VK_SUBOPTIMAL_KHR:
            case VK_ERROR_OUT_OF_DATE_KHR:
                return {true, true, false};
            case VK_ERROR_SURFACE_LOST_KHR:
            case VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT:
            case VK_ERROR_PRESENT_TIMING_QUEUE_FULL_EXT:
                return {true, false, true};
            default:
                return {false, false, true};
            }
        }
    } // namespace detail

    bool VulkanSubmissionProgress::CanSubmit(const VulkanFrameSlot& slot) const noexcept
    {
        return slot.submissionSerial <= completed_ &&
               detail::NextSubmissionSerial(submitted_).has_value();
    }

    void VulkanSubmissionProgress::RecordSubmitResult(VulkanFrameSlot& slot,
                                                      const VkResult result) noexcept
    {
        if (result != VK_SUCCESS)
            return;
        // The caller preflights before native submission. Losing a successful submit's
        // identity would make future reuse/destruction unsafe, so misuse is terminal.
        if (!CanSubmit(slot))
            std::terminate();
        slot.submissionSerial = *detail::NextSubmissionSerial(submitted_);
        submitted_ = slot.submissionSerial;
    }

    void VulkanSubmissionProgress::RecordCompletion(const std::uint64_t value,
                                                    const VkResult result) noexcept
    {
        if (result != VK_SUCCESS)
            return;
        if (value > submitted_)
            std::terminate();
        completed_ = std::max(completed_, value);
    }

    std::uint64_t VulkanSubmissionProgress::SubmittedSerial() const noexcept
    {
        return submitted_;
    }

    std::uint64_t VulkanSubmissionProgress::CompletedSerial() const noexcept
    {
        return completed_;
    }

    namespace
    {
        bool Check(const VkResult result, const char* operation, std::string& error)
        {
            if (result == VK_SUCCESS)
                return true;
            error = std::string{operation} + " failed with VkResult " +
                    std::to_string(static_cast<int>(result));
            owl::foundation::LogMessage(owl::foundation::LogLevel::Error, "Vulkan", error);
            return false;
        }

        bool CreateSemaphore(const VkDevice device, VkSemaphore& destination, std::string& error,
                             const VkSemaphoreTypeCreateInfo* type = nullptr)
        {
            const VkSemaphoreCreateInfo info{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
                                             .pNext = type};
            VkSemaphore handle = VK_NULL_HANDLE;
            if (!Check(vkCreateSemaphore(device, &info, nullptr, &handle), "vkCreateSemaphore",
                       error))
                return false;
            destination = handle;
            return true;
        }

        bool CreateFence(const VkDevice device, VkFence& destination, std::string& error)
        {
            const VkFenceCreateInfo info{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            VkFence handle = VK_NULL_HANDLE;
            if (!Check(vkCreateFence(device, &info, nullptr, &handle), "vkCreateFence", error))
                return false;
            destination = handle;
            return true;
        }
    } // namespace

    VulkanFrameResources::~VulkanFrameResources()
    {
        if (device_ == VK_NULL_HANDLE)
            return;
        ResetPresentResources();
        vkDestroyQueryPool(device_, timestampQueries, nullptr);
        vkDestroySemaphore(device_, submissionTimeline, nullptr);
        for (const auto& slot : slots)
        {
            vkDestroyFence(device_, slot.acquired, nullptr);
            vkDestroySemaphore(device_, slot.imageAvailable, nullptr);
            vkDestroyCommandPool(device_, slot.commandPool, nullptr);
        }
    }

    bool VulkanFrameResources::Initialize(const VkDevice device, const std::uint32_t graphicsFamily,
                                          std::string& error, const bool enableTimestamps)
    {
        if (device == VK_NULL_HANDLE || device_ != VK_NULL_HANDLE)
        {
            error = "Frame resources require a valid device and an empty owner";
            return false;
        }
        device_ = device;
        const VkSemaphoreTypeCreateInfo timelineType{
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
            .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
            .initialValue = 0,
        };
        if (!CreateSemaphore(device_, submissionTimeline, error, &timelineType))
            return false;
        if (enableTimestamps)
        {
            const VkQueryPoolCreateInfo queryInfo{
                .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                .queryType = VK_QUERY_TYPE_TIMESTAMP,
                .queryCount = static_cast<std::uint32_t>(slots.size()) * 2,
            };
            VkQueryPool pool = VK_NULL_HANDLE;
            if (!Check(vkCreateQueryPool(device_, &queryInfo, nullptr, &pool),
                       "vkCreateQueryPool(frame timestamps)", error))
                return false;
            timestampQueries = pool;
        }
        for (std::size_t index = 0; index < slots.size(); ++index)
        {
            auto& slot = slots[index];
            slot.firstTimestampQuery = static_cast<std::uint32_t>(index) * 2;
            const VkCommandPoolCreateInfo poolInfo{
                .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
                .queueFamilyIndex = graphicsFamily,
            };
            VkCommandPool pool = VK_NULL_HANDLE;
            if (!Check(vkCreateCommandPool(device_, &poolInfo, nullptr, &pool),
                       "vkCreateCommandPool", error))
                return false;
            slot.commandPool = pool;
            const VkCommandBufferAllocateInfo allocate{
                .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                .commandPool = pool,
                .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                .commandBufferCount = 1,
            };
            VkCommandBuffer buffer = VK_NULL_HANDLE;
            if (!Check(vkAllocateCommandBuffers(device_, &allocate, &buffer),
                       "vkAllocateCommandBuffers", error))
                return false;
            slot.commandBuffer = buffer;
            if (!CreateSemaphore(device_, slot.imageAvailable, error) ||
                !CreateFence(device_, slot.acquired, error))
                return false;
        }
        initialized_ = true;
        error.clear();
        return true;
    }

    VkResult VulkanFrameResources::WaitForSubmission(const std::uint64_t value) const noexcept
    {
        const VkSemaphoreWaitInfo wait{
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
            .semaphoreCount = 1,
            .pSemaphores = &submissionTimeline,
            .pValues = &value,
        };
        return vkWaitSemaphores(device_, &wait, std::numeric_limits<std::uint64_t>::max());
    }

    bool VulkanFrameResources::CreateUploadArenas(const VulkanAllocator& allocator,
                                                  const VkDeviceSize capacity, std::string& error)
    {
        if (!initialized_ || !allocator.IsValid() || allocator.Device() != device_ ||
            !detail::IsUploadCapacityValid(capacity))
        {
            error = "Frame upload storage requires initialized frames, a matching allocator "
                    "and nonzero host-addressable capacity";
            return false;
        }
        for (const auto& slot : slots)
        {
            if (slot.uploadArena || slot.submissionSerial > progress.CompletedSerial() ||
                slot.acquisitionPending)
            {
                error = "Frame upload storage requires idle slots without existing arenas";
                return false;
            }
        }
        // Keep slot ownership unchanged if any allocation fails. These temporary arenas have
        // never been submitted, so unwinding can release them without waiting for the GPU.
        std::array<std::optional<VulkanUploadArena>, std::tuple_size_v<decltype(slots)>> arenas;
        for (auto& arena : arenas)
        {
            arena = VulkanUploadArena::Create(allocator, capacity, error);
            if (!arena)
                return false;
        }
        for (std::size_t index = 0; index < slots.size(); ++index)
            slots[index].uploadArena = std::move(arenas[index]);
        error.clear();
        return true;
    }

    bool VulkanFrameResources::CreatePresentResources(const std::size_t imageCount,
                                                      const bool presentFences, std::string& error)
    {
        if (device_ == VK_NULL_HANDLE || imageCount == 0 || !images.empty())
        {
            error = "Present resources require a device, images, and an empty owner";
            return false;
        }
        images.resize(imageCount);
        for (auto& image : images)
        {
            if (!CreateSemaphore(device_, image.renderFinished, error) ||
                (presentFences && !CreateFence(device_, image.released, error)))
            {
                ResetPresentResources();
                return false;
            }
        }
        error.clear();
        return true;
    }

    void VulkanFrameResources::ResetPresentResources() noexcept
    {
        for (const auto& image : images)
        {
            vkDestroyFence(device_, image.released, nullptr);
            vkDestroySemaphore(device_, image.renderFinished, nullptr);
        }
        images.clear();
    }
} // namespace owl::vulkan
