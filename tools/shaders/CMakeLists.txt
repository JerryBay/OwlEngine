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
set(check_mip_layout "${OWL_POWERSHELL_EXECUTABLE}" -NoProfile -ExecutionPolicy Bypass -File
    "${CMAKE_CURRENT_SOURCE_DIR}/CheckTextureMipLayout.ps1"
    -SpirvCross "${OWL_SPIRV_CROSS_EXECUTABLE}" -LayoutTool "$<TARGET_FILE:OwlPrintTextureMipLayout>"
    -CMakeCommand "${CMAKE_COMMAND}"
)
add_custom_target(OwlTextureMipReflection
    COMMAND ${check_mip_layout}
        -Vertex "${mip_assets}/texture_mips.vert.spv" -Fragment "${mip_assets}/texture_mips.frag.spv"
        -OutputPath "${reflection_file}"
    BYPRODUCTS "${reflection_file}"
    COMMENT "Checking texture_mips SPIR-V against the Vulkan pipeline layout"
    VERBATIM
)

include(OwlHlsl)
set(staged_mips "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/staged")
set(runtime_mips "${CMAKE_BINARY_DIR}/bin/$<CONFIG>/assets/m2")
owl_compile_hlsl_pair("${mip_assets}" texture_mips "${staged_mips}" staged_outputs)
add_custom_target(OwlTextureMipShaders
    DEPENDS ${staged_outputs}
    COMMAND ${check_mip_layout}
        -Vertex "${staged_mips}/texture_mips.vert.spv" -Fragment "${staged_mips}/texture_mips.frag.spv"
        -OutputPath "${staged_mips}/texture_mips.reflection.json"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${staged_outputs} "${mip_assets}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${runtime_mips}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${staged_outputs} "${runtime_mips}"
    BYPRODUCTS "${staged_mips}/texture_mips.reflection.json"
    COMMENT "Checking new texture_mips shaders before publishing"
    VERBATIM
)
