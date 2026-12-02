# SPDX-License-Identifier: MPL-2.0

file(MAKE_DIRECTORY "${TEST_DIRECTORY}/m1tmc/translations")
file(WRITE "${TEST_DIRECTORY}/m1tmc/translations/test.json" [=[
{"language":"test","plural_rule":"other","messages":{"cli.mutation_help":"Unicode café 世界.\n"}}
]=])

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "XDG_CONFIG_HOME=${TEST_DIRECTORY}" "M1TMC_LANGUAGE=test" "${APPLICATION}" inspect-mutations --help
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error
)

if(NOT status EQUAL 0 OR NOT output MATCHES "Unicode café 世界" OR NOT error STREQUAL "")
    message(FATAL_ERROR "Environment language selection failed: ${status}: ${output} ${error}")
endif()

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "XDG_CONFIG_HOME=${TEST_DIRECTORY}" "M1TMC_LANGUAGE=test" "${APPLICATION}" --language en inspect-mutations --help
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error
)

if(NOT status EQUAL 0 OR NOT output MATCHES "Regenerates and verifies" OR NOT error STREQUAL "")
    message(FATAL_ERROR "Explicit English override failed: ${status}: ${output} ${error}")
endif()

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "XDG_CONFIG_HOME=${TEST_DIRECTORY}" "M1TMC_LANGUAGE=en" "${APPLICATION}" --language ../test --version
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error
)

if(NOT status EQUAL 0 OR NOT output MATCHES "m1tmc Community" OR NOT error MATCHES "Invalid language selection; using English")
    message(FATAL_ERROR "Invalid language fallback changed version output: ${status}: ${output} ${error}")
endif()

execute_process(COMMAND "${APPLICATION}" --language RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error)

if(NOT status EQUAL 1 OR NOT error MATCHES "requires a language tag")
    message(FATAL_ERROR "Missing language argument was not rejected: ${status}: ${output} ${error}")
endif()
