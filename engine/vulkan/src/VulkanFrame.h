#pragma once

#include "VulkanUploadArena.h"

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace owl::vulkan
{
    namespace detail
    {
        enum class AcquireAction
        {
            Render,
            Recreate,
            Defer,
            Fail
        };
        struct PresentDecision
        {
            bool enqueued = false;
            bool recreate = false;
            bool failed = false;
        };
        [[nodiscard]] AcquireAction ClassifyAcquireResult(VkResult result) noexcept;
        [[nodiscard]] PresentDecision ClassifyPresentResult(VkResult result) noexcept;
        [[nodiscard]] std::optional<std::uint64_t>
        NextSubmissionSerial(std::uint64_t submitted) noexcept;
        [[nodiscard]] std::optional<std::uint64_t>
        NextFrameUploadedBytes(std::uint64_t uploaded, std::uint64_t bytes) noexcept;
    } // namespace detail

    struct VulkanFrameSlot
    {
        VkCommandPool commandPool = VK_NULL_HANDLE;
        VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
        std::uint32_t firstTimestampQuery = 0;
        VkSemaphore imageAvailable = VK_NULL_HANDLE;
        // Also proves acquire has stopped using imageAvailable on pre-submit failure paths.
        VkFence acquired = VK_NULL_HANDLE;
        bool acquisitionPending = false;
        // Last graphics timeline value using this slot. Zero means never submitted.
        std::uint64_t submissionSerial = 0;
        // Allocated only when the submitting owner opts into streamed uploads.
        std::optional<VulkanUploadArena> uploadArena;
    };

    // Single-threaded record of successful frame submits and observed graphics timeline values.
    // Acquire, presentation and independent uploads have their own completion proofs.
    class VulkanSubmissionProgress
    {
    public:
        [[nodiscard]] bool CanSubmit(const VulkanFrameSlot& slot) const noexcept;
        void RecordSubmitResult(VulkanFrameSlot& slot, VkResult result) noexcept;
        void RecordCompletion(std::uint64_t value, VkResult result) noexcept;
        [[nodiscard]] std::uint64_t SubmittedSerial() const noexcept;
        [[nodiscard]] std::uint64_t CompletedSerial() const noexcept;

    private:
        std::uint64_t submitted_ = 0;
        std::uint64_t completed_ = 0;
    };

    struct VulkanPresentImage
    {
        VkSemaphore renderFinished = VK_NULL_HANDLE;
        VkFence released = VK_NULL_HANDLE;
        bool presentPending = false;
    };

    // Borrows Device. The submitting owner must finish acquire/submit/present uses before
    // destruction or replacing presentation resources. Does not wait implicitly.
    class VulkanFrameResources
    {
    public:
        VulkanFrameResources() = default;
        ~VulkanFrameResources();
        VulkanFrameResources(const VulkanFrameResources&) = delete;
        VulkanFrameResources& operator=(const VulkanFrameResources&) = delete;

        [[nodiscard]] bool Initialize(VkDevice device, std::uint32_t graphicsFamily,
                                      std::string& error, bool enableTimestamps = false);
        // Caller records the result against the submitted value it waited for.
        [[nodiscard]] VkResult WaitForSubmission(std::uint64_t value) const noexcept;
        // Matching allocator must outlive these slots. All slots must be initialized, idle
        // and without storage; failure leaves every slot unchanged.
        [[nodiscard]] bool CreateUploadArenas(const VulkanAllocator& allocator,
                                              VkDeviceSize capacity, std::string& error);
        [[nodiscard]] bool CreatePresentResources(std::size_t imageCount, bool presentFences,
                                                  std::string& error);
        void ResetPresentResources() noexcept;
        VkSemaphore submissionTimeline = VK_NULL_HANDLE;
        VkQueryPool timestampQueries = VK_NULL_HANDLE;
        VulkanSubmissionProgress progress;
        std::array<VulkanFrameSlot, 2> slots{};
        std::vector<VulkanPresentImage> images;

    private:
        VkDevice device_ = VK_NULL_HANDLE;
        bool initialized_ = false;
    };
} // namespace owl::vulkan
