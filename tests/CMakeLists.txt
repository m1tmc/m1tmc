# SPDX-License-Identifier: MPL-2.0

function(m1tmc_add_test name source library)
    if(NOT TARGET ${library})
        return()
    endif()

    set(target m1tmc_${name})

    add_executable(${target} ${source} TestSupport.hpp)
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(${target} PRIVATE ${library} ${ARGN})

    if(WIN32 AND MSVC)
        target_link_options(${target} PRIVATE "/MANIFEST:EMBED" "/MANIFESTINPUT:${PROJECT_SOURCE_DIR}/cmake/Windows.manifest")
    endif()

    set_target_properties(${target} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")

    add_test(NAME ${name} COMMAND ${target})
endfunction()

if(TARGET m1tmc)
    if(UNIX)
        add_test(NAME localization_cli_tests COMMAND "${CMAKE_COMMAND}"
            "-DAPPLICATION=$<TARGET_FILE:m1tmc>"
            "-DTEST_DIRECTORY=${PROJECT_BINARY_DIR}/test-data/localization"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/ui/LocalizationCliTests.cmake"
        )
        add_test(NAME localization_installed_tests COMMAND "${CMAKE_COMMAND}"
            "-DBUILD_DIRECTORY=${PROJECT_BINARY_DIR}"
            "-DBUILD_CONFIG=$<CONFIG>"
            "-DTEST_DIRECTORY=${PROJECT_BINARY_DIR}/test-data/localization-installed"
            "-DBIN_DIRECTORY=${CMAKE_INSTALL_BINDIR}"
            "-DDATA_DIRECTORY=${CMAKE_INSTALL_DATAROOTDIR}"
            "-DCATALOG=${PROJECT_SOURCE_DIR}/translations/en.json"
            "-DCLI_TEST=${CMAKE_CURRENT_SOURCE_DIR}/ui/LocalizationCliTests.cmake"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/ui/LocalizationInstalledTests.cmake"
        )
    endif()

    add_test(NAME application_version_tests COMMAND m1tmc --version)
    set_tests_properties(application_version_tests PROPERTIES PASS_REGULAR_EXPRESSION "m1tmc Community ${PROJECT_VERSION}")
endif()

m1tmc_add_test(localization_tests ui/LocalizationTests.cpp m1tmc_ui)
m1tmc_add_test(tui_localization_tests ui/TuiLocalizationTests.cpp m1tmc_ui)
m1tmc_add_test(cli_localization_tests app/CliLocalizationTests.cpp m1tmc_connection)

m1tmc_add_test(platform_files_tests core/PlatformFilesTests.cpp m1tmc_core)
m1tmc_add_test(synchronized_output_tests core/SynchronizedOutputTests.cpp m1tmc_core)

m1tmc_add_test(english_catalog_tests ui/EnglishCatalogTests.cpp m1tmc_core)
target_include_directories(m1tmc_english_catalog_tests PRIVATE "${PROJECT_BINARY_DIR}/generated")
target_compile_definitions(m1tmc_english_catalog_tests PRIVATE M1TMC_ENGLISH_CATALOG_FILE="${PROJECT_SOURCE_DIR}/translations/en.json")

if(WIN32 AND TARGET m1tmc_ui)
    m1tmc_add_test(terminal_io_tests ui/TerminalIoWindowsTests.cpp m1tmc_ui)
    set_tests_properties(terminal_io_tests PROPERTIES TIMEOUT 15)
endif()

m1tmc_add_test(codec_tests core/CodecTests.cpp m1tmc_core)
m1tmc_add_test(float_parsing_tests core/FloatParsingTests.cpp m1tmc_core)
m1tmc_add_test(compression_tests core/MinecraftCompressionTests.cpp m1tmc_core)
m1tmc_add_test(crypto_tests core/CryptoTests.cpp m1tmc_core)

m1tmc_add_test(handshake_tests protocol/HandshakePacketDecoderTests.cpp m1tmc_core)
m1tmc_add_test(status_tests protocol/StatusPacketDecoderTests.cpp m1tmc_core)
m1tmc_add_test(login_tests protocol/LoginPacketDecoderTests.cpp m1tmc_core)
m1tmc_add_test(configuration_tests protocol/ConfigurationPacketDecoderTests.cpp m1tmc_core)
m1tmc_add_test(packet_tests protocol/MinecraftPacketDecoderTests.cpp m1tmc_core)
m1tmc_add_test(protocol_version_tests protocol/ProtocolVersionTests.cpp m1tmc_transport)
m1tmc_add_test(packet_catalog_tests protocol/PacketCatalogTests.cpp m1tmc_core)
m1tmc_add_test(block_state_publication_tests protocol/BlockStatePublicationTests.cpp m1tmc_core)
set_tests_properties(block_state_publication_tests PROPERTIES TIMEOUT 30)
m1tmc_add_test(protocol_coverage_tests protocol/ProtocolCoverageTests.cpp m1tmc_core)
m1tmc_add_test(packet_structure_tests protocol/StructuredPacketTests.cpp m1tmc_core)
m1tmc_add_test(packet_field_tests protocol/PacketFieldEditorTests.cpp m1tmc_core)
m1tmc_add_test(packet_field_map_tests protocol/PacketFieldMapTests.cpp m1tmc_core)
m1tmc_add_test(nbt_inspection_tests protocol/NbtInspectionTests.cpp m1tmc_core)

m1tmc_add_test(packet_document_tests protocol/PacketDocumentTests.cpp m1tmc_core)
target_sources(m1tmc_packet_document_tests PRIVATE
    protocol/PacketJsonTests.cpp
    protocol/PacketJsonTests.hpp
    protocol/ProtocolTestSupport.hpp
)

m1tmc_add_test(nbt_field_tests protocol/NbtFieldEditorTests.cpp m1tmc_core)
m1tmc_add_test(custom_payload_tests protocol/CustomPayloadTests.cpp m1tmc_core)

m1tmc_add_test(agent_protocol_tests agent/AgentProtocolTests.cpp m1tmc_agent)

add_executable(m1tmc_agent_ipc_tests agent/AgentIpcTests.cpp)
target_include_directories(m1tmc_agent_ipc_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(m1tmc_agent_ipc_tests PRIVATE m1tmc_agent)
set_target_properties(m1tmc_agent_ipc_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")

if(WIN32 AND MSVC)
    target_link_options(m1tmc_agent_ipc_tests PRIVATE "/MANIFEST:EMBED" "/MANIFESTINPUT:${PROJECT_SOURCE_DIR}/cmake/Windows.manifest")
endif()

m1tmc_add_test(agent_key_store_tests agent/AgentKeyStoreTests.cpp m1tmc_agent)
m1tmc_add_test(agent_key_receiver_tests agent/AgentKeyReceiverTests.cpp m1tmc_agent)
m1tmc_add_test(agent_session_tests agent/AgentSessionTests.cpp m1tmc_agent)

m1tmc_add_test(agent_input_control_tests agent/AgentInputControlTests.cpp m1tmc_connection)
set_tests_properties(agent_input_control_tests PROPERTIES LABELS sockets TIMEOUT 60)

m1tmc_add_test(proxy_policy_tests transport/ProxyPolicyTests.cpp m1tmc_transport)

m1tmc_add_test(play_packet_event_tests transport/PlayPacketEventTests.cpp m1tmc_transport)
target_sources(m1tmc_play_packet_event_tests PRIVATE
    transport/PlayPacketDispatcherTests.cpp
    transport/TransportObservationTests.cpp
    transport/PlayPacketEventTests.hpp
)

m1tmc_add_test(proxy_stream_tests transport/ProxyStreamTests.cpp m1tmc_transport)
target_sources(m1tmc_proxy_stream_tests PRIVATE
    transport/ProxyWorkspaceTests.cpp
    transport/ProxyObserverTests.cpp
    transport/ProxyStreamTests.hpp
)

m1tmc_add_test(proxy_lifecycle_tests transport/ProxyLifecycleTests.cpp m1tmc_transport)
m1tmc_add_test(session_statistics_tests transport/SessionStatisticsTests.cpp m1tmc_transport)
m1tmc_add_test(concurrent_session_tests transport/ConcurrentSessionTests.cpp m1tmc_transport)
m1tmc_add_test(version_session_tests transport/VersionSessionTests.cpp m1tmc_transport)
m1tmc_add_test(draft_sending_tests transport/DraftSendingTests.cpp m1tmc_transport)
m1tmc_add_test(interception_command_tests transport/InterceptionCommandTests.cpp m1tmc_transport)
m1tmc_add_test(packet_injection_tests transport/PacketInjectionTests.cpp m1tmc_transport)

m1tmc_add_test(network_delay_tests transport/NetworkDelayTests.cpp m1tmc_transport)
set_tests_properties(network_delay_tests PROPERTIES TIMEOUT 30 LABELS sockets SKIP_RETURN_CODE 77)
add_test(NAME network_delay_scheduler_tests COMMAND m1tmc_network_delay_tests --no-sockets)
set_tests_properties(network_delay_scheduler_tests PROPERTIES TIMEOUT 10)

m1tmc_add_test(local_geometry_tests research/world/LocalGeometryTests.cpp m1tmc_research ZLIB::ZLIB)
target_include_directories(m1tmc_local_geometry_tests PRIVATE "${PROJECT_BINARY_DIR}/generated")

m1tmc_add_test(block_geometry_tests research/world/BlockGeometryTests.cpp m1tmc_research)
m1tmc_add_test(entity_reference_preparation_tests research/entities/EntityReferencePreparationTests.cpp m1tmc_connection)
m1tmc_add_test(entity_tracker_tests research/entities/EntityTrackerTests.cpp m1tmc_research)
m1tmc_add_test(entity_observation_tests research/entities/EntityObservationTests.cpp m1tmc_research)
m1tmc_add_test(entity_metadata_tests research/entities/EntityMetadataTests.cpp m1tmc_research)
m1tmc_add_test(historical_entity_tests research/entities/HistoricalEntityTests.cpp m1tmc_connection ZLIB::ZLIB)

m1tmc_add_test(world_tracker_tests research/world/WorldTrackerTests.cpp m1tmc_research ZLIB::ZLIB)
target_sources(m1tmc_world_tracker_tests PRIVATE
    research/world/WorldChunkDecodeTests.cpp
    research/world/HistoricalWorldTests.cpp
    research/world/WorldTerrainTests.cpp
    research/world/WorldQueryTests.cpp
    research/world/WorldBlockCatalogTests.cpp
    research/world/WorldTrackerTestSupport.hpp
)

find_package(Python3 3.8 QUIET COMPONENTS Interpreter)

if(Python3_Interpreter_FOUND)
    add_test(NAME agent_endpoint_lifecycle_tests COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/agent/AgentEndpointLifecycleTests.py" $<TARGET_FILE:m1tmc_agent_key_receiver_tests>)
    set_tests_properties(agent_endpoint_lifecycle_tests PROPERTIES LABELS sockets TIMEOUT 30)

    add_test(NAME catalog_consistency_tests COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/ui/CatalogConsistencyTests.py"
        --source "${PROJECT_SOURCE_DIR}"
        --embedded "${PROJECT_BINARY_DIR}/generated/EnglishCatalog.hpp"
    )

    add_test(NAME world_fixture_generation_tests COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/world/generate.py" --check)
    set_tests_properties(world_fixture_generation_tests PROPERTIES TIMEOUT 60)

    add_test(NAME world_fixture_comparison_tests COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/world/GenerationTests.py")

    find_package(Java 17 QUIET COMPONENTS Development)
    if(Java_FOUND AND UNIX)
        add_test(NAME geometry_generation_tests COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/GeometryGenerationTests.py" --java "${Java_JAVA_EXECUTABLE}")
    else()
        add_test(NAME geometry_generation_tests COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/GeometryGenerationTests.py")
    endif()
    set_tests_properties(geometry_generation_tests PROPERTIES TIMEOUT 60)
endif()

m1tmc_add_test(world_observation_tests research/world/WorldObservationTests.cpp m1tmc_connection ZLIB::ZLIB)
set_tests_properties(world_observation_tests PROPERTIES TIMEOUT 90)

m1tmc_add_test(world_activity_tests research/world/WorldActivityTests.cpp m1tmc_connection ZLIB::ZLIB)
m1tmc_add_test(world_pick_tests research/world/WorldPickTests.cpp m1tmc_connection ZLIB::ZLIB)
m1tmc_add_test(world_entity_pick_tests research/world/WorldEntityPickTests.cpp m1tmc_connection ZLIB::ZLIB)
m1tmc_add_test(world_region_pick_tests research/world/WorldRegionPickTests.cpp m1tmc_connection ZLIB::ZLIB)
m1tmc_add_test(world_pov_tests research/world/WorldPovTests.cpp m1tmc_connection ZLIB::ZLIB)
m1tmc_add_test(world_target_tests research/world/WorldTargetTests.cpp m1tmc_connection ZLIB::ZLIB)
m1tmc_add_test(fingerprint_tests research/fingerprints/FingerprintTests.cpp m1tmc_research)
m1tmc_add_test(fingerprint_context_tests research/fingerprints/FingerprintContextTests.cpp m1tmc_workbench)
m1tmc_add_test(fingerprint_signature_tests research/fingerprints/FingerprintSignatureTests.cpp m1tmc_workbench)
m1tmc_add_test(command_fingerprint_tests research/fingerprints/CommandFingerprintTests.cpp m1tmc_workbench)
m1tmc_add_test(fingerprint_archive_tests research/fingerprints/FingerprintArchiveTests.cpp m1tmc_workbench)
m1tmc_add_test(fingerprint_analysis_tests research/fingerprints/FingerprintAnalysisTests.cpp m1tmc_workbench)

m1tmc_add_test(play_packet_capture_serializer_tests capture/PlayPacketCaptureSerializerTests.cpp m1tmc_workbench)
m1tmc_add_test(play_packet_capture_writer_tests capture/PlayPacketCaptureWriterTests.cpp m1tmc_workbench)
m1tmc_add_test(capture_reader_tests capture/CaptureReaderTests.cpp m1tmc_workbench)
m1tmc_add_test(capture_input_tests capture/CaptureInputTests.cpp m1tmc_workbench)
m1tmc_add_test(capture_entity_tests capture/CaptureEntityTests.cpp m1tmc_workbench)
m1tmc_add_test(capture_comparison_tests capture/CaptureComparisonTests.cpp m1tmc_workbench)

m1tmc_add_test(entity_alias_tests control/EntityAliasTests.cpp m1tmc_workbench)
m1tmc_add_test(packet_history_tests control/PacketHistoryTests.cpp m1tmc_workbench)
m1tmc_add_test(packet_draft_tests control/PacketDraftTests.cpp m1tmc_workbench)
m1tmc_add_test(packet_validation_tests control/PacketValidationTests.cpp m1tmc_workbench)
m1tmc_add_test(packet_interception_tests control/PacketInterceptionTests.cpp m1tmc_workbench)
m1tmc_add_test(packet_mutation_tests control/PacketMutationTests.cpp m1tmc_workbench)
m1tmc_add_test(packet_campaign_tests control/PacketCampaignTests.cpp m1tmc_workbench)
m1tmc_add_test(packet_campaign_analysis_tests control/PacketCampaignAnalysisTests.cpp m1tmc_workbench)

m1tmc_add_test(packet_campaign_workspace_tests control/PacketCampaignWorkspaceTests.cpp m1tmc_workbench)
if(TARGET m1tmc_ui)
    foreach(name IN ITEMS
        packet_mutation_tests
        packet_campaign_tests
        packet_campaign_analysis_tests
        packet_campaign_workspace_tests
    )
        target_link_libraries(m1tmc_${name} PRIVATE m1tmc_ui)
        target_compile_definitions(m1tmc_${name} PRIVATE M1TMC_TEST_TUI)
    endforeach()
endif()

m1tmc_add_test(player_latency_tests control/PlayerLatencyTests.cpp m1tmc_workbench)

m1tmc_add_test(program_operation_tests control/ProgramOperationTests.cpp m1tmc_workbench SQLite::SQLite3)
m1tmc_add_test(experiment_tests control/ExperimentTests.cpp m1tmc_workbench)
if(TARGET m1tmc_experiment_tests)
    target_sources(m1tmc_experiment_tests PRIVATE
        control/ExperimentEventTests.cpp
        control/ExperimentNativeValueTests.cpp
        control/ExperimentFlowTests.cpp
        control/ExperimentReplacementTests.cpp
        control/ExperimentCaptureTests.cpp
        control/ExperimentRunnerTests.cpp
        control/ExperimentTestSupport.hpp
    )
endif()

m1tmc_add_test(experiment_dispatch_tests control/ExperimentDispatchTests.cpp m1tmc_workbench)
if(TARGET m1tmc_javascript)
    target_compile_definitions(m1tmc_program_operation_tests PRIVATE M1TMC_HAS_JAVASCRIPT)
    m1tmc_add_test(experiment_javascript_tests control/ExperimentJavaScriptTests.cpp m1tmc_workbench)
    set_tests_properties(experiment_javascript_tests PROPERTIES TIMEOUT 30)
endif()

m1tmc_add_test(experiment_library_tests control/ExperimentLibraryTests.cpp m1tmc_workbench)
m1tmc_add_test(experiment_input_tests control/ExperimentInputTests.cpp m1tmc_workbench)
m1tmc_add_test(experiment_evidence_tests control/ExperimentEvidenceTests.cpp m1tmc_workbench)
m1tmc_add_test(experiment_trace_tests control/ExperimentTraceTests.cpp m1tmc_workbench)
m1tmc_add_test(experiment_snapshot_tests control/ExperimentSnapshotTests.cpp m1tmc_workbench)

m1tmc_add_test(packet_logging_tests app/PacketLoggingTests.cpp m1tmc_connection)
m1tmc_add_test(connection_service_tests app/ConnectionServiceTests.cpp m1tmc_connection)
m1tmc_add_test(connection_tests app/ConnectionTests.cpp m1tmc_app)

m1tmc_add_test(application_tests app/ApplicationTests.cpp m1tmc_connection)
add_test(NAME application_options_tests COMMAND m1tmc_application_tests --options-only)

m1tmc_add_test(script_input_tests control/ScriptInputTests.cpp m1tmc_connection)

m1tmc_add_test(javascript_tests scripting/JavaScriptRuntimeTests.cpp m1tmc_javascript)

if(TARGET m1tmc_javascript)
    m1tmc_add_test(javascript_call_tests scripting/JavaScriptCallTests.cpp m1tmc_javascript)

    m1tmc_add_test(javascript_module_tests scripting/JavaScriptModuleTests.cpp m1tmc_javascript)
    target_compile_definitions(m1tmc_javascript_module_tests PRIVATE M1TMC_JAVASCRIPT_FIXTURE_DIRECTORY="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/javascript/session-monitor")

    m1tmc_add_test(javascript_async_tests scripting/JavaScriptAsyncTests.cpp m1tmc_javascript)
    m1tmc_add_test(javascript_connection_tests scripting/JavaScriptConnectionTests.cpp m1tmc_connection)
    set_tests_properties(
        javascript_tests
        javascript_call_tests
        javascript_module_tests
        javascript_async_tests
        javascript_connection_tests
        PROPERTIES TIMEOUT 30
    )

    add_test(NAME javascript_proxy_tests COMMAND m1tmc_javascript_connection_tests --sockets)
    set_tests_properties(javascript_proxy_tests PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)
endif()

m1tmc_add_test(tui_presentation_tests ui/TuiPresentationTests.cpp m1tmc_ui)

m1tmc_add_test(tui_tests ui/TuiTests.cpp m1tmc_ui)
if(TARGET m1tmc_tui_tests)
    target_sources(m1tmc_tui_tests PRIVATE
        ui/TuiModelTests.cpp
        ui/TerminalLogTests.cpp
        ui/TuiRepeaterTests.cpp
        ui/TuiDocumentTests.cpp
        ui/TuiByteInspectorTests.cpp
        ui/TuiScriptTests.cpp
        ui/TerminalUiTests.cpp
        ui/TuiTests.hpp
        ui/TuiWorkspaceTestSupport.hpp
    )
endif()

m1tmc_add_test(tui_byte_highlight_tests ui/TuiByteHighlightTests.cpp m1tmc_ui)
m1tmc_add_test(tui_text_input_tests ui/TuiTextInputTests.cpp m1tmc_ui)
m1tmc_add_test(tui_advanced_workflow_tests ui/TuiAdvancedWorkflowTests.cpp m1tmc_ui)

m1tmc_add_test(tui_navigation_tests ui/TuiNavigationTests.cpp m1tmc_ui)
if(TARGET m1tmc_tui_navigation_tests)
    target_sources(m1tmc_tui_navigation_tests PRIVATE
        ui/TuiPacketNavigationTests.cpp
        ui/TuiLayoutNavigationTests.cpp
        ui/TuiFileNavigationTests.cpp
        ui/TuiWorkspaceActionTests.cpp
        ui/TuiNavigationTestSupport.hpp
    )
endif()

m1tmc_add_test(tui_interception_tests ui/TuiInterceptionTests.cpp m1tmc_ui)
m1tmc_add_test(capture_browser_tests ui/CaptureBrowserTests.cpp m1tmc_ui)
m1tmc_add_test(capture_opening_tests ui/CaptureOpeningTests.cpp m1tmc_ui)
m1tmc_add_test(entity_browser_tests ui/TuiEntitiesTests.cpp m1tmc_ui)
m1tmc_add_test(entity_packet_tests ui/TuiEntityPacketTests.cpp m1tmc_ui)
m1tmc_add_test(fingerprint_browser_tests ui/TuiFingerprintTests.cpp m1tmc_ui)

foreach(name IN ITEMS
    play_packet_event_tests
    agent_key_receiver_tests
    agent_session_tests
    application_tests
    proxy_stream_tests
    packet_campaign_tests
    packet_campaign_analysis_tests
)
    if(TEST ${name})
        set_tests_properties(${name} PROPERTIES TIMEOUT 15)
    endif()
endforeach()

set_tests_properties(connection_service_tests PROPERTIES TIMEOUT 15)
set_tests_properties(proxy_lifecycle_tests PROPERTIES TIMEOUT 30)

foreach(name IN ITEMS
    connection_service_tests
    agent_key_receiver_tests
    agent_session_tests
    draft_sending_tests
    interception_command_tests
    application_tests
    proxy_stream_tests
    proxy_lifecycle_tests
    concurrent_session_tests
    version_session_tests
    javascript_proxy_tests
)
    if(TEST ${name})
        set_tests_properties(${name} PROPERTIES LABELS sockets)
    endif()
endforeach()

get_property(registered_tests DIRECTORY PROPERTY TESTS)
set_tests_properties(${registered_tests} PROPERTIES WORKING_DIRECTORY "${PROJECT_BINARY_DIR}")
