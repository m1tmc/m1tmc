# SPDX-License-Identifier: MPL-2.0

file(MAKE_DIRECTORY "${TEST_DIRECTORY}/m1tmc/translations")
file(REMOVE "${TEST_DIRECTORY}/m1tmc/workbench.json")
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

if(NOT status EQUAL 0 OR NOT output MATCHES "Regenerates and checks saved packet variants locally" OR NOT error STREQUAL "")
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

file(WRITE "${TEST_DIRECTORY}/m1tmc/translations/test.json" [=[
{
    "language": "test",
    "plural_rule": "one-other",
    "messages": {
        "cli.help": "Aide café 世界\n",
        "cli.options.unknown": "Option {option} — inconnue",
        "cli.capture.help": "Capture café 世界\n",
        "cli.capture.options.invalid": "{option} — valeur invalide",
        "cli.capture.source": "Fichier {path}\n",
        "cli.capture.records_page": "{shown}/{matched}/{valid}/{invalid} — {loss} offset {offset}\n",
        "cli.coverage.summary": "Couverture {protocol} 世界\n",
        "cli.coverage.option": "wrong {parameter}",
        "cli.fingerprint.ids": "Identifiants positifs 世界.",
        "cli.script_valid": {
            "one": "Une étape: {protocol}, {steps}, {sends}, {duration} café.\n",
            "other": "Plusieurs étapes: {duration}, {sends}, {steps}, {protocol} 世界.\n"
        }
    }
}
]=])

function(check_cli language expected_status expected_output expected_error)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env "XDG_CONFIG_HOME=${TEST_DIRECTORY}" "M1TMC_LANGUAGE=${language}" "${APPLICATION}" ${ARGN}
        RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error
    )

    if(NOT status EQUAL expected_status OR NOT output STREQUAL expected_output OR NOT error STREQUAL expected_error)
        message(FATAL_ERROR "CLI mismatch for ${ARGN}: status=${status}, stdout=[${output}], stderr=[${error}]")
    endif()
endfunction()

check_cli(test 0 "Aide café 世界\n\n" "" --help)
check_cli(test 1 "" "Option --café — inconnue\n" --mode relay --café value 127.0.0.1 25565 localhost 25565)
check_cli(test 0 "Capture café 世界\n" "" inspect-capture --help)
check_cli(test 1 "" "--limit — valeur invalide\nCapture café 世界\n" inspect-capture unused --limit zero)
check_cli(test 1 "" "Unknown coverage option or invalid value.\nUsage: m1tmc protocol-coverage [--protocol number] [--direction c2s|s2c|both] [--status supported|conditional|gaps|missing|all] [--name substring]\nm1tmc protocol-coverage --list-protocols\nStatic audit of a bundled Play schema; no connection or capture required.\n" protocol-coverage --unknown value)
check_cli(test 1 "" "Identifiants positifs 世界.\n" inspect-fingerprint unused --session zero)
check_cli(test 0 "Usage: m1tmc compare-campaigns <before.json> <after.json>\nSaved files are read-only. Observations do not prove causation or Minecraft acceptance.\n" "" compare-campaigns --help)

file(WRITE "${TEST_DIRECTORY}/empty.jsonl" "")
check_cli(test 0 "Fichier ${TEST_DIRECTORY}/empty.jsonl\n0/0/0/0 — 0 offset 0\nCapture filters, size limits and unrecorded events may leave gaps; zero reported loss does not prove completeness.\n" "" inspect-capture "${TEST_DIRECTORY}/empty.jsonl")
check_cli(en 0 "Offline capture: ${TEST_DIRECTORY}/empty.jsonl\nRecords: 0 valid, 0 invalid; 0 matched, 0 shown (offset 0). Reported event loss: 0.\nCapture filters, size limits and unrecorded events may leave gaps; zero reported loss does not prove completeness.\n" "" inspect-capture "${TEST_DIRECTORY}/empty.jsonl")

file(WRITE "${TEST_DIRECTORY}/one.m1script" "protocol 772\nsend c2s 52 0000\n")
file(WRITE "${TEST_DIRECTORY}/many.m1script" "protocol 772\nsend c2s 52 0000\nsend c2s 52 0001\n")
check_cli(test 0 "Une étape: 772, 1, 1, 100 café.\n" "" script-check "${TEST_DIRECTORY}/one.m1script")
check_cli(test 0 "Plusieurs étapes: 200, 2, 2, 772 世界.\n" "" script-check "${TEST_DIRECTORY}/many.m1script")
check_cli(en 0 "Usage: m1tmc script-check <file.m1t>\nCheck the script without running it, opening datasets or sending packets.\n" "" script-check --help)
check_cli(en 0 "Usage: m1tmc script-run <file.m1t> [inputs.json] [--recording name file.jsonl]... [--allow-outputs private.json]\nRun a local script. Supply execution inputs as a JSON object.\nUse --recording for each capture profile input.\nUse --allow-outputs to grant access to specific datasets and destinations.\n" "" script-run --help)
check_cli(en 0 "Valid script for protocol 772 with 1 step.\nSend or replacement steps: 1. Maximum wait including send spacing: 100 ms.\nValues are checked at runtime. Nothing sent.\n" "" script-check "${TEST_DIRECTORY}/one.m1script")

file(WRITE "${TEST_DIRECTORY}/local.m1t" "show 1\n")
check_cli(en 0 "Valid local script with 1 step. Values are checked at runtime. Nothing ran.\n" "" script-check "${TEST_DIRECTORY}/local.m1t")

file(WRITE "${TEST_DIRECTORY}/settings.json" [=[
{"schema_version":1,"kind":"m1tmc_campaign_settings","recipe":"field slotId 0,1","options":{"first_case":1,"last_case":2,"delay_ms":250,"write_timeout_ms":7500,"response_ms":500}}
]=])

