#include "GpuTestContext.h"
#include "VulkanBufferUpload.h"

#include "VulkanAllocator.h"
#include "VulkanDevice.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <owl/foundation/Log.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace
{
    using owl::vulkan::detail::BufferUploadState;
    using owl::vulkan::detail::BufferUploadValidation;

    constexpr VkPipelineStageFlags2 CopyStage = VK_PIPELINE_STAGE_2_COPY_BIT;
    constexpr VkAccessFlags2 CopyRead = VK_ACCESS_2_TRANSFER_READ_BIT;

    using owl::tests::CreateGpuContext;
    using owl::tests::IsGpuTestEnabled;

    std::vector<std::byte> Pattern(const std::size_t size)
    {
        std::vector<std::byte> result(size);
        for (std::size_t index = 0; index < size; ++index)
            result[index] = static_cast<std::byte>((index * 37U + 11U) & 0xffU);
        return result;
    }

    std::vector<std::byte> TrianglePayload()
    {
        struct Vertex
        {
            float position[2];
            float color[3];
        };
        constexpr std::array<Vertex, 3> vertices{{
            {{0.0F, -0.6F}, {1.0F, 0.0F, 0.0F}},
            {{0.6F, 0.6F}, {0.0F, 1.0F, 0.0F}},
            {{-0.6F, 0.6F}, {0.0F, 0.0F, 1.0F}},
        }};
        constexpr std::array<std::uint16_t, 3> indices{0, 1, 2};
        std::vector<std::byte> result;
        const auto vertexBytes = std::as_bytes(std::span{vertices});
        const auto indexBytes = std::as_bytes(std::span{indices});
        result.insert(result.end(), vertexBytes.begin(), vertexBytes.end());
        result.insert(result.end(), indexBytes.begin(), indexBytes.end());
        return result;
    }

    // Each copy submission owns its command pool and completion fence. A producer also
    // owns the binary semaphore borrowed by the consumer until the latter's fence signals.
    struct CopySubmission
    {
        explicit CopySubmission(VkDevice parent) : device(parent) {}
        CopySubmission(const CopySubmission&) = delete;
        CopySubmission& operator=(const CopySubmission&) = delete;
        ~CopySubmission()
        {
            if (pending)
            {
                auto result = Wait();
                if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST)
                    result = vkDeviceWaitIdle(device);
                if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST)
                    std::terminate();
            }
            vkDestroySemaphore(device, signal, nullptr);
            vkDestroyFence(device, fence, nullptr);
            vkDestroyCommandPool(device, pool, nullptr);
        }

        void Begin(std::uint32_t family)
        {
            const VkCommandPoolCreateInfo poolInfo{
                .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
                .queueFamilyIndex = family,
            };
            REQUIRE(vkCreateCommandPool(device, &poolInfo, nullptr, &pool) == VK_SUCCESS);
            const VkCommandBufferAllocateInfo allocate{
                .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                .commandPool = pool,
                .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                .commandBufferCount = 1,
            };
            REQUIRE(vkAllocateCommandBuffers(device, &allocate, &command) == VK_SUCCESS);
            const VkFenceCreateInfo fenceInfo{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            REQUIRE(vkCreateFence(device, &fenceInfo, nullptr, &fence) == VK_SUCCESS);
            const VkCommandBufferBeginInfo begin{
                .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
            };
            REQUIRE(vkBeginCommandBuffer(command, &begin) == VK_SUCCESS);
        }

        void Submit(VkQueue queue, VkSemaphore wait = VK_NULL_HANDLE)
        {
            REQUIRE(vkEndCommandBuffer(command) == VK_SUCCESS);
            const VkCommandBufferSubmitInfo commands{
                .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
                .commandBuffer = command,
            };
            // ALL_COMMANDS orders the ownership operations on Vulkan 1.3.
            const VkSemaphoreSubmitInfo waitInfo{
                .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                .semaphore = wait,
                .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            };
            const VkSemaphoreSubmitInfo signalInfo{
                .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                .semaphore = signal,
                .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            };
            const VkSubmitInfo2 submit{
                .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                .waitSemaphoreInfoCount = wait ? 1U : 0U,
                .pWaitSemaphoreInfos = wait ? &waitInfo : nullptr,
                .commandBufferInfoCount = 1,
                .pCommandBufferInfos = &commands,
                .signalSemaphoreInfoCount = signal ? 1U : 0U,
                .pSignalSemaphoreInfos = signal ? &signalInfo : nullptr,
            };
            const auto result = vkQueueSubmit2(queue, 1, &submit, fence);
            pending = result == VK_SUCCESS;
            REQUIRE(result == VK_SUCCESS);
        }

        VkResult Wait() noexcept
        {
            const auto result = vkWaitForFences(device, 1, &fence, VK_TRUE,
                                                std::numeric_limits<std::uint64_t>::max());
            if (result == VK_SUCCESS || result == VK_ERROR_DEVICE_LOST)
                pending = false;
            return result;
        }

        VkDevice device;
        VkCommandPool pool = VK_NULL_HANDLE;
        VkCommandBuffer command = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkSemaphore signal = VK_NULL_HANDLE;
        bool pending = false;
    };

    void BufferBarrier(VkCommandBuffer command, const VkBufferMemoryBarrier2& barrier)
    {
        const VkDependencyInfo dependency{
            .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .bufferMemoryBarrierCount = 1,
            .pBufferMemoryBarriers = &barrier,
        };
        vkCmdPipelineBarrier2(command, &dependency);
    }

    bool Readback(const owl::vulkan::VulkanDevice& device,
                  const owl::vulkan::VulkanAllocator& allocator,
                  const owl::vulkan::VulkanBuffer& source, std::span<std::byte> output,
                  VkMemoryPropertyFlags& memoryProperties, std::string& error,
                  const bool persistentMapping = false,
                  const CopySubmission* producer = nullptr)
    {
        const owl::vulkan::VulkanBufferDesc desc{
            .size = output.size(),
            .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            .requiredMemory = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
            .preferredMemory = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
            .hostAccess = owl::vulkan::BufferHostAccess::Random,
            .persistentMapping = persistentMapping,
        };
        auto readback = owl::vulkan::VulkanBuffer::Create(allocator, desc, error);
        if (!readback)
            return false;
        if (readback->IsPersistentlyMapped() != persistentMapping)
        {
            error = "Readback mapping mode does not match the requested lifetime";
            return false;
        }
        memoryProperties = readback->MemoryProperties();
        owl::foundation::LogMessage(owl::foundation::LogLevel::Info, "Vulkan",
                                    "Buffer readback memory flags=" +
                                        std::to_string(memoryProperties));
        const auto families = device.QueueFamilies();
        if (!families.graphicsFamily)
        {
            error = "Readback requires a graphics queue family";
            return false;
        }
        CopySubmission copy(device.Get());
        copy.Begin(*families.graphicsFamily);
        if (producer)
        {
            const VkBufferMemoryBarrier2 acquire{
                .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
                .srcStageMask = VK_PIPELINE_STAGE_2_NONE,
                .dstStageMask = CopyStage,
                .dstAccessMask = CopyRead,
                .srcQueueFamilyIndex = *device.DedicatedTransferFamily(),
                .dstQueueFamilyIndex = *families.graphicsFamily,
                .buffer = source.Get(),
                .size = source.Size(),
            };
            BufferBarrier(copy.command, acquire);
        }
        const VkBufferCopy region{.srcOffset = 0, .dstOffset = 0, .size = source.Size()};
        vkCmdCopyBuffer(copy.command, source.Get(), readback->Get(), 1, &region);
        const VkBufferMemoryBarrier2 barrier{
            .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
            .srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
            .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT,
            .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .buffer = readback->Get(),
            .offset = 0,
            .size = readback->Size(),
        };
        BufferBarrier(copy.command, barrier);
        copy.Submit(device.GraphicsQueue(), producer ? producer->signal : VK_NULL_HANDLE);
        REQUIRE(copy.Wait() == VK_SUCCESS);
        return readback->Read(0, output, error);
    }

    void VerifyDedicatedUpload(const owl::tests::GpuContext& context,
                               std::span<const std::byte> payload, bool persistentMapping)
    {
        using namespace owl::vulkan;
        std::string error;
        const auto& device = *context.device;
        const VulkanBufferDesc stagingDesc{
            .size = payload.size(),
            .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            .requiredMemory = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
            .hostAccess = BufferHostAccess::SequentialWrite,
        };
        auto staging = VulkanBuffer::Create(*context.allocator, stagingDesc, error);
        INFO(error);
        REQUIRE(staging);
        REQUIRE(staging->Write(0, payload, error));
        const VulkanBufferDesc destinationDesc{
            .size = payload.size(),
            .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            .requiredMemory = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
        };
        auto destination = VulkanBuffer::Create(*context.allocator, destinationDesc, error);
        REQUIRE(destination);

        CopySubmission transfer(device.Get());
        const auto transferFamily = *device.DedicatedTransferFamily();
        transfer.Begin(transferFamily);
        const VkSemaphoreCreateInfo semaphore{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        REQUIRE(vkCreateSemaphore(device.Get(), &semaphore, nullptr, &transfer.signal) == VK_SUCCESS);
        const VkBufferCopy region{.size = destination->Size()};
        vkCmdCopyBuffer(transfer.command, staging->Get(), destination->Get(), 1, &region);
        const VkBufferMemoryBarrier2 release{
            .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
            .srcStageMask = CopyStage,
            .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_2_NONE,
            .srcQueueFamilyIndex = transferFamily,
            .dstQueueFamilyIndex = *device.QueueFamilies().graphicsFamily,
            .buffer = destination->Get(),
            .size = destination->Size(),
        };
        BufferBarrier(transfer.command, release);
        transfer.Submit(device.DedicatedTransferQueue());
        std::vector<std::byte> actual(payload.size());
        VkMemoryPropertyFlags memoryProperties = 0;
        REQUIRE(Readback(device, *context.allocator, *destination, actual, memoryProperties,
                         error, persistentMapping, &transfer));
        REQUIRE(std::ranges::equal(actual, payload));
    }
} // namespace

