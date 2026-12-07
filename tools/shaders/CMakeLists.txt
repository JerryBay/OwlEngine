find_package(Vulkan REQUIRED)
add_executable(OwlPrintTextureMipLayout EXCLUDE_FROM_ALL PrintTextureMipLayout.cpp)
set_target_properties(OwlPrintTextureMipLayout PROPERTIES EXCLUDE_FROM_DEFAULT_BUILD TRUE)
target_include_directories(OwlPrintTextureMipLayout PRIVATE "${PROJECT_SOURCE_DIR}/engine/vulkan/src")
target_link_libraries(OwlPrintTextureMipLayout PRIVATE Vulkan::Headers)
owl_enable_warnings(OwlPrintTextureMipLayout)

find_program(OWL_SPIRV_CROSS_EXECUTABLE NAMES spirv-cross
    HINTS "${PROJECT_SOURCE_DIR}/.tools/vulkan-sdk/1.4.357.0/Bin" "$ENV{VULKAN_SDK}/Bin"
    DOC "SPIRV-Cross CLI for the offline texture mip layout check"
)
find_program(OWL_POWERSHELL_EXECUTABLE NAMES powershell pwsh)

set(mip_assets "${PROJECT_SOURCE_DIR}/samples/owl_sandbox/assets/m2")
set(reflection_file "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/texture_mips.reflection.json")
add_custom_target(OwlTextureMipReflection
    COMMAND "${OWL_POWERSHELL_EXECUTABLE}" -NoProfile -ExecutionPolicy Bypass -File
        "${CMAKE_CURRENT_SOURCE_DIR}/CheckTextureMipLayout.ps1"
        -SpirvCross "${OWL_SPIRV_CROSS_EXECUTABLE}" -LayoutTool "$<TARGET_FILE:OwlPrintTextureMipLayout>"
        -Vertex "${mip_assets}/texture_mips.vert.spv" -Fragment "${mip_assets}/texture_mips.frag.spv"
        -OutputPath "${reflection_file}" -CMakeCommand "${CMAKE_COMMAND}"
    BYPRODUCTS "${reflection_file}"
    COMMENT "Checking texture_mips SPIR-V against the Vulkan pipeline layout"
    VERBATIM
)
