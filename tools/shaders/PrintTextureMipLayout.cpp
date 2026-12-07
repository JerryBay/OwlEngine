#include "VulkanTexturedQuadLayout.h"

#include <cstddef>
#include <iostream>
#include <type_traits>

int main()
{
    using namespace owl::vulkan::detail;
    static_assert(std::is_same_v<decltype(MipPushConstants::scale), float>);
    static_assert(std::is_same_v<decltype(MipPushConstants::lod), float>);

    std::cout << R"({"set":)" << TextureSetIndex
              << R"(,"binding":)" << TextureSamplerBinding.binding
              << R"(,"descriptorCount":)" << TextureSamplerBinding.descriptorCount
              << R"(,"descriptorType":)" << TextureSamplerBinding.descriptorType
              << R"(,"descriptorStages":)" << TextureSamplerBinding.stageFlags
              << R"(,"pushOffset":)" << MipPushRange.offset
              << R"(,"pushSize":)" << MipPushRange.size
              << R"(,"pushStages":)" << MipPushRange.stageFlags
              << R"(,"members":[{"name":"scale","type":"float","offset":)"
              << offsetof(MipPushConstants, scale)
              << R"(},{"name":"lod","type":"float","offset":)" << offsetof(MipPushConstants, lod)
              << "}]}\n";
    return std::cout ? 0 : 1;
}
