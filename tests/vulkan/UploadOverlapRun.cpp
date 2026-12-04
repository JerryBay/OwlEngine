#include "UploadOverlapRun.h"

#include "GpuTestContext.h"
#include "UploadOverlapScene.h"
#include "VulkanBuffer.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <exception>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

namespace owl::tests
{
    namespace
    {
        constexpr std::uint32_t BatchCount = UploadOverlapScene::BatchCount;
        constexpr std::uint32_t SlotCount = 2;
        constexpr auto Copy = VK_PIPELINE_STAGE_2_COPY_BIT;
        constexpr auto Write = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        constexpr auto Vertex = VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT;
        constexpr auto Read = VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT;
        constexpr auto Ignored = VK_QUEUE_FAMILY_IGNORED;

        void Check(VkResult result, const char* operation)
        {
            if (result != VK_SUCCESS)
                throw std::runtime_error(std::string{operation} + " failed with VkResult " +
                                         std::to_string(static_cast<int>(result)));
        }

        struct BatchCommands
        {
            VkCommandPool pool{};
            std::array<VkCommandBuffer, BatchCount> commands{};
            VkSemaphore timeline{};

            void Create(VkDevice device, std::uint32_t family, bool crossQueue)
            {
                const VkCommandPoolCreateInfo poolInfo{
                    .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                    .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
                    .queueFamilyIndex = family,
                };
                VkCommandPool handle{};
                Check(vkCreateCommandPool(device, &poolInfo, nullptr, &handle),
                      "vkCreateCommandPool");
                pool = handle;
                const VkCommandBufferAllocateInfo allocate{
                    .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                    .commandPool = pool,
                    .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                    .commandBufferCount = BatchCount,
                };
                Check(vkAllocateCommandBuffers(device, &allocate, commands.data()),
                      "vkAllocateCommandBuffers");
                if (crossQueue)
                {
                    const VkSemaphoreTypeCreateInfo type{
                        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                        .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
                    };
                    const VkSemaphoreCreateInfo info{
                        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &type};
                    VkSemaphore semaphore{};
                    Check(vkCreateSemaphore(device, &info, nullptr, &semaphore),
                          "vkCreateSemaphore");
                    timeline = semaphore;
                }
            }
        };

        struct BatchResources
        {
            explicit BatchResources(VkDevice parent) : device(parent) {}
            BatchResources(const BatchResources&) = delete;
            BatchResources& operator=(const BatchResources&) = delete;
            ~BatchResources()
            {
                // Earlier submits can still be executing when a later submit fails.
                // Every queued wait has an already-submitted producer.
                if (pending)
                {
                    const auto idle = vkDeviceWaitIdle(device);
                    if (idle != VK_SUCCESS && idle != VK_ERROR_DEVICE_LOST)
                        std::terminate();
                }
                vkDestroyFence(device, done, nullptr);
                for (const auto* stream : {&upload, &draw})
                {
                    vkDestroySemaphore(device, stream->timeline, nullptr);
                    vkDestroyCommandPool(device, stream->pool, nullptr);
                }
            }
            VkDevice device;
            std::array<vulkan::VulkanBuffer, SlotCount> geometry;
            BatchCommands upload;
            BatchCommands draw;
            VkFence done{};
            bool pending = false;
        };

        void Barrier(VkCommandBuffer command, VkBuffer buffer, VkPipelineStageFlags2 srcStage,
                     VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage,
                     VkAccessFlags2 dstAccess, std::uint32_t srcFamily, std::uint32_t dstFamily)
        {
            const VkBufferMemoryBarrier2 barrier{
                .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
                .srcStageMask = srcStage,
                .srcAccessMask = srcAccess,
                .dstStageMask = dstStage,
                .dstAccessMask = dstAccess,
                .srcQueueFamilyIndex = srcFamily,
                .dstQueueFamilyIndex = dstFamily,
                .buffer = buffer,
                .size = VK_WHOLE_SIZE,
            };
            const VkDependencyInfo dependency{
                .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                .bufferMemoryBarrierCount = 1,
                .pBufferMemoryBarriers = &barrier,
            };
            vkCmdPipelineBarrier2(command, &dependency);
        }

