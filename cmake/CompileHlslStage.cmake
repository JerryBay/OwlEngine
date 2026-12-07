cmake_minimum_required(VERSION 3.28)

if(NOT EXISTS "${DXC}")
    message(FATAL_ERROR "Compiling ${SOURCE} needs DXC from Windows Vulkan SDK 1.4.357.0. "
        "Configure with -DOWL_DXC_EXECUTABLE=<path-to-dxc.exe>.")
endif()
execute_process(COMMAND "${DXC}" --version OUTPUT_VARIABLE version
    OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
if(NOT version MATCHES "1\\.9\\.0\\.5399 \\(a107ba613\\)")
    message(FATAL_ERROR "Expected DXC 1.9.0.5399 (a107ba613) from Windows Vulkan SDK 1.4.357.0. "
        "Found '${version}' at ${DXC}.")
endif()

cmake_path(GET OUTPUT PARENT_PATH stage_directory)
file(MAKE_DIRECTORY "${stage_directory}")
execute_process(
    COMMAND "${DXC}" -spirv -fspv-target-env=vulkan1.3 -E main -T "${PROFILE}"
        -fdiagnostics-format=msvc -Fo "${OUTPUT}.tmp" "${SOURCE}"
    COMMAND_ERROR_IS_FATAL ANY
)
file(RENAME "${OUTPUT}.tmp" "${OUTPUT}")