TEST_CASE("Buffer upload request policy rejects invalid local inputs", "[vulkan][buffer-upload]")
{
    using owl::vulkan::detail::ValidateBufferUploadArguments;
    constexpr auto usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    CHECK(ValidateBufferUploadArguments(false, false, 1, usage, CopyStage, CopyRead) ==
          BufferUploadValidation::InvalidDevice);
    CHECK(ValidateBufferUploadArguments(true, true, 0, usage, CopyStage, CopyRead) ==
          BufferUploadValidation::EmptyPayload);
    CHECK(ValidateBufferUploadArguments(true, true, 1, 0, CopyStage, CopyRead) ==
          BufferUploadValidation::InvalidUsage);
    CHECK(ValidateBufferUploadArguments(true, true, 1, usage, 0, CopyRead) ==
          BufferUploadValidation::MissingConsumerStage);
    CHECK(ValidateBufferUploadArguments(true, true, 1, usage, CopyStage, 0) ==
          BufferUploadValidation::MissingConsumerAccess);
    CHECK(ValidateBufferUploadArguments(true, false, 1, usage, CopyStage, CopyRead) ==
          BufferUploadValidation::MissingGraphicsQueue);
    CHECK(ValidateBufferUploadArguments(true, true, 1, usage, CopyStage, CopyRead) ==
          BufferUploadValidation::Valid);
}

