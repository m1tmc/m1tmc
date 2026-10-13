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

option(M1TMC_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
include(CTest)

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

function(m1tmc_embed_play_schema protocol)
    set(M1TMC_VERSION_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/src/protocol/versions/v${protocol}")
    set(M1TMC_SCHEMA_PATH "${M1TMC_VERSION_DIRECTORY}/PlayPacketSchema.json")
    file(READ "${M1TMC_SCHEMA_PATH}" M1TMC_PLAY_PACKET_SCHEMA)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${M1TMC_SCHEMA_PATH}")
    configure_file("${M1TMC_VERSION_DIRECTORY}/PlayPacketSchemaData.hpp.in" "generated/v${protocol}/PlayPacketSchemaData.hpp" @ONLY)
endfunction()

m1tmc_embed_play_schema(772)

add_library(m1tmc_core STATIC
    src/agent/AgentKey.cpp
    src/agent/AgentKeyReceiver.cpp
    src/agent/AgentKeyStore.cpp

    src/capture/CaptureAnalysis.cpp
    src/capture/CaptureComparison.cpp
    src/capture/CaptureIndex.cpp
    src/capture/CaptureInspection.cpp
    src/capture/CaptureReader.cpp
    src/capture/PlayPacketCaptureOptions.cpp
    src/capture/PlayPacketCaptureSerializer.cpp
    src/capture/PlayPacketCaptureWriter.cpp

    src/codec/MinecraftCompression.cpp
    src/codec/MinecraftFrameDecoder.cpp
    src/codec/MinecraftFrameEncoder.cpp
    src/codec/PacketReader.cpp
    src/codec/VarInt.cpp

    src/control/DraftWorkspace.cpp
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

    src/crypto/AesCfb8Cipher.cpp

    src/events/PlayPacketEventDispatcher.cpp
    src/events/PlayPacketEventSource.cpp

    src/interception/StatusPacketInterceptor.cpp

    src/protocol/CustomPayloadSchemas.cpp
    src/protocol/HandshakePacketDecoder.cpp
    src/protocol/HandshakePacketEncoder.cpp
    src/protocol/MinecraftPacketDecoder.cpp
    src/protocol/MinecraftPacketEncoder.cpp
    src/protocol/PacketDocumentEditor.cpp
    src/protocol/PacketFieldEditor.cpp
    src/protocol/PacketFieldMap.cpp
    src/protocol/PacketJsonEditor.cpp
    src/protocol/ProtocolCoverage.cpp
    src/protocol/ProtocolVersion.cpp
    src/protocol/StructuredPacketDecoder.cpp
    src/protocol/configuration/ConfigurationPacketDecoder.cpp
    src/protocol/login/LoginPacketDecoder.cpp
    src/protocol/play/PlayPacketConsoleLogger.cpp
    src/protocol/play/PlayPacketDecoder.cpp
    src/protocol/play/PlayPacketEncoder.cpp
    src/protocol/play/PlayPacketLogging.cpp
    src/protocol/play/PlayPacketName.cpp
    src/protocol/play/PlayPacketObserver.cpp
    src/protocol/play/PlayPacketTransformApplier.cpp
    src/protocol/play/PlayPacketTransformPipeline.cpp
    src/protocol/play/PlayPacketTransformer.cpp
    src/protocol/status/StatusPacketDecoder.cpp
    src/protocol/status/StatusPacketEncoder.cpp
    src/protocol/status/StatusResponseModifier.cpp
    src/protocol/versions/v772/PlayPacketCodecs.cpp

    src/research/CommandEvidence.cpp
    src/research/EntityTracker.cpp
    src/research/FingerprintAnalysis.cpp
    src/research/FingerprintArchive.cpp
    src/research/FingerprintCollector.cpp
    src/research/FingerprintComparison.cpp
    src/research/FingerprintContext.cpp
    src/research/FingerprintSignatures.cpp
)
target_include_directories(m1tmc_core
    PUBLIC src "${BOOST_INCLUDE_DIRECTORY}"
    PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated"
)
target_link_libraries(m1tmc_core
    PUBLIC m1tmc_build_options Threads::Threads nlohmann_json::nlohmann_json
    PRIVATE OpenSSL::Crypto ZLIB::ZLIB
)

add_library(m1tmc_transport STATIC
    src/transport/ProxyServer.cpp
    src/transport/ProxySession.cpp
    src/transport/ProxySessionRelay.cpp
    src/transport/ProxySessionProtocol.cpp
    src/transport/ProxySessionLogin.cpp
    src/transport/ProxySessionInterception.cpp
    src/transport/ProxySessionDrafts.cpp
)
target_link_libraries(m1tmc_transport PUBLIC m1tmc_core)

add_library(m1tmc_ui STATIC
    src/ui/CaptureBrowser.cpp
    src/ui/TerminalLog.cpp
    src/ui/TerminalUi.cpp
    src/ui/TuiByteInspector.cpp
    src/ui/TuiCampaigns.cpp
    src/ui/TuiDocumentEditor.cpp
    src/ui/TuiEntities.cpp
    src/ui/TuiFingerprint.cpp
    src/ui/TuiHelp.cpp
    src/ui/TuiInterception.cpp
    src/ui/TuiModel.cpp
    src/ui/TuiMutations.cpp
    src/ui/TuiRepeater.cpp
    src/ui/TuiScripts.cpp
    src/ui/TuiWorkspace.cpp
)
target_link_libraries(m1tmc_ui PUBLIC m1tmc_core)

add_library(m1tmc_app STATIC
    src/app/ProxyApplication.cpp
    src/app/ProxyOptions.cpp
)
target_link_libraries(m1tmc_app PUBLIC m1tmc_transport m1tmc_ui)

add_executable(m1tmc src/main.cpp)
target_link_libraries(m1tmc PRIVATE m1tmc_app)

if(BUILD_TESTING)
    function(m1tmc_add_test name source library)
        add_executable(m1tmc_${name} ${source} tests/TestSupport.hpp)
        target_link_libraries(m1tmc_${name} PRIVATE ${library})
        add_test(NAME ${name} COMMAND m1tmc_${name})
    endfunction()

    m1tmc_add_test(packet_mutation_tests tests/PacketMutationTests.cpp m1tmc_ui)
    m1tmc_add_test(packet_campaign_tests tests/PacketCampaignTests.cpp m1tmc_ui)
    m1tmc_add_test(packet_campaign_analysis_tests tests/PacketCampaignAnalysisTests.cpp m1tmc_ui)
    m1tmc_add_test(packet_campaign_workspace_tests tests/PacketCampaignWorkspaceTests.cpp m1tmc_ui)
    m1tmc_add_test(fingerprint_context_tests tests/FingerprintContextTests.cpp m1tmc_core)
    m1tmc_add_test(fingerprint_signature_tests tests/FingerprintSignatureTests.cpp m1tmc_core)
    m1tmc_add_test(command_fingerprint_tests tests/CommandFingerprintTests.cpp m1tmc_core)
    m1tmc_add_test(fingerprint_archive_tests tests/FingerprintArchiveTests.cpp m1tmc_core)
    m1tmc_add_test(fingerprint_tests tests/FingerprintTests.cpp m1tmc_core)
    m1tmc_add_test(fingerprint_analysis_tests tests/FingerprintAnalysisTests.cpp m1tmc_core)
    m1tmc_add_test(entity_tracker_tests tests/EntityTrackerTests.cpp m1tmc_core)
    m1tmc_add_test(codec_tests tests/CodecTests.cpp m1tmc_core)
    m1tmc_add_test(handshake_tests tests/HandshakePacketDecoderTests.cpp m1tmc_core)
    m1tmc_add_test(status_tests tests/StatusPacketDecoderTests.cpp m1tmc_core)
    m1tmc_add_test(status_modifier_tests tests/StatusResponseModifierTests.cpp m1tmc_core)
    m1tmc_add_test(status_interceptor_tests tests/StatusPacketInterceptorTests.cpp m1tmc_core)
    m1tmc_add_test(login_tests tests/LoginPacketDecoderTests.cpp m1tmc_core)
    m1tmc_add_test(crypto_tests tests/CryptoTests.cpp m1tmc_core)
    m1tmc_add_test(proxy_policy_tests tests/ProxyPolicyTests.cpp m1tmc_core)
    m1tmc_add_test(compression_tests tests/MinecraftCompressionTests.cpp m1tmc_core)
    m1tmc_add_test(configuration_tests tests/ConfigurationPacketDecoderTests.cpp m1tmc_core)
    m1tmc_add_test(packet_tests tests/MinecraftPacketDecoderTests.cpp m1tmc_core)
    m1tmc_add_test(play_tests tests/PlayPacketDecoderTests.cpp m1tmc_core)
    m1tmc_add_test(play_packet_codec_tests tests/PlayPacketCodecTests.cpp m1tmc_core)
    m1tmc_add_test(play_packet_transform_pipeline_tests tests/PlayPacketTransformPipelineTests.cpp m1tmc_core)
    m1tmc_add_test(play_packet_transform_applier_tests tests/PlayPacketTransformApplierTests.cpp m1tmc_core)
    m1tmc_add_test(play_packet_name_tests tests/PlayPacketNameTests.cpp m1tmc_core)
    m1tmc_add_test(play_packet_logging_tests tests/PlayPacketLoggingTests.cpp m1tmc_core)
    m1tmc_add_test(play_packet_observer_tests tests/PlayPacketObserverTests.cpp m1tmc_core)
    m1tmc_add_test(play_packet_event_tests tests/PlayPacketEventTests.cpp m1tmc_core)
    m1tmc_add_test(play_packet_capture_serializer_tests tests/PlayPacketCaptureSerializerTests.cpp m1tmc_core)
    m1tmc_add_test(play_packet_capture_writer_tests tests/PlayPacketCaptureWriterTests.cpp m1tmc_core)
    m1tmc_add_test(agent_key_receiver_tests tests/AgentKeyReceiverTests.cpp m1tmc_core)
    m1tmc_add_test(agent_key_store_tests tests/AgentKeyStoreTests.cpp m1tmc_core)
    m1tmc_add_test(agent_session_tests tests/AgentSessionTests.cpp m1tmc_core)
    m1tmc_add_test(packet_injection_tests tests/PacketInjectionTests.cpp m1tmc_core)
    m1tmc_add_test(packet_history_tests tests/PacketHistoryTests.cpp m1tmc_core)
    m1tmc_add_test(packet_draft_tests tests/PacketDraftTests.cpp m1tmc_core)
    m1tmc_add_test(tui_tests tests/TuiTests.cpp m1tmc_ui)
    m1tmc_add_test(tui_navigation_tests tests/TuiNavigationTests.cpp m1tmc_ui)
    m1tmc_add_test(packet_structure_tests tests/StructuredPacketTests.cpp m1tmc_core)
    m1tmc_add_test(packet_field_tests tests/PacketFieldEditorTests.cpp m1tmc_core)
    m1tmc_add_test(packet_field_map_tests tests/PacketFieldMapTests.cpp m1tmc_core)
    m1tmc_add_test(packet_interception_tests tests/PacketInterceptionTests.cpp m1tmc_core)
    m1tmc_add_test(tui_interception_tests tests/TuiInterceptionTests.cpp m1tmc_ui)
    m1tmc_add_test(capture_reader_tests tests/CaptureReaderTests.cpp m1tmc_core)
    m1tmc_add_test(capture_browser_tests tests/CaptureBrowserTests.cpp m1tmc_ui)
    m1tmc_add_test(entity_browser_tests tests/TuiEntitiesTests.cpp m1tmc_ui)
    m1tmc_add_test(entity_packet_tests tests/TuiEntityPacketTests.cpp m1tmc_ui)
    m1tmc_add_test(fingerprint_browser_tests tests/TuiFingerprintTests.cpp m1tmc_ui)
    m1tmc_add_test(capture_comparison_tests tests/CaptureComparisonTests.cpp m1tmc_core)
    m1tmc_add_test(protocol_coverage_tests tests/ProtocolCoverageTests.cpp m1tmc_core)
    m1tmc_add_test(protocol_version_tests tests/ProtocolVersionTests.cpp m1tmc_core)
    m1tmc_add_test(nbt_inspection_tests tests/NbtInspectionTests.cpp m1tmc_core)
    m1tmc_add_test(packet_document_tests tests/PacketDocumentTests.cpp m1tmc_core)
    m1tmc_add_test(nbt_field_tests tests/NbtFieldEditorTests.cpp m1tmc_core)
    m1tmc_add_test(custom_payload_tests tests/CustomPayloadTests.cpp m1tmc_core)
    m1tmc_add_test(experiment_tests tests/ExperimentTests.cpp m1tmc_core)
    m1tmc_add_test(application_tests tests/ApplicationTests.cpp m1tmc_app)
    m1tmc_add_test(proxy_stream_tests tests/ProxyStreamTests.cpp m1tmc_transport)

    set_tests_properties(play_packet_event_tests agent_key_receiver_tests agent_session_tests application_tests proxy_stream_tests packet_campaign_tests packet_campaign_analysis_tests PROPERTIES TIMEOUT 15)
endif()
