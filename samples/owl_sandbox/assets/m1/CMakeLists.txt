# Explicit authoring target. Ordinary Sandbox builds consume the packaged SPIR-V.
find_program(OWL_DXC_EXECUTABLE NAMES dxc
    HINTS "${PROJECT_SOURCE_DIR}/.tools/vulkan-sdk/1.4.357.0/Bin" "$ENV{VULKAN_SDK}/Bin"
    DOC "DXC for rebuilding the triangle shaders (Windows Vulkan SDK 1.4.357.0)"
)

set(stage_directory "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>")
set(runtime_directory "${CMAKE_BINARY_DIR}/bin/$<CONFIG>/assets/m1")
set(stages vert frag)
set(profiles vs_6_0 ps_6_0)
foreach(stage profile IN ZIP_LISTS stages profiles)
    set(source "${CMAKE_CURRENT_SOURCE_DIR}/triangle.${stage}.hlsl")
    set(output "${stage_directory}/triangle.${stage}.spv")
    add_custom_command(
        OUTPUT "${output}"
        MAIN_DEPENDENCY "${source}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/CompileStage.cmake"
        COMMAND "${CMAKE_COMMAND}"
            "-DDXC=${OWL_DXC_EXECUTABLE}" "-DSOURCE=${source}"
            "-DPROFILE=${profile}" "-DOUTPUT=${output}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/CompileStage.cmake"
        COMMENT "Compiling triangle.${stage}.hlsl (${profile})"
        VERBATIM
    )
    list(APPEND stage_outputs "${output}")
endforeach()

# Publish only after both stages succeed. Clean owns only outputs in the build tree.
add_custom_target(OwlTriangleShaders
    DEPENDS ${stage_outputs}
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${stage_outputs} "${CMAKE_CURRENT_SOURCE_DIR}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${runtime_directory}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${stage_outputs} "${runtime_directory}"
    VERBATIM
)