TEST_CASE("Buffer upload state policy retains unresolved submissions", "[vulkan][buffer-upload]")
{
    using owl::vulkan::detail::StateAfterSubmit;
    using owl::vulkan::detail::StateAfterWait;
    CHECK(StateAfterSubmit(BufferUploadState::NotSubmitted, VK_SUCCESS) ==
          BufferUploadState::Pending);
    CHECK(StateAfterSubmit(BufferUploadState::NotSubmitted, VK_ERROR_DEVICE_LOST) ==
          BufferUploadState::DeviceLost);
    CHECK(StateAfterSubmit(BufferUploadState::NotSubmitted, VK_ERROR_OUT_OF_HOST_MEMORY) ==
          BufferUploadState::NotSubmitted);
    CHECK(StateAfterWait(BufferUploadState::Pending, VK_TIMEOUT) == BufferUploadState::Pending);
    CHECK(StateAfterWait(BufferUploadState::Pending, VK_NOT_READY) == BufferUploadState::Pending);
    CHECK(StateAfterWait(BufferUploadState::Pending, VK_ERROR_DEVICE_LOST) ==
          BufferUploadState::DeviceLost);
    CHECK(StateAfterWait(BufferUploadState::Pending, VK_SUCCESS) == BufferUploadState::Completed);
}

