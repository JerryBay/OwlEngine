include_guard(GLOBAL)

find_program(OWL_DXC_EXECUTABLE NAMES dxc
    HINTS "${PROJECT_SOURCE_DIR}/.tools/vulkan-sdk/1.4.357.0/Bin" "$ENV{VULKAN_SDK}/Bin"
    DOC "DXC for rebuilding sample HLSL shaders (Windows Vulkan SDK 1.4.357.0)"
)

function(owl_compile_hlsl_pair source_directory shader_name output_directory result)
    set(stages vert frag)
    set(profiles vs_6_0 ps_6_0)
    set(outputs)
    set(compiler_script "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/CompileHlslStage.cmake")
    foreach(stage profile IN ZIP_LISTS stages profiles)
        set(source "${source_directory}/${shader_name}.${stage}.hlsl")
        set(output "${output_directory}/${shader_name}.${stage}.spv")
        add_custom_command(
            OUTPUT "${output}"
            MAIN_DEPENDENCY "${source}"
            DEPENDS "${compiler_script}"
            COMMAND "${CMAKE_COMMAND}"
                "-DDXC=${OWL_DXC_EXECUTABLE}" "-DSOURCE=${source}"
                "-DPROFILE=${profile}" "-DOUTPUT=${output}"
                -P "${compiler_script}"
            COMMENT "Compiling ${shader_name}.${stage}.hlsl (${profile})"
            VERBATIM
        )
        list(APPEND outputs "${output}")
    endforeach()
    set(${result} "${outputs}" PARENT_SCOPE)
endfunction()