foreach(arguments IN ITEMS "--version" "protocol-coverage;--list-protocols" "inspect-campaign-settings;${TEST_DIRECTORY}/settings.json")
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env "XDG_CONFIG_HOME=${TEST_DIRECTORY}" "M1TMC_LANGUAGE=en" "${APPLICATION}" ${arguments}
        RESULT_VARIABLE english_status OUTPUT_VARIABLE english_output ERROR_VARIABLE english_error
    )
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env "XDG_CONFIG_HOME=${TEST_DIRECTORY}" "M1TMC_LANGUAGE=test" "${APPLICATION}" ${arguments}
        RESULT_VARIABLE translated_status OUTPUT_VARIABLE translated_output ERROR_VARIABLE translated_error
    )

    if(NOT english_status EQUAL 0 OR NOT translated_status EQUAL 0 OR NOT english_output STREQUAL translated_output OR NOT english_error STREQUAL "" OR NOT translated_error STREQUAL "")
        message(FATAL_ERROR "Language changed stable output for ${arguments}: ${english_status}, ${translated_status}, ${english_output}, ${translated_output}, ${english_error}, ${translated_error}")
    endif()
endforeach()

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "XDG_CONFIG_HOME=${TEST_DIRECTORY}" "M1TMC_LANGUAGE=test" "${APPLICATION}" protocol-coverage --protocol 772 --name l02-nonexistent-packet
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error
)

if(NOT status EQUAL 0 OR NOT output STREQUAL "Couverture 772 世界\nMatching packets: supported=0 conditional=0 gaps=0 missing=0\nReasons (affected matching packet types, not occurrences):\n" OR NOT error STREQUAL "")
    message(FATAL_ERROR "Translated coverage must preserve identifiers and counters: ${status}: ${output} ${error}")
endif()

file(WRITE "${TEST_DIRECTORY}/m1tmc/translations/quoted.json" [=[
{"language":"quoted","plural_rule":"other","messages":{"cli.compare.path":"Chemin 世界"}}
]=])
check_cli(quoted 1 "" "Left line 1: \"Chemin 世界\"\n" compare-packets "${TEST_DIRECTORY}/absent" 1 "${TEST_DIRECTORY}/absent" 1)
check_cli(test 1 "" "Option --{option} — inconnue\n" --mode relay "--{option}" value 127.0.0.1 25565 localhost 25565)

file(WRITE "${TEST_DIRECTORY}/m1tmc/workbench.json" [=[
{"version":1,"language":"test","packet_colors":false,"panes":{"repeater":{"width_percent":45}}}
]=])
check_cli("" 0 "Aide café 世界\n\n" "" --help)
check_cli(en 0 "Usage: m1tmc compare-campaigns <before.json> <after.json>\nSaved files are read-only. Observations do not prove causation or Minecraft acceptance.\n" "" compare-campaigns --help)
check_cli(test 0 "Usage: m1tmc compare-campaigns <before.json> <after.json>\nSaved files are read-only. Observations do not prove causation or Minecraft acceptance.\n" "" --language en compare-campaigns --help)

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "XDG_CONFIG_HOME=${TEST_DIRECTORY}" "M1TMC_LANGUAGE=test" "${APPLICATION}" --language en --help
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error
)

if(NOT status EQUAL 0 OR output MATCHES "Aide" OR NOT output MATCHES "^m1tmc Community" OR NOT error STREQUAL "")
    message(FATAL_ERROR "Explicit English must override environment and saved language: ${status}: ${output} ${error}")
endif()

set(english_output "${output}")
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "XDG_CONFIG_HOME=${TEST_DIRECTORY}" "M1TMC_LANGUAGE=en" "${APPLICATION}" --help
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error
)

if(NOT status EQUAL 0 OR NOT output STREQUAL english_output OR NOT error STREQUAL "")
    message(FATAL_ERROR "Environment English must override the saved language: ${status}: ${output} ${error}")
endif()

check_cli(quoted 1 "" "Left line 1: \"Chemin 世界\"\n" compare-packets "${TEST_DIRECTORY}/absent" 1 "${TEST_DIRECTORY}/absent" 1)

file(READ "${TEST_DIRECTORY}/m1tmc/workbench.json" preferences)

if(NOT preferences MATCHES "\"language\":\"test\"" OR NOT preferences MATCHES "\"packet_colors\":false")
    message(FATAL_ERROR "Launch overrides must not rewrite saved preferences: ${preferences}")
endif()

file(WRITE "${TEST_DIRECTORY}/m1tmc/workbench.json" "{\"version\":1,\"language\":\"missing\"}")
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "XDG_CONFIG_HOME=${TEST_DIRECTORY}" "M1TMC_LANGUAGE=" "${APPLICATION}" --version
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error
)

if(NOT status EQUAL 0 OR NOT output MATCHES "m1tmc Community" OR NOT error MATCHES "Language catalog unavailable; using English")
    message(FATAL_ERROR "An unavailable saved catalog must fall back with feedback: ${status}: ${output} ${error}")
endif()

file(WRITE "${TEST_DIRECTORY}/m1tmc/workbench.json" "{broken")
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "XDG_CONFIG_HOME=${TEST_DIRECTORY}" "M1TMC_LANGUAGE=" "${APPLICATION}" --version
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error
)

if(NOT status EQUAL 0 OR NOT output MATCHES "m1tmc Community" OR NOT error STREQUAL "")
    message(FATAL_ERROR "Malformed preferences must retain the existing default behavior: ${status}: ${output} ${error}")
endif()

file(REMOVE "${TEST_DIRECTORY}/m1tmc/workbench.json")
