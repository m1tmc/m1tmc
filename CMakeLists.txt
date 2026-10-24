cmake_minimum_required(VERSION 3.20)
project(m1tmc LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_path(BOOST_INCLUDE_DIRECTORY boost/asio.hpp REQUIRED)
find_package(Threads REQUIRED)
find_package(nlohmann_json REQUIRED)
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
find_package(ZLIB REQUIRED)

option(M1TMC_BUILD_TUI "Build the Community CLI and terminal interface" ON)
option(M1TMC_BUILD_JAVASCRIPT "Build the experimental embedded JavaScript runtime" ON)

if(M1TMC_BUILD_TUI)
    find_package(ftxui 7.0.3 EXACT CONFIG QUIET)
    if(NOT ftxui_FOUND)
        include(FetchContent)
        if(POLICY CMP0135)
            cmake_policy(SET CMP0135 NEW)
        endif()
        set(FTXUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(FTXUI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        set(FTXUI_BUILD_DOCS OFF CACHE BOOL "" FORCE)
        set(FTXUI_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
        FetchContent_Declare(ftxui
            URL https://github.com/ArthurSonzogni/FTXUI/archive/refs/tags/v7.0.3.tar.gz
            URL_HASH SHA256=e7c62ffe19009759821b4f0f8df7f2a6fb83784c3a9f1477d81f56d3ee723c88
        )
        FetchContent_MakeAvailable(ftxui)
    endif()
endif()

option(M1TMC_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
include(CTest)
option(M1TMC_BUILD_TESTS "Build Community test suites" ${BUILD_TESTING})

add_library(m1tmc_build_options INTERFACE)
target_compile_definitions(m1tmc_build_options INTERFACE BOOST_ASIO_NO_DEPRECATED)
if(MSVC)
    target_compile_options(m1tmc_build_options INTERFACE /W4 /permissive-)
else()
    target_compile_options(m1tmc_build_options INTERFACE -Wall -Wextra -Wpedantic)
endif()

if(M1TMC_ENABLE_SANITIZERS)
    if(MSVC OR NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        message(FATAL_ERROR "M1TMC_ENABLE_SANITIZERS requires GCC or Clang.")
    endif()
    target_compile_options(m1tmc_build_options INTERFACE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(m1tmc_build_options INTERFACE -fsanitize=address,undefined)
endif()

set(M1TMC_VERSION_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/src/protocol/versions")
file(GLOB M1TMC_PLAY_SCHEMAS CONFIGURE_DEPENDS "${M1TMC_VERSION_DIRECTORY}/v*/PlayPacketSchema.json")
foreach(M1TMC_SCHEMA_PATH IN LISTS M1TMC_PLAY_SCHEMAS)
    string(REGEX MATCH "/v([0-9]+)/PlayPacketSchema.json$" M1TMC_SCHEMA_MATCH "${M1TMC_SCHEMA_PATH}")
    file(READ "${M1TMC_SCHEMA_PATH}" M1TMC_SCHEMA_${CMAKE_MATCH_1})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${M1TMC_SCHEMA_PATH}")
endforeach()
configure_file("${M1TMC_VERSION_DIRECTORY}/ProtocolCatalog.hpp.in" "generated/ProtocolCatalogData.hpp" @ONLY)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/src/protocol/EntityTypes.json" M1TMC_ENTITY_TYPES)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/protocol/EntityTypes.json")
configure_file("src/protocol/EntityTypeData.hpp.in" "generated/EntityTypeData.hpp" @ONLY)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/src/protocol/BlockStates.json.gz" M1TMC_BLOCK_STATES HEX)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/protocol/BlockStates.json.gz")
string(REGEX REPLACE "(..)" "0x\\1," M1TMC_BLOCK_STATES "${M1TMC_BLOCK_STATES}")
configure_file("src/protocol/BlockStateData.hpp.in" "generated/BlockStateData.hpp" @ONLY)

add_library(m1tmc_core STATIC
    src/codec/Hex.cpp
    src/codec/MinecraftCompression.cpp
    src/codec/MinecraftFrameDecoder.cpp
    src/codec/MinecraftFrameEncoder.cpp
    src/codec/PacketReader.cpp
    src/codec/VarInt.cpp
    src/crypto/Crypto.cpp
    src/protocol/BlockState.cpp
    src/protocol/ChunkPacketDecoder.cpp
    src/protocol/CustomPayloadSchemas.cpp
    src/protocol/EntityType.cpp
    src/protocol/HandshakePacketDecoder.cpp
    src/protocol/HandshakePacketEncoder.cpp
    src/protocol/MinecraftPacketDecoder.cpp
    src/protocol/MinecraftPacketEncoder.cpp
    src/protocol/PacketCatalog.cpp
    src/protocol/PacketDocumentEditor.cpp
    src/protocol/PacketFieldEditor.cpp
    src/protocol/PacketFieldMap.cpp
    src/protocol/PacketJsonEditor.cpp
    src/protocol/PacketValidation.cpp
    src/protocol/ProtocolCoverage.cpp
    src/protocol/ProtocolVersion.cpp
    src/protocol/StructuredPacketDecoder.cpp
    src/protocol/configuration/ConfigurationPacketDecoder.cpp
    src/protocol/login/LoginPacketDecoder.cpp
    src/protocol/play/PlayPacketName.cpp
    src/protocol/status/StatusPacketDecoder.cpp
)
target_include_directories(m1tmc_core
    PUBLIC src "${BOOST_INCLUDE_DIRECTORY}"
    PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated"
)
target_link_libraries(m1tmc_core
    PUBLIC m1tmc_build_options nlohmann_json::nlohmann_json
    PRIVATE OpenSSL::Crypto ZLIB::ZLIB Threads::Threads
)

add_library(m1tmc_agent STATIC
    src/agent/AgentKey.cpp
    src/agent/AgentKeyReceiver.cpp
    src/agent/AgentKeyStore.cpp
)
target_link_libraries(m1tmc_agent PUBLIC m1tmc_core Threads::Threads)

add_library(m1tmc_events STATIC
    src/events/PlayPacketEventDispatcher.cpp
    src/events/PlayPacketEventSource.cpp
)
target_link_libraries(m1tmc_events PUBLIC m1tmc_core Threads::Threads)

if(M1TMC_BUILD_JAVASCRIPT)
    enable_language(C)
    include(cmake/JavaScript.cmake)
endif()

add_library(m1tmc_research STATIC
    src/research/CommandEvidence.cpp
    src/research/EntityObservations.cpp
    src/research/EntityViewpoint.cpp
    src/research/ObservedViewpoint.cpp
    src/research/EntityTracker.cpp
    src/research/WorldChunks.cpp
    src/research/WorldTracker.cpp
    src/research/WorldGeometry.cpp
    src/research/WorldTarget.cpp
    src/research/WorldActivity.cpp
    src/research/FingerprintAnalysis.cpp
    src/research/FingerprintArchive.cpp
    src/research/FingerprintCollector.cpp
    src/research/FingerprintComparison.cpp
    src/research/FingerprintContext.cpp
    src/research/FingerprintSignatures.cpp
)
target_link_libraries(m1tmc_research PUBLIC m1tmc_events)

add_library(m1tmc_workbench STATIC
    src/capture/CaptureEntities.cpp
    src/control/DraftWorkspace.cpp
    src/control/EntityAliases.cpp
    src/control/ExperimentFlow.cpp
    src/control/ExperimentRunner.cpp
    src/control/ExperimentScript.cpp
    src/control/ExperimentValue.cpp
    src/control/FingerprintFiles.cpp
    src/control/FingerprintInspection.cpp
    src/control/InterceptionWorkspace.cpp
    src/control/MutationWorkspace.cpp
    src/control/PacketCampaign.cpp
    src/control/PacketCampaignAnalysis.cpp
    src/control/PacketCampaignWorkspace.cpp
    src/control/PacketDraftStore.cpp
    src/control/PacketHex.cpp
    src/control/PacketHistory.cpp
    src/control/PacketInjection.cpp
    src/control/PacketInspection.cpp
    src/control/PacketInterception.cpp
    src/control/PacketMutation.cpp
    src/control/PacketMutationArchive.cpp
    src/control/PacketMutationInspection.cpp
    src/control/PacketReplacement.cpp
    src/capture/CaptureAnalysis.cpp
    src/capture/CaptureComparison.cpp
    src/capture/CaptureIndex.cpp
    src/capture/CaptureInspection.cpp
    src/capture/CaptureReader.cpp
    src/capture/PlayPacketCaptureOptions.cpp
    src/capture/PlayPacketCaptureSerializer.cpp
    src/capture/PlayPacketCaptureWriter.cpp
)
target_link_libraries(m1tmc_workbench PUBLIC m1tmc_research)
if(TARGET m1tmc_javascript)
    target_link_libraries(m1tmc_workbench PUBLIC m1tmc_javascript)
    target_compile_definitions(m1tmc_workbench PRIVATE M1TMC_HAS_JAVASCRIPT)
endif()

add_library(m1tmc_transport STATIC
    src/transport/ProxyServer.cpp
    src/transport/ProxySession.cpp
    src/transport/ProxySessionDrafts.cpp
    src/transport/ProxySessionInterception.cpp
    src/transport/ProxySessionLogin.cpp
    src/transport/ProxySessionProtocol.cpp
    src/transport/ProxySessionRelay.cpp
)
target_link_libraries(m1tmc_transport PUBLIC m1tmc_agent m1tmc_workbench)

add_library(m1tmc_connection STATIC
    src/app/ConnectionService.cpp
    src/app/ConnectionObservations.cpp
    src/app/ConnectionJavaScript.cpp
    src/app/PacketLogging.cpp
    src/app/ProxyOptions.cpp
    src/app/ProxySettings.cpp
)
target_link_libraries(m1tmc_connection PUBLIC m1tmc_transport)
if(TARGET m1tmc_javascript)
    target_link_libraries(m1tmc_connection PUBLIC m1tmc_javascript)
    target_compile_definitions(m1tmc_connection PRIVATE M1TMC_HAS_JAVASCRIPT)
endif()

if(M1TMC_BUILD_TUI)
    add_library(m1tmc_ui STATIC
        src/ui/CaptureBrowser.cpp
        src/ui/TuiCaptureFiles.cpp
        src/ui/TerminalLog.cpp
        src/ui/TerminalUi.cpp
        src/ui/TuiConnection.cpp
        src/ui/TuiLayout.cpp
        src/ui/TuiByteInspector.cpp
        src/ui/TuiCampaigns.cpp
        src/ui/TuiDocumentEditor.cpp
        src/ui/TuiEntities.cpp
        src/ui/TuiFingerprint.cpp
        src/ui/TuiHelp.cpp
        src/ui/TuiInterception.cpp
        src/ui/TuiModel.cpp
        src/ui/TuiMutations.cpp
        src/ui/TuiPacketStyle.cpp
        src/ui/TuiPreferences.cpp
        src/ui/TuiPacketCatalog.cpp
        src/ui/TuiRepeater.cpp
        src/ui/TuiScripts.cpp
        src/ui/TuiTextInput.cpp
        src/ui/TuiWorkspace.cpp
    )
    target_link_libraries(m1tmc_ui PUBLIC m1tmc_workbench ftxui::component)

    add_library(m1tmc_app STATIC
        src/app/ProxyApplication.cpp
        src/app/ProxyApplicationConnection.cpp
    )
    target_link_libraries(m1tmc_app PUBLIC m1tmc_connection m1tmc_ui)

    add_executable(m1tmc src/main.cpp)
    target_link_libraries(m1tmc PRIVATE m1tmc_app)
endif()

if(BUILD_TESTING AND M1TMC_BUILD_TESTS)
    function(m1tmc_add_test name source library)
        if(NOT TARGET ${library})
            return()
        endif()
        add_executable(m1tmc_${name} ${source} tests/TestSupport.hpp)
        target_link_libraries(m1tmc_${name} PRIVATE ${library})
        add_test(NAME ${name} COMMAND m1tmc_${name})
    endfunction()

    m1tmc_add_test(tui_presentation_tests tests/TuiPresentationTests.cpp m1tmc_ui)
    m1tmc_add_test(packet_catalog_tests tests/PacketCatalogTests.cpp m1tmc_core)
    m1tmc_add_test(packet_mutation_tests tests/PacketMutationTests.cpp m1tmc_workbench)
    m1tmc_add_test(packet_campaign_tests tests/PacketCampaignTests.cpp m1tmc_workbench)
    m1tmc_add_test(packet_campaign_analysis_tests tests/PacketCampaignAnalysisTests.cpp m1tmc_workbench)
    m1tmc_add_test(packet_campaign_workspace_tests tests/PacketCampaignWorkspaceTests.cpp m1tmc_workbench)
    if(TARGET m1tmc_ui)
        foreach(name IN ITEMS packet_mutation_tests packet_campaign_tests packet_campaign_analysis_tests packet_campaign_workspace_tests)
            target_link_libraries(m1tmc_${name} PRIVATE m1tmc_ui)
            target_compile_definitions(m1tmc_${name} PRIVATE M1TMC_TEST_TUI)
        endforeach()
    endif()
    m1tmc_add_test(fingerprint_context_tests tests/FingerprintContextTests.cpp m1tmc_workbench)
    m1tmc_add_test(fingerprint_signature_tests tests/FingerprintSignatureTests.cpp m1tmc_workbench)
    m1tmc_add_test(command_fingerprint_tests tests/CommandFingerprintTests.cpp m1tmc_workbench)
    m1tmc_add_test(fingerprint_archive_tests tests/FingerprintArchiveTests.cpp m1tmc_workbench)
    m1tmc_add_test(fingerprint_tests tests/FingerprintTests.cpp m1tmc_research)
    m1tmc_add_test(fingerprint_analysis_tests tests/FingerprintAnalysisTests.cpp m1tmc_workbench)
    m1tmc_add_test(world_tracker_tests tests/WorldTrackerTests.cpp m1tmc_research)
    target_link_libraries(m1tmc_world_tracker_tests PRIVATE ZLIB::ZLIB)
    m1tmc_add_test(world_activity_tests tests/WorldActivityTests.cpp m1tmc_connection)
    target_link_libraries(m1tmc_world_activity_tests PRIVATE ZLIB::ZLIB)
    m1tmc_add_test(world_pick_tests tests/WorldPickTests.cpp m1tmc_connection)
    target_link_libraries(m1tmc_world_pick_tests PRIVATE ZLIB::ZLIB)
    m1tmc_add_test(world_region_pick_tests tests/WorldRegionPickTests.cpp m1tmc_connection)
    target_link_libraries(m1tmc_world_region_pick_tests PRIVATE ZLIB::ZLIB)
    m1tmc_add_test(world_pov_tests tests/WorldPovTests.cpp m1tmc_connection)
    target_link_libraries(m1tmc_world_pov_tests PRIVATE ZLIB::ZLIB)
    m1tmc_add_test(world_target_tests tests/WorldTargetTests.cpp m1tmc_connection)
    target_link_libraries(m1tmc_world_target_tests PRIVATE ZLIB::ZLIB)
    m1tmc_add_test(entity_tracker_tests tests/EntityTrackerTests.cpp m1tmc_research)
    m1tmc_add_test(entity_alias_tests tests/EntityAliasTests.cpp m1tmc_workbench)
    m1tmc_add_test(entity_observation_tests tests/EntityObservationTests.cpp m1tmc_research)
    m1tmc_add_test(codec_tests tests/CodecTests.cpp m1tmc_core)
    m1tmc_add_test(handshake_tests tests/HandshakePacketDecoderTests.cpp m1tmc_core)
    m1tmc_add_test(status_tests tests/StatusPacketDecoderTests.cpp m1tmc_core)
    m1tmc_add_test(login_tests tests/LoginPacketDecoderTests.cpp m1tmc_core)
    m1tmc_add_test(crypto_tests tests/CryptoTests.cpp m1tmc_core)
    m1tmc_add_test(proxy_policy_tests tests/ProxyPolicyTests.cpp m1tmc_transport)
    m1tmc_add_test(compression_tests tests/MinecraftCompressionTests.cpp m1tmc_core)
    m1tmc_add_test(configuration_tests tests/ConfigurationPacketDecoderTests.cpp m1tmc_core)
    m1tmc_add_test(packet_tests tests/MinecraftPacketDecoderTests.cpp m1tmc_core)
    m1tmc_add_test(packet_logging_tests tests/PacketLoggingTests.cpp m1tmc_connection)
    m1tmc_add_test(connection_service_tests tests/ConnectionServiceTests.cpp m1tmc_connection)
    m1tmc_add_test(connection_tests tests/ConnectionTests.cpp m1tmc_app)
    m1tmc_add_test(play_packet_event_tests tests/PlayPacketEventTests.cpp m1tmc_transport)
    m1tmc_add_test(play_packet_capture_serializer_tests tests/PlayPacketCaptureSerializerTests.cpp m1tmc_workbench)
    m1tmc_add_test(play_packet_capture_writer_tests tests/PlayPacketCaptureWriterTests.cpp m1tmc_workbench)
    m1tmc_add_test(agent_key_receiver_tests tests/AgentKeyReceiverTests.cpp m1tmc_agent)
    m1tmc_add_test(agent_protocol_tests tests/AgentProtocolTests.cpp m1tmc_agent)
    m1tmc_add_test(agent_key_store_tests tests/AgentKeyStoreTests.cpp m1tmc_agent)
    m1tmc_add_test(agent_session_tests tests/AgentSessionTests.cpp m1tmc_agent)
    m1tmc_add_test(draft_sending_tests tests/DraftSendingTests.cpp m1tmc_transport)
    m1tmc_add_test(interception_command_tests tests/InterceptionCommandTests.cpp m1tmc_transport)
    m1tmc_add_test(experiment_snapshot_tests tests/ExperimentSnapshotTests.cpp m1tmc_workbench)
    m1tmc_add_test(packet_injection_tests tests/PacketInjectionTests.cpp m1tmc_transport)
    m1tmc_add_test(packet_history_tests tests/PacketHistoryTests.cpp m1tmc_workbench)
    m1tmc_add_test(packet_draft_tests tests/PacketDraftTests.cpp m1tmc_workbench)
    m1tmc_add_test(tui_tests tests/TuiTests.cpp m1tmc_ui)
    m1tmc_add_test(tui_byte_highlight_tests tests/TuiByteHighlightTests.cpp m1tmc_ui)
    m1tmc_add_test(capture_opening_tests tests/CaptureOpeningTests.cpp m1tmc_ui)
    m1tmc_add_test(tui_text_input_tests tests/TuiTextInputTests.cpp m1tmc_ui)
    m1tmc_add_test(tui_navigation_tests tests/TuiNavigationTests.cpp m1tmc_ui)
    m1tmc_add_test(packet_structure_tests tests/StructuredPacketTests.cpp m1tmc_core)
    m1tmc_add_test(packet_field_tests tests/PacketFieldEditorTests.cpp m1tmc_core)
    m1tmc_add_test(javascript_tests tests/JavaScriptRuntimeTests.cpp m1tmc_javascript)
    if(TARGET m1tmc_javascript)
        m1tmc_add_test(javascript_call_tests tests/JavaScriptCallTests.cpp m1tmc_javascript)
        set_tests_properties(javascript_call_tests PROPERTIES TIMEOUT 30)
        m1tmc_add_test(javascript_module_tests tests/JavaScriptModuleTests.cpp m1tmc_javascript)
        target_compile_definitions(m1tmc_javascript_module_tests PRIVATE M1TMC_JAVASCRIPT_EXAMPLE_DIRECTORY="${CMAKE_CURRENT_SOURCE_DIR}/examples/javascript/session-monitor")
        set_tests_properties(javascript_module_tests PROPERTIES TIMEOUT 30)
        m1tmc_add_test(javascript_async_tests tests/JavaScriptAsyncTests.cpp m1tmc_javascript)
        set_tests_properties(javascript_async_tests PROPERTIES TIMEOUT 30)
        m1tmc_add_test(javascript_connection_tests tests/JavaScriptConnectionTests.cpp m1tmc_connection)
        set_tests_properties(javascript_connection_tests PROPERTIES TIMEOUT 30)
        add_test(NAME javascript_proxy_tests COMMAND m1tmc_javascript_connection_tests --sockets)
        set_tests_properties(javascript_proxy_tests PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)
    endif()
    if(TARGET m1tmc_javascript_tests)
        set_tests_properties(javascript_tests PROPERTIES TIMEOUT 30)
    endif()
    m1tmc_add_test(packet_field_map_tests tests/PacketFieldMapTests.cpp m1tmc_core)
    m1tmc_add_test(packet_interception_tests tests/PacketInterceptionTests.cpp m1tmc_workbench)
    m1tmc_add_test(tui_interception_tests tests/TuiInterceptionTests.cpp m1tmc_ui)
    m1tmc_add_test(capture_reader_tests tests/CaptureReaderTests.cpp m1tmc_workbench)
    m1tmc_add_test(capture_entity_tests tests/CaptureEntityTests.cpp m1tmc_workbench)
    m1tmc_add_test(capture_browser_tests tests/CaptureBrowserTests.cpp m1tmc_ui)
    m1tmc_add_test(entity_browser_tests tests/TuiEntitiesTests.cpp m1tmc_ui)
    m1tmc_add_test(entity_packet_tests tests/TuiEntityPacketTests.cpp m1tmc_ui)
    m1tmc_add_test(fingerprint_browser_tests tests/TuiFingerprintTests.cpp m1tmc_ui)
    m1tmc_add_test(capture_comparison_tests tests/CaptureComparisonTests.cpp m1tmc_workbench)
    m1tmc_add_test(protocol_coverage_tests tests/ProtocolCoverageTests.cpp m1tmc_core)
    m1tmc_add_test(packet_validation_tests tests/PacketValidationTests.cpp m1tmc_workbench)
    m1tmc_add_test(protocol_version_tests tests/ProtocolVersionTests.cpp m1tmc_transport)
    m1tmc_add_test(nbt_inspection_tests tests/NbtInspectionTests.cpp m1tmc_core)
    m1tmc_add_test(packet_document_tests tests/PacketDocumentTests.cpp m1tmc_core)
    m1tmc_add_test(nbt_field_tests tests/NbtFieldEditorTests.cpp m1tmc_core)
    m1tmc_add_test(custom_payload_tests tests/CustomPayloadTests.cpp m1tmc_core)
    m1tmc_add_test(experiment_tests tests/ExperimentTests.cpp m1tmc_workbench)
    m1tmc_add_test(experiment_evidence_tests tests/ExperimentEvidenceTests.cpp m1tmc_workbench)
    m1tmc_add_test(application_tests tests/ApplicationTests.cpp m1tmc_connection)
    m1tmc_add_test(proxy_stream_tests tests/ProxyStreamTests.cpp m1tmc_transport)
    m1tmc_add_test(proxy_lifecycle_tests tests/ProxyLifecycleTests.cpp m1tmc_transport)
    m1tmc_add_test(concurrent_session_tests tests/ConcurrentSessionTests.cpp m1tmc_transport)
    m1tmc_add_test(version_session_tests tests/VersionSessionTests.cpp m1tmc_transport)

    foreach(name play_packet_event_tests agent_key_receiver_tests agent_session_tests application_tests proxy_stream_tests packet_campaign_tests packet_campaign_analysis_tests)
        if(TEST ${name})
            set_tests_properties(${name} PROPERTIES TIMEOUT 15)
        endif()
    endforeach()
    set_tests_properties(connection_service_tests PROPERTIES TIMEOUT 15)
    set_tests_properties(proxy_lifecycle_tests PROPERTIES TIMEOUT 30)
endif()