TEST_CASE("Buffer upload rejects early destination transfer", "[vulkan][buffer-upload]")
{
    owl::vulkan::VulkanBufferUpload emptyUpload;
    std::string emptyError;
    CHECK_FALSE(emptyUpload.TakeDestination(emptyError).has_value());
    CHECK_FALSE(emptyError.empty());

    owl::vulkan::VulkanDevice device;
    owl::vulkan::VulkanAllocator allocator;
    std::string error;
    const std::array<std::byte, 1> payload{std::byte{0x42}};
    auto upload = owl::vulkan::VulkanBufferUpload::Create(
        device, allocator, payload, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, CopyStage, CopyRead, error);
    CHECK_FALSE(upload.has_value());
    CHECK_FALSE(error.empty());
}

TEST_CASE("Vulkan buffer upload rejects destination transfer before completion",
          "[vulkan][buffer-upload][integration]")
{
    if (!IsGpuTestEnabled())
        SKIP("Set OWL_RUN_VULKAN_BOOTSTRAP_TEST=1 to run the local GPU upload test");

    std::string error;
    auto context = CreateGpuContext(error);
    INFO(error);
    REQUIRE(context.has_value());
    REQUIRE(context->device.has_value());
    const std::array<std::byte, 1> payload{std::byte{0x42}};
    auto upload = owl::vulkan::VulkanBufferUpload::Create(*context->device, *context->allocator,
                                                          payload, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                                          CopyStage, CopyRead, error);
    INFO(error);
    REQUIRE(upload.has_value());
    CHECK_FALSE(upload->IsPending());
    CHECK_FALSE(upload->TakeDestination(error).has_value());
    CHECK_FALSE(error.empty());

    auto otherDevice = owl::vulkan::VulkanDevice::Create(*context->selection, error);
    REQUIRE(otherDevice.has_value());
    CHECK_FALSE(owl::vulkan::VulkanBufferUpload::Create(*otherDevice, *context->allocator, payload,
                                                        VK_BUFFER_USAGE_TRANSFER_SRC_BIT, CopyStage,
                                                        CopyRead, error));
    CHECK(error.find("allocator belonging to its device") != std::string::npos);
}

