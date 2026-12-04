#include "UploadOverlapScene.h"

#include "GpuTestContext.h"

#include <catch2/catch_test_macros.hpp>
#include <owl/vulkan/VulkanTriangle.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <span>
#include <vector>

namespace owl::tests
{
    namespace
    {
        constexpr VkExtent2D Extent{256, 256};
        constexpr VkFormat Format = VK_FORMAT_R8G8B8A8_UNORM;
        constexpr VkImageSubresourceRange ColorRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        constexpr std::array<VkOffset3D, 4> Probes{{
            {0, 0, 0},
            {73, 54, 0},
            {131, 207, 0},
            {255, 255, 0},
        }};
        using Pixel = std::array<std::uint8_t, 4>;
        constexpr VkDeviceSize ProbeBytes = Probes.size() * sizeof(Pixel);

        struct Vertex
        {
            float x, y;
            std::array<float, 3> color;
        };
        static_assert(UploadOverlapScene::VertexCount * sizeof(Vertex) ==
                      UploadOverlapScene::PayloadBytes);

        void FillBatch(std::vector<Vertex>& vertices, const std::uint32_t batch)
        {
            constexpr auto tiles = UploadOverlapScene::TilesPerSide;
            constexpr float width = 2.0F / tiles;
            vertices.clear();
            for (std::uint32_t y = 0; y < tiles; ++y)
            {
                for (std::uint32_t x = 0; x < tiles; ++x)
                {
                    const float left = static_cast<float>(x) * width - 1.0F;
                    const float top = static_cast<float>(y) * width - 1.0F;
                    const std::array<float, 3> color{
                        static_cast<float>(batch + 1) / 255.0F,
                        static_cast<float>(2 * x) / 255.0F,
                        static_cast<float>(2 * y) / 255.0F,
                    };
                    const Vertex a{left, top, color}, b{left + width, top, color},
                        c{left, top + width, color}, d{left + width, top + width, color};
                    vertices.insert(vertices.end(), {a, b, c, c, b, d});
                }
            }
        }

        void TargetBarrier(VkCommandBuffer command, const VkImageMemoryBarrier2& barrier)
        {
            const VkDependencyInfo dependency{
                .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                .imageMemoryBarrierCount = 1,
                .pImageMemoryBarriers = &barrier,
            };
            vkCmdPipelineBarrier2(command, &dependency);
        }
    } // namespace

    UploadOverlapScene::~UploadOverlapScene()
    {
        if (!device_)
            return;
        auto drain = pipeline_.DrainUploadForDestruction();
        if (drain != VK_SUCCESS && drain != VK_ERROR_DEVICE_LOST)
        {
            drain = vkDeviceWaitIdle(device_);
            if (drain == VK_SUCCESS)
                pipeline_.MarkUploadCompleteAfterQueueIdleForDestruction();
            else if (drain != VK_ERROR_DEVICE_LOST)
                std::terminate();
        }
        if (drain == VK_ERROR_DEVICE_LOST)
            pipeline_.MarkUploadDeviceLostForDestruction();
        vkDestroyImageView(device_, view_, nullptr);
        if (target_)
            vmaDestroyImage(allocator_, target_, targetAllocation_);
    }

