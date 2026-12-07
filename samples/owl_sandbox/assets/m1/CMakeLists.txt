# Explicit authoring target. Ordinary Sandbox builds consume the packaged SPIR-V.
include(OwlHlsl)

set(stage_directory "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>")
set(runtime_directory "${CMAKE_BINARY_DIR}/bin/$<CONFIG>/assets/m1")
owl_compile_hlsl_pair("${CMAKE_CURRENT_SOURCE_DIR}" triangle "${stage_directory}" stage_outputs)

# Publish only after both stages succeed. Clean owns only outputs in the build tree.
add_custom_target(OwlTriangleShaders
    DEPENDS ${stage_outputs}
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${stage_outputs} "${CMAKE_CURRENT_SOURCE_DIR}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${runtime_directory}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${stage_outputs} "${runtime_directory}"
    VERBATIM
)