TEST_CASE("Vulkan allocation mapping stays isolated through allocator moves and release",
          "[vulkan][buffer][integration]")
{
    if (!IsGpuTestEnabled())
        SKIP("Set OWL_RUN_VULKAN_BOOTSTRAP_TEST=1 to run the local allocator test");

    const bool persistentMapping = GENERATE(false, true);
    CAPTURE(persistentMapping);
    std::string error;
    auto context = CreateGpuContext(error);
    INFO(error);
    REQUIRE(context.has_value());
    VmaTotalStatistics baseline{};
    vmaCalculateStatistics(context->allocator->Get(), &baseline);
    // Declared before buffers so failed assertions also release buffers before this owner.
    std::optional<owl::vulkan::VulkanAllocator> movedAllocator;
    {
        constexpr std::size_t count = 8;
        constexpr std::size_t size = 67;
        const owl::vulkan::VulkanBufferDesc desc{
            .size = size,
            .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            .requiredMemory = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
            .preferredMemory = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
            .hostAccess = owl::vulkan::BufferHostAccess::Random,
            .persistentMapping = persistentMapping,
        };
        std::vector<owl::vulkan::VulkanBuffer> buffers;
        std::array<std::array<std::byte, size>, count> expected{};
        for (std::size_t index = 0; index < count; ++index)
        {
            auto buffer = owl::vulkan::VulkanBuffer::Create(*context->allocator, desc, error);
            REQUIRE(buffer.has_value());
            REQUIRE(buffer->IsPersistentlyMapped() == persistentMapping);
            expected[index].fill(static_cast<std::byte>(index + 1));
            REQUIRE(buffer->Write(0, expected[index], error));
            buffers.push_back(std::move(*buffer));
        }

        movedAllocator.emplace(std::move(*context->allocator));
        CHECK_FALSE(context->allocator->IsValid());
        VmaTotalStatistics active{};
        vmaCalculateStatistics(movedAllocator->Get(), &active);
        CHECK(active.total.statistics.allocationCount ==
              baseline.total.statistics.allocationCount + count);
        owl::foundation::LogMessage(
            owl::foundation::LogLevel::Info, "Vulkan",
            "VMA isolation test: allocations=" +
                std::to_string(active.total.statistics.allocationCount) +
                ", blocks=" + std::to_string(active.total.statistics.blockCount) +
                ", hostFlags=" + std::to_string(buffers.front().MemoryProperties()) +
                ", persistent=" + std::to_string(persistentMapping));
        for (std::size_t index = 0; index < count; ++index)
        {
            const std::array<std::byte, 3> patch{std::byte{0xA1}, std::byte{0xB2},
                                                 static_cast<std::byte>(index)};
            REQUIRE(buffers[index].Write(5, patch, error));
            std::copy(patch.begin(), patch.end(), expected[index].begin() + 5);
            CHECK_FALSE(buffers[index].Write(size - 1, patch, error));
            CHECK(buffers[index].Write(size, {}, error));
            CHECK(buffers[index].IsPersistentlyMapped() == persistentMapping);
        }
        for (std::size_t index = 0; index < count; ++index)
        {
            std::array<std::byte, size> actual{};
            REQUIRE(buffers[index].Read(0, actual, error));
            CHECK(actual == expected[index]);
            std::array<std::byte, 3> partial{};
            REQUIRE(buffers[index].Read(5, partial, error));
            CHECK(std::equal(partial.begin(), partial.end(), expected[index].begin() + 5));
            CHECK_FALSE(buffers[index].Read(size - 1, partial, error));
            CHECK(buffers[index].Read(size, {}, error));
            CHECK(buffers[index].IsPersistentlyMapped() == persistentMapping);
        }
        *context->allocator = std::move(*movedAllocator);
        CHECK_FALSE(movedAllocator->IsValid());
    }
    VmaTotalStatistics released{};
    vmaCalculateStatistics(context->allocator->Get(), &released);
    CHECK(released.total.statistics.allocationCount == baseline.total.statistics.allocationCount);
    CHECK(released.total.statistics.allocationBytes == baseline.total.statistics.allocationBytes);
    // Reserved blocks may remain cached by VMA; they are not live allocations.
}

TEST_CASE("Vulkan buffers enforce host intent independently of physical memory flags",
          "[vulkan][buffer][integration]")
{
    if (!IsGpuTestEnabled())
        SKIP("Set OWL_RUN_VULKAN_BOOTSTRAP_TEST=1 to run the local allocator test");

    const bool persistentMapping = GENERATE(false, true);
    CAPTURE(persistentMapping);
    std::string error;
    auto context = CreateGpuContext(error);
    INFO(error);
    REQUIRE(context.has_value());
    owl::vulkan::VulkanBufferDesc desc{
        .size = 3,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        .preferredMemory = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
    };
    std::array<std::byte, 3> bytes{std::byte{1}, std::byte{2}, std::byte{3}};
    auto gpuOnly = owl::vulkan::VulkanBuffer::Create(*context->allocator, desc, error);
    REQUIRE(gpuOnly.has_value());
    CHECK_FALSE(gpuOnly->Write(0, bytes, error));
    CHECK_FALSE(gpuOnly->Read(0, bytes, error));

    desc.requiredMemory = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    CHECK_FALSE(owl::vulkan::VulkanBuffer::Create(*context->allocator, desc, error));
    desc.hostAccess = owl::vulkan::BufferHostAccess::SequentialWrite;
    desc.persistentMapping = persistentMapping;
    auto staging = owl::vulkan::VulkanBuffer::Create(*context->allocator, desc, error);
    REQUIRE(staging.has_value());
    REQUIRE(staging->IsPersistentlyMapped() == persistentMapping);
    REQUIRE(staging->Write(0, bytes, error));
    CHECK_FALSE(staging->Read(0, bytes, error));
    CHECK_FALSE(staging->Read(3, {}, error));
    std::array<std::byte, 3> copied{};
    VkMemoryPropertyFlags readbackMemoryProperties = 0;
    REQUIRE(Readback(*context->device, *context->allocator, *staging, copied,
                     readbackMemoryProperties, error, persistentMapping));
    CHECK(copied == bytes);

    owl::vulkan::VulkanAllocator emptyAllocator;
    CHECK_FALSE(owl::vulkan::VulkanBuffer::Create(emptyAllocator, desc, error));
}