    void UploadOverlapScene::Initialize(const GpuContext& context)
    {
        using namespace vulkan;
        device_ = context.device->Get();
        allocator_ = context.allocator->Get();
        std::string error;
        INFO(error);
        const std::filesystem::path assets{OWL_TRIANGLE_TEST_ASSET_DIR};
        const TriangleShaderPaths shaders{assets / "triangle.vert.spv",
                                          assets / "triangle.frag.spv"};
        REQUIRE(pipeline_.Initialize(*context.device, *context.allocator, shaders, error));
        REQUIRE(pipeline_.SetColorFormat(Format, error));

        staging_ = VulkanBuffer::Create(*context.allocator,
                                        {
                                            .size = BatchCount * PayloadBytes,
                                            .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                            .requiredMemory = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                                            .hostAccess = BufferHostAccess::SequentialWrite,
                                            .persistentMapping = true,
                                        },
                                        error);
        REQUIRE(staging_);
        std::vector<Vertex> vertices;
        vertices.reserve(VertexCount);
        for (std::uint32_t batch = 0; batch < BatchCount; ++batch)
        {
            FillBatch(vertices, batch);
            REQUIRE(
                staging_->Write(StagingOffset(batch), std::as_bytes(std::span{vertices}), error));
        }
        readback_ = VulkanBuffer::Create(*context.allocator,
                                         {
                                             .size = BatchCount * ProbeBytes,
                                             .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                             .requiredMemory = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                                             .hostAccess = BufferHostAccess::Random,
                                         },
                                         error);
        REQUIRE(readback_);

        // The engine's current VulkanImage owner accepts sampled images only.
        const VkImageCreateInfo imageInfo{
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = Format,
            .extent = {Extent.width, Extent.height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        };
        const VmaAllocationCreateInfo allocation{.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VkImage image = VK_NULL_HANDLE;
        VmaAllocation imageAllocation = VK_NULL_HANDLE;
        REQUIRE(vmaCreateImage(allocator_, &imageInfo, &allocation, &image, &imageAllocation,
                               nullptr) == VK_SUCCESS);
        target_ = image;
        targetAllocation_ = imageAllocation;
        const VkImageViewCreateInfo viewInfo{
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = target_,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = Format,
            .subresourceRange = ColorRange,
        };
        VkImageView view = VK_NULL_HANDLE;
        REQUIRE(vkCreateImageView(device_, &viewInfo, nullptr, &view) == VK_SUCCESS);
        view_ = view;
    }

    void UploadOverlapScene::RecordDraw(VkCommandBuffer command, VkBuffer geometry,
                                        std::uint32_t batch, bool verify) const
    {
        // Each batch clears this target. Order the discard after the previous draw or readback.
        VkImageMemoryBarrier2 barrier{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcStageMask =
                VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_COPY_BIT,
            .srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_TRANSFER_READ_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
            .dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = target_,
            .subresourceRange = ColorRange,
        };
        TargetBarrier(command, barrier);
        const VkRenderingAttachmentInfo color{
            .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = view_,
            .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        };
        const VkRenderingInfo rendering{
            .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
            .renderArea = {{0, 0}, Extent},
            .layerCount = 1,
            .colorAttachmentCount = 1,
            .pColorAttachments = &color,
        };
        vkCmdBeginRendering(command, &rendering);
        pipeline_.BindForDraw(command, Extent, geometry);
        vkCmdDraw(command, VertexCount, 1, 0, 0);
        vkCmdEndRendering(command);
        if (!verify)
            return;

        barrier.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        barrier.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        TargetBarrier(command, barrier);
        std::array<VkBufferImageCopy, Probes.size()> regions{};
        for (std::size_t i = 0; i < regions.size(); ++i)
        {
            regions[i] = {
                .bufferOffset = batch * ProbeBytes + i * sizeof(Pixel),
                .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                .imageOffset = Probes[i],
                .imageExtent = {1, 1, 1},
            };
        }
        vkCmdCopyImageToBuffer(command, target_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               readback_->Get(), static_cast<std::uint32_t>(regions.size()),
                               regions.data());
        const VkBufferMemoryBarrier2 host{
            .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
            .srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
            .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT,
            .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .buffer = readback_->Get(),
            .offset = batch * ProbeBytes,
            .size = ProbeBytes,
        };
        const VkDependencyInfo dependency{
            .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .bufferMemoryBarrierCount = 1,
            .pBufferMemoryBarriers = &host,
        };
        vkCmdPipelineBarrier2(command, &dependency);
    }

    void UploadOverlapScene::CheckPixels() const
    {
        std::array<std::array<Pixel, Probes.size()>, BatchCount> pixels{};
        std::string error;
        INFO(error);
        REQUIRE(readback_->Read(0, std::as_writable_bytes(std::span{pixels}), error));
        // Red encodes the batch. Green/blue encode the upper-left pixel of each 2x2 tile.
        for (std::uint32_t batch = 0; batch < BatchCount; ++batch)
            for (std::size_t i = 0; i < Probes.size(); ++i)
            {
                const auto p = Probes[i];
                CAPTURE(batch, p.x, p.y);
                const Pixel expected{static_cast<std::uint8_t>(batch + 1),
                                     static_cast<std::uint8_t>(p.x & ~1),
                                     static_cast<std::uint8_t>(p.y & ~1), 255};
                REQUIRE(pixels[batch][i] == expected);
            }
    }
} // namespace owl::tests
