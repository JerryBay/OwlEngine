#pragma once

#include <vulkan/vulkan.h>

#include <cstddef>
#include <cstdint>

namespace owl::vulkan::detail
{
    inline constexpr std::uint32_t TextureSetIndex = 0;
    inline constexpr VkDescriptorSetLayoutBinding TextureSamplerBinding{
        .binding = 0,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .descriptorCount = 1,
        .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
        .pImmutableSamplers = nullptr,
    };

    struct MipPushConstants
    {
        float scale;
        float lod;
    };
    static_assert(sizeof(MipPushConstants) == 8);
    static_assert(offsetof(MipPushConstants, lod) == 4);

    inline constexpr VkPushConstantRange MipPushRange{
        .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
        .offset = 0,
        .size = sizeof(MipPushConstants),
    };
} // namespace owl::vulkan::detail