TEST_CASE("Vulkan buffer host mapping and moves locally", "[vulkan][buffer][integration]")
{
    if (!IsGpuTestEnabled())
        SKIP("Set OWL_RUN_VULKAN_BOOTSTRAP_TEST=1 to run the local GPU buffer test");

    const bool persistentMapping = GENERATE(false, true);
    CAPTURE(persistentMapping);
    std::string error;
    auto context = CreateGpuContext(error);
    INFO(error);
    REQUIRE(context.has_value());
    REQUIRE(context->device.has_value());
    const auto payload = Pattern(37);
    const owl::vulkan::VulkanBufferDesc desc{
        .size = payload.size(),
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        .requiredMemory = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
        .preferredMemory = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
        .hostAccess = owl::vulkan::BufferHostAccess::Random,
        .persistentMapping = persistentMapping,
    };
    auto source = owl::vulkan::VulkanBuffer::Create(*context->allocator, desc, error);
    INFO(error);
    REQUIRE(source.has_value());
    REQUIRE(source->IsPersistentlyMapped() == persistentMapping);
    REQUIRE(source->Write(0, payload, error));
    std::vector<std::byte> actual(payload.size());
    REQUIRE(source->Read(0, actual, error));
    CHECK(actual == payload);

    auto expected = payload;
    for (const auto offset : {std::size_t{0}, std::size_t{5}, std::size_t{34}})
    {
        const std::array patch{std::byte{0xC3}, std::byte{0x17}, std::byte{0xE9}};
        REQUIRE(source->Write(offset, patch, error));
        std::copy(patch.begin(), patch.end(), expected.begin() + offset);
        REQUIRE(source->Read(0, actual, error));
        CHECK(actual == expected);
        std::array<std::byte, 3> partial{};
        REQUIRE(source->Read(offset, partial, error));
        CHECK(partial == patch);
    }
    CHECK(source->Write(37, {}, error));
    CHECK(source->Read(37, {}, error));
    CHECK_FALSE(source->Write(38, {}, error));
    CHECK_FALSE(source->Read(38, {}, error));
    CHECK_FALSE(source->Write(36, std::span{expected}.first(2), error));
    CHECK_FALSE(source->Read(36, std::span{actual}.first(2), error));
    CHECK_FALSE(source->Write(std::numeric_limits<VkDeviceSize>::max(), {}, error));
    CHECK_FALSE(source->Read(std::numeric_limits<VkDeviceSize>::max(), {}, error));

    owl::vulkan::VulkanBuffer moved{std::move(*source)};
    CHECK_FALSE(source->IsValid());
    CHECK_FALSE(source->IsPersistentlyMapped());
    CHECK_FALSE(source->Write(0, expected, error));
    CHECK_FALSE(source->Read(0, actual, error));
    REQUIRE(moved.IsValid());
    CHECK(moved.IsPersistentlyMapped() == persistentMapping);
    std::fill(actual.begin(), actual.end(), std::byte{});
    REQUIRE(moved.Read(0, actual, error));
    CHECK(actual == expected);

    auto replacementDesc = desc;
    replacementDesc.persistentMapping = !persistentMapping;
    auto replacement =
        owl::vulkan::VulkanBuffer::Create(*context->allocator, replacementDesc, error);
    INFO(error);
    REQUIRE(replacement.has_value());
    CHECK(replacement->IsPersistentlyMapped() == !persistentMapping);
    *replacement = std::move(moved);
    CHECK_FALSE(moved.IsValid());
    CHECK_FALSE(moved.IsPersistentlyMapped());
    REQUIRE(replacement->IsValid());
    CHECK(replacement->IsPersistentlyMapped() == persistentMapping);
    std::fill(actual.begin(), actual.end(), std::byte{});
    REQUIRE(replacement->Read(0, actual, error));
    CHECK(actual == expected);
    REQUIRE(replacement->Write(0, payload, error));
    REQUIRE(replacement->Read(0, actual, error));
    CHECK(actual == payload);
}