        void RecordBatch(const UploadOverlapScene& scene, const BatchResources& resources,
                         std::uint32_t batch, std::uint32_t uploader, std::uint32_t graphics,
                         bool verify)
        {
            const bool crossQueue = uploader != graphics;
            const auto upload = resources.upload.commands[batch];
            const auto draw = resources.draw.commands[batch];
            const auto buffer = resources.geometry[batch % SlotCount].Get();
            const VkCommandBufferBeginInfo begin{
                .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
            Check(vkBeginCommandBuffer(upload, &begin), "vkBeginCommandBuffer(upload)");
            if (batch >= SlotCount)
            {
                if (crossQueue)
                    Barrier(upload, buffer, 0, 0, Copy, Write, graphics, uploader);
                else
                    Barrier(upload, buffer, Vertex, Read, Copy, Write, Ignored, Ignored);
            }
            const VkBufferCopy copy{.srcOffset = scene.StagingOffset(batch),
                                    .size = UploadOverlapScene::PayloadBytes};
            vkCmdCopyBuffer(upload, scene.Staging(), buffer, 1, &copy);
            if (crossQueue)
                Barrier(upload, buffer, Copy, Write, 0, 0, uploader, graphics);
            Check(vkEndCommandBuffer(upload), "vkEndCommandBuffer(upload)");

            Check(vkBeginCommandBuffer(draw, &begin), "vkBeginCommandBuffer(draw)");
            if (crossQueue)
                Barrier(draw, buffer, 0, 0, Vertex, Read, uploader, graphics);
            else
                Barrier(draw, buffer, Copy, Write, Vertex, Read, Ignored, Ignored);
            scene.RecordDraw(draw, buffer, batch, verify);
            if (crossQueue && batch + SlotCount < BatchCount)
                Barrier(draw, buffer, Vertex, Read, 0, 0, graphics, uploader);
            Check(vkEndCommandBuffer(draw), "vkEndCommandBuffer(draw)");
        }

        void Submit(VkQueue queue, VkCommandBuffer command, VkSemaphore wait,
                    std::uint64_t waitValue, VkSemaphore signal, std::uint64_t signalValue,
                    VkFence fence)
        {
            // Core 1.3 ownership transfers use ALL_COMMANDS for the inter-queue dependency.
            const VkSemaphoreSubmitInfo before{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                                               .semaphore = wait,
                                               .value = waitValue,
                                               .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
            const VkSemaphoreSubmitInfo after{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                                              .semaphore = signal,
                                              .value = signalValue,
                                              .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
            const VkCommandBufferSubmitInfo commands{
                .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = command};
            const VkSubmitInfo2 submit{
                .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                .waitSemaphoreInfoCount = wait && waitValue ? 1U : 0U,
                .pWaitSemaphoreInfos = &before,
                .commandBufferInfoCount = 1,
                .pCommandBufferInfos = &commands,
                .signalSemaphoreInfoCount = signal ? 1U : 0U,
                .pSignalSemaphoreInfos = &after,
            };
            Check(vkQueueSubmit2(queue, 1, &submit, fence), "vkQueueSubmit2");
        }
    } // namespace

    double RunUploadOverlap(const GpuContext& context, const UploadOverlapScene& scene,
                            bool dedicated, bool verify)
    {
        const auto& device = *context.device;
        const auto graphics = device.QueueFamilies().graphicsFamily.value();
        const auto uploader = dedicated ? device.DedicatedTransferFamily().value() : graphics;
        const auto uploadQueue =
            dedicated ? device.DedicatedTransferQueue() : device.GraphicsQueue();
        BatchResources resources(device.Get());
        const vulkan::VulkanBufferDesc desc{.size = UploadOverlapScene::PayloadBytes,
                                            .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                                     VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                                            .requiredMemory = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT};
        std::string error;
        for (auto& slot : resources.geometry)
        {
            auto buffer = vulkan::VulkanBuffer::Create(*context.allocator, desc, error);
            if (!buffer)
                throw std::runtime_error(error);
            slot = std::move(*buffer);
        }
        resources.upload.Create(device.Get(), uploader, dedicated);
        resources.draw.Create(device.Get(), graphics, dedicated);
        for (std::uint32_t batch = 0; batch < BatchCount; ++batch)
            RecordBatch(scene, resources, batch, uploader, graphics, verify);
        const VkFenceCreateInfo fenceInfo{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VkFence done{};
        Check(vkCreateFence(device.Get(), &fenceInfo, nullptr, &done), "vkCreateFence");
        resources.done = done;

        const auto start = std::chrono::steady_clock::now();
        for (std::uint32_t batch = 0; batch < BatchCount; ++batch)
        {
            const auto value = batch + 1U;
            const auto previousDraw = batch >= SlotCount ? value - SlotCount : 0U;
            Submit(uploadQueue, resources.upload.commands[batch], resources.draw.timeline,
                   previousDraw, resources.upload.timeline, value, VK_NULL_HANDLE);
            resources.pending = true;
            Submit(device.GraphicsQueue(), resources.draw.commands[batch],
                   resources.upload.timeline, value, resources.draw.timeline, value,
                   value == BatchCount ? done : VK_NULL_HANDLE);
        }
        Check(vkWaitForFences(device.Get(), 1, &done, VK_TRUE,
                              std::numeric_limits<std::uint64_t>::max()),
              "vkWaitForFences(final draw)");
        const auto end = std::chrono::steady_clock::now();
        resources.pending = false;
        return std::chrono::duration<double, std::milli>(end - start).count();
    }
} // namespace owl::tests
