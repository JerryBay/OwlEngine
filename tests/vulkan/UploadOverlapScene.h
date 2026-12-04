#pragma once

#include "VulkanBuffer.h"
#include "VulkanTrianglePipeline.h"

namespace owl::tests
{
    struct GpuContext;

    // The runner drains submitted work before destroying the scene.
    class UploadOverlapScene
    {
    public:
        static constexpr std::uint32_t BatchCount = 32;
        static constexpr std::uint32_t TilesPerSide = 128;
        static constexpr std::uint32_t VertexCount = TilesPerSide * TilesPerSide * 6;
        static constexpr VkDeviceSize PayloadBytes = VertexCount * 5 * sizeof(float);

        UploadOverlapScene() = default;
        UploadOverlapScene(const UploadOverlapScene&) = delete;
        UploadOverlapScene& operator=(const UploadOverlapScene&) = delete;
        ~UploadOverlapScene();

        void Initialize(const GpuContext& context);
        [[nodiscard]] VkBuffer Staging() const
        {
            return staging_->Get();
        }
        [[nodiscard]] static VkDeviceSize StagingOffset(std::uint32_t batch)
        {
            return batch * PayloadBytes;
        }
        void RecordDraw(VkCommandBuffer command, VkBuffer geometry, std::uint32_t batch,
                        bool verify) const;
        void CheckPixels() const;

    private:
        VkDevice device_ = VK_NULL_HANDLE;
        VmaAllocator allocator_ = VK_NULL_HANDLE;
        VkImage target_ = VK_NULL_HANDLE;
        VmaAllocation targetAllocation_ = VK_NULL_HANDLE;
        VkImageView view_ = VK_NULL_HANDLE;
        std::optional<vulkan::VulkanBuffer> staging_;
        // Reading invalidates the mapping when the memory is noncoherent.
        mutable std::optional<vulkan::VulkanBuffer> readback_;
        vulkan::VulkanTrianglePipeline pipeline_;
    };
} // namespace owl::tests