TEST_CASE("Vulkan buffer upload roundtrips exact byte sizes",
          "[vulkan][buffer-upload][integration]")
{
    if (!IsGpuTestEnabled())
        SKIP("Set OWL_RUN_VULKAN_BOOTSTRAP_TEST=1 to run the local GPU upload test");

    const bool persistentMapping = GENERATE(false, true);
    CAPTURE(persistentMapping);
    std::string error;
    auto context = CreateGpuContext(error, true, true);
    INFO(error);
    REQUIRE(context.has_value());
    REQUIRE(context->device.has_value());

    const auto graphics = *context->device->QueueFamilies().graphicsFamily;
    const auto transfer = context->device->DedicatedTransferFamily();
    REQUIRE(transfer == context->selection->QueueFamilies().dedicatedTransferFamily);
    REQUIRE((context->device->DedicatedTransferQueue() != VK_NULL_HANDLE) == transfer.has_value());
    if (transfer)
        REQUIRE(*transfer != graphics);
    owl::foundation::LogMessage(owl::foundation::LogLevel::Info, "Vulkan",
                                "Buffer upload roundtrip: graphics family " + std::to_string(graphics) +
                                    (transfer ? ", dedicated transfer family " + std::to_string(*transfer)
                                              : ", graphics only (cross-family path untested)"));

    const std::array<std::size_t, 8> sizes{1, 3, 4, 65, 66, 67, 4097, 66};
    for (std::size_t caseIndex = 0; caseIndex < sizes.size(); ++caseIndex)
    {
        const auto size = sizes[caseIndex];
        const auto payload = caseIndex == sizes.size() - 1 ? TrianglePayload() : Pattern(size);
        REQUIRE(payload.size() == size);
        auto upload = owl::vulkan::VulkanBufferUpload::Create(
            *context->device, *context->allocator, payload, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            CopyStage, CopyRead, error);
        INFO(error);
        REQUIRE(upload.has_value());
        CHECK_FALSE(upload->TakeDestination(error).has_value());
        CHECK_FALSE(error.empty());
        owl::foundation::LogMessage(owl::foundation::LogLevel::Info, "Vulkan",
                                    "Buffer upload memory flags: staging=" +
                                        std::to_string(upload->StagingMemoryProperties()));
        const VkResult uploadResult = upload->SubmitAndWait(error);
        if (uploadResult != VK_SUCCESS)
        {
            if (upload->IsPending())
            {
                static_cast<void>(vkDeviceWaitIdle(context->device->Get()));
                static_cast<void>(upload->Wait(error));
            }
            if (upload->IsPending())
                std::terminate();
            CHECK(uploadResult == VK_SUCCESS);
            return;
        }
        auto destination = upload->TakeDestination(error);
        INFO(error);
        REQUIRE(destination.has_value());
        CHECK_FALSE(upload->TakeDestination(error).has_value());
        CHECK_FALSE(error.empty());
        std::vector<std::byte> actual(size);
        VkMemoryPropertyFlags readbackMemoryProperties = 0;
        CHECK(Readback(*context->device, *context->allocator, *destination, actual,
                       readbackMemoryProperties, error, persistentMapping));
        INFO(error);
        CHECK(actual == payload);
        if (transfer)
            VerifyDedicatedUpload(*context, payload, persistentMapping);
        if (destination)
        {
            owl::foundation::LogMessage(owl::foundation::LogLevel::Info, "Vulkan",
                                        "Buffer upload memory flags: destination=" +
                                            std::to_string(destination->MemoryProperties()));
            INFO("destination memory flags: " + std::to_string(destination->MemoryProperties()));
            INFO("readback memory flags: " + std::to_string(readbackMemoryProperties));
            INFO("non-coherent readback: " +
                 std::string{(readbackMemoryProperties & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
                                 ? "false"
                                 : "true"});
        }
    }
}
