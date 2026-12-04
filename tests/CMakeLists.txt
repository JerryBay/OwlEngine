find_package(Vulkan REQUIRED)
find_package(VulkanMemoryAllocator CONFIG REQUIRED)
find_package(imgui CONFIG REQUIRED)

set(OWL_FOUNDATION_TEST_SOURCES
    foundation/AssertTests.cpp
    foundation/BuildInfoTests.cpp
    foundation/CommandLineTests.cpp
    foundation/LogTests.cpp
)

set(OWL_PLATFORM_TEST_SOURCES
    platform/PlatformTests.cpp
    platform/WindowTests.cpp
)

set(OWL_VULKAN_TEST_SOURCES
    vulkan/DeviceSelectionTests.cpp
    vulkan/DeviceTests.cpp
    vulkan/BufferTests.cpp
    vulkan/BufferUploadTests.cpp
    vulkan/UploadArenaTests.cpp
    vulkan/UploadArenaIntegrationTests.cpp
    vulkan/UploadOverlapTests.cpp
    vulkan/UploadOverlapRun.cpp
    vulkan/UploadOverlapRun.h
    vulkan/UploadOverlapScene.cpp
    vulkan/UploadOverlapScene.h
    vulkan/ResourceRetirementTests.cpp
    vulkan/FrameTests.cpp
    vulkan/ImageTests.cpp
    vulkan/ImageResourceTests.cpp
    vulkan/ImageUploadTests.cpp
    vulkan/ImageUploadIntegrationTests.cpp
    vulkan/MipChainTests.cpp
    vulkan/MemoryStatsTests.cpp
    vulkan/GpuTestContext.cpp
    vulkan/GpuTestContext.h
    vulkan/SwapchainTests.cpp
    vulkan/TexturePipelineTests.cpp
    vulkan/TextureBindingTests.cpp
    vulkan/TextureSamplingTests.cpp
    vulkan/TrianglePipelineTests.cpp
    vulkan/VulkanBootstrapTests.cpp
)

add_executable(OwlUnitTests)

target_sources(OwlUnitTests PRIVATE
    ${OWL_FOUNDATION_TEST_SOURCES}
    ${OWL_PLATFORM_TEST_SOURCES}
    ${OWL_VULKAN_TEST_SOURCES}
)

source_group("foundation" FILES ${OWL_FOUNDATION_TEST_SOURCES})
source_group("platform" FILES ${OWL_PLATFORM_TEST_SOURCES})
source_group("vulkan" FILES ${OWL_VULKAN_TEST_SOURCES})

target_include_directories(OwlUnitTests PRIVATE
    "${PROJECT_SOURCE_DIR}/engine/vulkan/src"
    "${PROJECT_SOURCE_DIR}/engine/platform/src/sdl"
)

target_link_libraries(OwlUnitTests PRIVATE
    Catch2::Catch2WithMain
    OwlFoundation
    OwlPlatform
    OwlVulkan
    Vulkan::Vulkan
    GPUOpen::VulkanMemoryAllocator
    imgui::imgui
)

owl_enable_warnings(OwlUnitTests)
target_compile_definitions(OwlUnitTests PRIVATE
    OWL_TRIANGLE_TEST_ASSET_DIR="${PROJECT_SOURCE_DIR}/samples/owl_sandbox/assets/m1"
    OWL_TEXTURE_TEST_ASSET_DIR="${PROJECT_SOURCE_DIR}/samples/owl_sandbox/assets/m2"
)
# Keep discovered executable paths separate for each Visual Studio configuration.
# Validation callbacks log errors without failing Catch2 assertions; CTest must reject them.
catch_discover_tests(OwlUnitTests
    DISCOVERY_MODE PRE_TEST
    PROPERTIES FAIL_REGULAR_EXPRESSION "[[]error[]] [[]VulkanValidation[]]"
)
