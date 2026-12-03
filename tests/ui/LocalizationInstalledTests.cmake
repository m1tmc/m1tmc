# SPDX-License-Identifier: MPL-2.0

set(prefix "${TEST_DIRECTORY}/prefix")
file(MAKE_DIRECTORY "${TEST_DIRECTORY}/outside")
execute_process(
    COMMAND "${CMAKE_COMMAND}" --install "${BUILD_DIRECTORY}" --prefix "${prefix}" --config "${BUILD_CONFIG}"
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error
)

if(NOT status EQUAL 0)
    message(FATAL_ERROR "Community installation failed: ${status}: ${output} ${error}")
endif()

file(READ "${CATALOG}" canonical)
file(READ "${prefix}/${DATA_DIRECTORY}/m1tmc/translations/en.json" installed)

if(NOT canonical STREQUAL installed)
    message(FATAL_ERROR "Installed translator reference differs from canonical English")
endif()

file(REMOVE "${prefix}/${DATA_DIRECTORY}/m1tmc/translations/en.json")
execute_process(
    COMMAND "${CMAKE_COMMAND}"
        "-DAPPLICATION=${prefix}/${BIN_DIRECTORY}/m1tmc"
        "-DTEST_DIRECTORY=${TEST_DIRECTORY}/config"
        -P "${CLI_TEST}"
    WORKING_DIRECTORY "${TEST_DIRECTORY}/outside"
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error
)

if(NOT status EQUAL 0)
    message(FATAL_ERROR "Installed localization failed outside the source tree: ${status}: ${output} ${error}")
endif()
