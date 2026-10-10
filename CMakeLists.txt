cmake_minimum_required(VERSION 3.20)
project(m1tmc LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_path(BOOST_INCLUDE_DIRECTORY boost/asio.hpp REQUIRED)
find_package(Threads REQUIRED)
find_package(nlohmann_json REQUIRED)
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
find_package(CURL REQUIRED)
find_package(ZLIB REQUIRED)

option(M1TMC_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/src/protocol/versions/v772/PlayPacketSchema.json" M1TMC_PLAY_PACKET_SCHEMA)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/protocol/versions/v772/PlayPacketSchema.json")
configure_file(src/protocol/versions/v772/PlayPacketSchemaData.hpp.in generated/PlayPacketSchemaData.hpp @ONLY)
add_library(m1tmc_packet_structure STATIC src/protocol/CustomPayloadSchemas.cpp src/protocol/ProtocolCoverage.cpp src/protocol/StructuredPacketDecoder.cpp src/protocol/PacketFieldEditor.cpp src/protocol/PacketDocumentEditor.cpp src/protocol/PacketJsonEditor.cpp src/protocol/PacketFieldMap.cpp)
target_include_directories(m1tmc_packet_structure PUBLIC src PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(m1tmc_packet_structure PRIVATE nlohmann_json::nlohmann_json)
if(MSVC)
    target_compile_options(m1tmc_packet_structure PRIVATE /W4 /permissive-)
else()
    target_compile_options(m1tmc_packet_structure PRIVATE -Wall -Wextra -Wpedantic)
endif()
if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
    target_compile_options(m1tmc_packet_structure PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(m1tmc_packet_structure INTERFACE -fsanitize=address,undefined)
endif()

add_library(m1tmc_packet_mutations STATIC src/control/PacketMutation.cpp src/control/PacketMutationArchive.cpp src/control/MutationWorkspace.cpp src/control/PacketMutationInspection.cpp)
target_include_directories(m1tmc_packet_mutations PUBLIC src)
target_link_libraries(m1tmc_packet_mutations PUBLIC m1tmc_packet_structure PRIVATE nlohmann_json::nlohmann_json OpenSSL::Crypto)
add_library(m1tmc_mutation_ui STATIC src/ui/TuiMutations.cpp)
target_link_libraries(m1tmc_mutation_ui PUBLIC m1tmc_packet_mutations)
foreach(target IN ITEMS m1tmc_packet_mutations m1tmc_mutation_ui)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive-)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(${target} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(${target} INTERFACE -fsanitize=address,undefined)
    endif()
endforeach()

add_executable(
    m1tmc
    src/control/PacketHex.cpp
    src/control/PacketInterception.cpp
    src/control/DraftWorkspace.cpp
    src/ui/TuiInterception.cpp
    src/ui/TuiByteInspector.cpp src/ui/TuiRepeater.cpp src/ui/TuiDocumentEditor.cpp
    src/ui/TerminalLog.cpp
    src/ui/TuiModel.cpp
    src/ui/TuiScripts.cpp
    src/ui/TerminalUi.cpp
    src/control/PacketInspection.cpp
    src/control/PacketDraftStore.cpp
    src/control/PacketHistory.cpp
    src/control/PacketReplacement.cpp
    src/control/ExperimentFlow.cpp
    src/control/ExperimentValue.cpp
    src/control/ExperimentScript.cpp
    src/control/ExperimentRunner.cpp
    src/control/ConsoleInput.cpp
    src/control/ConsoleCommand.cpp
    src/control/PacketInjection.cpp
    src/capture/PlayPacketCaptureOptions.cpp
    src/capture/CaptureReader.cpp
    src/capture/CaptureAnalysis.cpp
    src/capture/CaptureComparison.cpp
    src/capture/CaptureIndex.cpp
    src/ui/CaptureBrowser.cpp
    src/capture/CaptureInspection.cpp
    src/main.cpp
    src/events/PlayPacketEventSource.cpp
    src/events/PlayPacketEventDispatcher.cpp
    src/transport/ProxyServer.cpp
    src/transport/ProxySession.cpp
    src/transport/ProxySessionMutations.cpp
    src/transport/ProxySessionInterception.cpp
    src/codec/VarInt.cpp
    src/codec/PacketReader.cpp
    src/codec/MinecraftFrameDecoder.cpp
    src/codec/MinecraftFrameEncoder.cpp
    src/protocol/HandshakePacketDecoder.cpp
    src/protocol/HandshakePacketEncoder.cpp
    src/protocol/status/StatusPacketDecoder.cpp
    src/protocol/status/StatusPacketEncoder.cpp
    src/protocol/status/StatusResponseModifier.cpp
    src/protocol/login/LoginPacketDecoder.cpp
    src/protocol/login/LoginPacketEncoder.cpp
    src/protocol/MinecraftPacketDecoder.cpp
    src/protocol/configuration/ConfigurationPacketDecoder.cpp
    src/interception/StatusPacketInterceptor.cpp
    src/crypto/MinecraftCrypto.cpp
    src/crypto/AesCfb8Cipher.cpp
    src/session/UpstreamLoginEncryption.cpp
    src/auth/MinecraftSessionJoin.cpp
    src/auth/MinecraftAuthenticator.cpp
    src/codec/MinecraftCompression.cpp
    src/protocol/play/PlayPacketName.cpp
    src/protocol/play/PlayPacketLogging.cpp
    src/protocol/play/PlayPacketDecoder.cpp
    src/protocol/MinecraftPacketEncoder.cpp
    src/protocol/play/PlayPacketTransformer.cpp
    src/protocol/play/PlayPacketTransformPipeline.cpp
    src/protocol/play/rules/ForceDifficultyRule.cpp
    src/protocol/play/rules/ForceHeldItemSlotRule.cpp
    src/protocol/play/PlayPacketEncoder.cpp
    src/protocol/play/PlayPacketObserver.cpp
    src/protocol/play/PlayPacketConsoleLogger.cpp
    src/capture/PlayPacketCaptureSerializer.cpp
    src/capture/PlayPacketCaptureWriter.cpp
    src/agent/AgentKeyReceiver.cpp
    src/agent/AgentKey.cpp
    src/agent/AgentKeyStore.cpp
    src/protocol/play/PlayPacketTransformApplier.cpp
)

target_sources(m1tmc PRIVATE src/research/EntityTracker.cpp src/control/EntityInspection.cpp)
target_sources(m1tmc PRIVATE src/research/FingerprintCollector.cpp src/research/FingerprintContext.cpp src/research/CommandEvidence.cpp src/research/FingerprintAnalysis.cpp src/research/FingerprintSignatures.cpp src/control/FingerprintInspection.cpp)
target_sources(m1tmc PRIVATE src/ui/TuiEntities.cpp)
target_sources(m1tmc PRIVATE src/ui/TuiFingerprint.cpp)
target_sources(m1tmc PRIVATE src/research/FingerprintArchive.cpp src/research/FingerprintComparison.cpp src/control/FingerprintFiles.cpp)
target_include_directories(m1tmc PRIVATE src ${BOOST_INCLUDE_DIRECTORY})
target_link_libraries(
    m1tmc
    PRIVATE
    Threads::Threads
    nlohmann_json::nlohmann_json
    m1tmc_packet_structure
    m1tmc_mutation_ui
    OpenSSL::Crypto
    CURL::libcurl
    ZLIB::ZLIB
  )

if(MSVC)
    target_compile_options(m1tmc PRIVATE /W4 /permissive-)
else()
    target_compile_options(m1tmc PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(M1TMC_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(m1tmc PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(m1tmc PRIVATE -fsanitize=address,undefined)
endif()

include(CTest)

if(BUILD_TESTING)
    add_executable(m1tmc_packet_mutation_tests tests/PacketMutationTests.cpp src/control/PacketDraftStore.cpp src/control/PacketHex.cpp src/control/PacketHistory.cpp src/control/PacketInjection.cpp src/control/PacketInspection.cpp src/control/ConsoleCommand.cpp src/control/ExperimentScript.cpp src/control/ExperimentFlow.cpp src/control/ExperimentValue.cpp src/ui/TuiModel.cpp src/ui/TuiByteInspector.cpp src/protocol/play/PlayPacketName.cpp src/protocol/play/PlayPacketDecoder.cpp src/codec/PacketReader.cpp src/codec/VarInt.cpp src/codec/MinecraftCompression.cpp src/codec/MinecraftFrameEncoder.cpp src/protocol/MinecraftPacketEncoder.cpp)
    target_include_directories(m1tmc_packet_mutation_tests PRIVATE src)
    target_link_libraries(m1tmc_packet_mutation_tests PRIVATE m1tmc_mutation_ui nlohmann_json::nlohmann_json ZLIB::ZLIB)
    if(MSVC)
        target_compile_options(m1tmc_packet_mutation_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_packet_mutation_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_packet_mutation_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_packet_mutation_tests PRIVATE -fsanitize=address,undefined)
    endif()
    add_test(NAME packet_mutation_tests COMMAND m1tmc_packet_mutation_tests)
    add_executable(m1tmc_fingerprint_context_tests tests/FingerprintContextTests.cpp src/research/CommandEvidence.cpp src/research/FingerprintCollector.cpp src/research/FingerprintContext.cpp src/research/FingerprintAnalysis.cpp src/research/FingerprintSignatures.cpp src/research/FingerprintArchive.cpp src/research/FingerprintComparison.cpp src/control/FingerprintInspection.cpp src/codec/PacketReader.cpp src/codec/VarInt.cpp)
    target_include_directories(m1tmc_fingerprint_context_tests PRIVATE src)
    target_link_libraries(m1tmc_fingerprint_context_tests PRIVATE m1tmc_packet_structure nlohmann_json::nlohmann_json OpenSSL::Crypto)
    if(MSVC)
        target_compile_options(m1tmc_fingerprint_context_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_fingerprint_context_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_fingerprint_context_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_fingerprint_context_tests PRIVATE -fsanitize=address,undefined)
    endif()
    add_test(NAME fingerprint_context_tests COMMAND m1tmc_fingerprint_context_tests)
    add_executable(m1tmc_fingerprint_signature_tests tests/FingerprintSignatureTests.cpp src/research/CommandEvidence.cpp src/research/FingerprintCollector.cpp src/research/FingerprintContext.cpp src/research/FingerprintAnalysis.cpp src/research/FingerprintSignatures.cpp src/research/FingerprintArchive.cpp src/research/FingerprintComparison.cpp src/control/FingerprintInspection.cpp src/codec/PacketReader.cpp src/codec/VarInt.cpp)
    target_include_directories(m1tmc_fingerprint_signature_tests PRIVATE src)
    target_link_libraries(m1tmc_fingerprint_signature_tests PRIVATE m1tmc_packet_structure nlohmann_json::nlohmann_json OpenSSL::Crypto)
    if(MSVC)
        target_compile_options(m1tmc_fingerprint_signature_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_fingerprint_signature_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_fingerprint_signature_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_fingerprint_signature_tests PRIVATE -fsanitize=address,undefined)
    endif()
    add_test(NAME fingerprint_signature_tests COMMAND m1tmc_fingerprint_signature_tests)
    add_executable(m1tmc_command_fingerprint_tests tests/CommandFingerprintTests.cpp src/research/CommandEvidence.cpp src/research/FingerprintCollector.cpp src/research/FingerprintContext.cpp src/research/FingerprintAnalysis.cpp src/research/FingerprintSignatures.cpp src/research/FingerprintArchive.cpp src/research/FingerprintComparison.cpp src/control/FingerprintInspection.cpp src/codec/PacketReader.cpp src/codec/VarInt.cpp)
    target_include_directories(m1tmc_command_fingerprint_tests PRIVATE src)
    target_link_libraries(m1tmc_command_fingerprint_tests PRIVATE m1tmc_packet_structure nlohmann_json::nlohmann_json OpenSSL::Crypto)
    if(MSVC)
        target_compile_options(m1tmc_command_fingerprint_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_command_fingerprint_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_command_fingerprint_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_command_fingerprint_tests PRIVATE -fsanitize=address,undefined)
    endif()
    add_test(NAME command_fingerprint_tests COMMAND m1tmc_command_fingerprint_tests)
    add_executable(m1tmc_fingerprint_archive_tests tests/FingerprintArchiveTests.cpp src/research/FingerprintArchive.cpp src/research/FingerprintComparison.cpp src/research/FingerprintCollector.cpp src/research/FingerprintContext.cpp src/research/CommandEvidence.cpp src/research/FingerprintAnalysis.cpp src/research/FingerprintSignatures.cpp src/control/FingerprintFiles.cpp src/control/FingerprintInspection.cpp src/control/ConsoleCommand.cpp src/codec/PacketReader.cpp src/codec/VarInt.cpp)
    target_include_directories(m1tmc_fingerprint_archive_tests PRIVATE src)
    target_link_libraries(m1tmc_fingerprint_archive_tests PRIVATE nlohmann_json::nlohmann_json m1tmc_packet_structure OpenSSL::Crypto)
    if(MSVC)
        target_compile_options(m1tmc_fingerprint_archive_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_fingerprint_archive_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_fingerprint_archive_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_fingerprint_archive_tests PRIVATE -fsanitize=address,undefined)
    endif()
    add_test(NAME fingerprint_archive_tests COMMAND m1tmc_fingerprint_archive_tests)
    add_executable(m1tmc_fingerprint_tests tests/FingerprintTests.cpp src/research/FingerprintCollector.cpp src/research/FingerprintContext.cpp src/research/CommandEvidence.cpp src/research/FingerprintAnalysis.cpp src/research/FingerprintSignatures.cpp src/control/FingerprintInspection.cpp src/control/ConsoleCommand.cpp src/codec/PacketReader.cpp src/codec/VarInt.cpp src/codec/MinecraftCompression.cpp src/codec/MinecraftFrameDecoder.cpp src/codec/MinecraftFrameEncoder.cpp src/crypto/AesCfb8Cipher.cpp)
    target_include_directories(m1tmc_fingerprint_tests PRIVATE src)
    target_link_libraries(m1tmc_fingerprint_tests PRIVATE nlohmann_json::nlohmann_json m1tmc_packet_structure OpenSSL::Crypto ZLIB::ZLIB)
    if(MSVC)
        target_compile_options(m1tmc_fingerprint_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_fingerprint_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_fingerprint_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_fingerprint_tests PRIVATE -fsanitize=address,undefined)
    endif()
    add_test(NAME fingerprint_tests COMMAND m1tmc_fingerprint_tests)

    add_executable(m1tmc_fingerprint_analysis_tests tests/FingerprintAnalysisTests.cpp src/research/FingerprintCollector.cpp src/research/FingerprintContext.cpp src/research/CommandEvidence.cpp src/research/FingerprintAnalysis.cpp src/research/FingerprintSignatures.cpp src/control/FingerprintInspection.cpp src/control/ConsoleCommand.cpp src/codec/PacketReader.cpp src/codec/VarInt.cpp)
    target_include_directories(m1tmc_fingerprint_analysis_tests PRIVATE src)
    target_link_libraries(m1tmc_fingerprint_analysis_tests PRIVATE nlohmann_json::nlohmann_json m1tmc_packet_structure OpenSSL::Crypto)
    if(MSVC)
        target_compile_options(m1tmc_fingerprint_analysis_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_fingerprint_analysis_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_fingerprint_analysis_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_fingerprint_analysis_tests PRIVATE -fsanitize=address,undefined)
    endif()
    add_test(NAME fingerprint_analysis_tests COMMAND m1tmc_fingerprint_analysis_tests)
endif()

if(BUILD_TESTING)
    add_executable(m1tmc_entity_tracker_tests tests/EntityTrackerTests.cpp src/research/EntityTracker.cpp src/control/EntityInspection.cpp src/control/ConsoleCommand.cpp src/protocol/play/PlayPacketName.cpp)
    target_link_libraries(m1tmc_entity_tracker_tests PRIVATE m1tmc_packet_structure)
    if(MSVC)
        target_compile_options(m1tmc_entity_tracker_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_entity_tracker_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_entity_tracker_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    endif()
    add_test(NAME entity_tracker_tests COMMAND m1tmc_entity_tracker_tests)
endif()

if(BUILD_TESTING)
    add_executable(
        m1tmc_codec_tests
        tests/CodecTests.cpp
        src/codec/VarInt.cpp
        src/codec/MinecraftFrameDecoder.cpp
        src/codec/MinecraftFrameEncoder.cpp
    )
    target_include_directories(m1tmc_codec_tests PRIVATE src)

    if(MSVC)
        target_compile_options(m1tmc_codec_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_codec_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(m1tmc_codec_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_codec_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME codec_tests COMMAND m1tmc_codec_tests)

    add_executable(
        m1tmc_handshake_tests
        tests/HandshakePacketDecoderTests.cpp
        src/codec/VarInt.cpp
        src/codec/PacketReader.cpp
        src/protocol/HandshakePacketDecoder.cpp
        src/protocol/HandshakePacketEncoder.cpp
    )

    target_include_directories(m1tmc_handshake_tests PRIVATE src)

    if(MSVC)
        target_compile_options(m1tmc_handshake_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_handshake_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(m1tmc_handshake_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_handshake_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME handshake_tests COMMAND m1tmc_handshake_tests)

    add_executable(
        m1tmc_status_tests
        tests/StatusPacketDecoderTests.cpp
        src/codec/VarInt.cpp
        src/codec/PacketReader.cpp
        src/protocol/status/StatusPacketDecoder.cpp
    )

    target_include_directories(m1tmc_status_tests PRIVATE src)

    if(MSVC)
        target_compile_options(m1tmc_status_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_status_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(m1tmc_status_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_status_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME status_tests COMMAND m1tmc_status_tests)

    add_executable(
        m1tmc_status_modifier_tests
        tests/StatusResponseModifierTests.cpp
        src/protocol/status/StatusResponseModifier.cpp

    )

    target_include_directories(m1tmc_status_modifier_tests PRIVATE src)
    target_link_libraries(m1tmc_status_modifier_tests PRIVATE nlohmann_json::nlohmann_json)

    if(MSVC)
        target_compile_options(m1tmc_status_modifier_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_status_modifier_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(m1tmc_status_modifier_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_status_modifier_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME status_modifier_tests COMMAND m1tmc_status_modifier_tests)

    add_executable(
        m1tmc_status_interceptor_tests
        tests/StatusPacketInterceptorTests.cpp
        src/codec/VarInt.cpp
        src/codec/PacketReader.cpp
        src/protocol/status/StatusPacketDecoder.cpp
        src/protocol/status/StatusPacketEncoder.cpp
        src/protocol/status/StatusResponseModifier.cpp
        src/interception/StatusPacketInterceptor.cpp
    )

    target_include_directories(m1tmc_status_interceptor_tests PRIVATE src)
    target_link_libraries(m1tmc_status_interceptor_tests PRIVATE nlohmann_json::nlohmann_json)

    if(MSVC)
        target_compile_options(m1tmc_status_interceptor_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_status_interceptor_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(m1tmc_status_interceptor_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_status_interceptor_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME status_interceptor_tests COMMAND m1tmc_status_interceptor_tests)

    add_executable(
        m1tmc_login_tests
        tests/LoginPacketDecoderTests.cpp
        src/codec/VarInt.cpp
        src/codec/PacketReader.cpp
        src/protocol/login/LoginPacketDecoder.cpp
    )

    target_include_directories(m1tmc_login_tests PRIVATE src)

    if(MSVC)
        target_compile_options(m1tmc_login_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_login_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(m1tmc_login_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_login_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME login_tests COMMAND m1tmc_login_tests)

    add_executable(
        m1tmc_crypto_tests
        tests/CryptoTests.cpp
        src/crypto/MinecraftCrypto.cpp
        src/crypto/AesCfb8Cipher.cpp
    )

    target_include_directories(m1tmc_crypto_tests PRIVATE src)
    target_link_libraries(m1tmc_crypto_tests PRIVATE OpenSSL::Crypto)

    if(MSVC)
        target_compile_options(m1tmc_crypto_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_crypto_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(m1tmc_crypto_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_crypto_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME crypto_tests COMMAND m1tmc_crypto_tests)

    add_executable(
        m1tmc_upstream_login_encryption_tests
        tests/UpstreamLoginEncryptionTests.cpp
        src/codec/VarInt.cpp
        src/codec/PacketReader.cpp
        src/crypto/MinecraftCrypto.cpp
        src/protocol/login/LoginPacketDecoder.cpp
        src/protocol/login/LoginPacketEncoder.cpp
        src/session/UpstreamLoginEncryption.cpp
    )

    target_include_directories(m1tmc_upstream_login_encryption_tests PRIVATE src)
    target_link_libraries(m1tmc_upstream_login_encryption_tests PRIVATE OpenSSL::Crypto)

    if(MSVC)
        target_compile_options(m1tmc_upstream_login_encryption_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_upstream_login_encryption_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(m1tmc_upstream_login_encryption_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_upstream_login_encryption_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME upstream_login_encryption_tests COMMAND m1tmc_upstream_login_encryption_tests)

    add_executable(
        m1tmc_session_join_tests
        tests/MinecraftSessionJoinTests.cpp
        src/auth/MinecraftSessionJoin.cpp
    )

    target_include_directories(m1tmc_session_join_tests PRIVATE src)
    target_link_libraries(m1tmc_session_join_tests PRIVATE nlohmann_json::nlohmann_json CURL::libcurl)

    if(MSVC)
        target_compile_options(m1tmc_session_join_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_session_join_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(m1tmc_session_join_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_session_join_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME session_join_tests COMMAND m1tmc_session_join_tests)

    add_executable(m1tmc_proxy_policy_tests
        tests/ProxyPolicyTests.cpp
    )

    target_include_directories(m1tmc_proxy_policy_tests PRIVATE src)

    add_test(NAME proxy_policy_tests COMMAND m1tmc_proxy_policy_tests)

    add_executable(
        m1tmc_compression_tests
        tests/MinecraftCompressionTests.cpp
        src/codec/VarInt.cpp
        src/codec/MinecraftCompression.cpp
    )

    target_include_directories(m1tmc_compression_tests PRIVATE src)
    target_link_libraries(m1tmc_compression_tests PRIVATE ZLIB::ZLIB)

    if(MSVC)
        target_compile_options(m1tmc_compression_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_compression_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(m1tmc_compression_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_compression_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME compression_tests COMMAND m1tmc_compression_tests)

    add_executable(
        m1tmc_configuration_tests
        tests/ConfigurationPacketDecoderTests.cpp
        src/codec/VarInt.cpp
        src/codec/PacketReader.cpp
        src/protocol/configuration/ConfigurationPacketDecoder.cpp
    )

    target_include_directories(m1tmc_configuration_tests PRIVATE src)

    if(MSVC)
        target_compile_options(m1tmc_configuration_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_configuration_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(m1tmc_configuration_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_configuration_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME configuration_tests COMMAND m1tmc_configuration_tests)

    add_executable(
        m1tmc_packet_tests
        tests/MinecraftPacketDecoderTests.cpp
        src/codec/VarInt.cpp
        src/protocol/MinecraftPacketDecoder.cpp
        src/protocol/MinecraftPacketEncoder.cpp
    )

    target_include_directories(m1tmc_packet_tests PRIVATE src)

    if(MSVC)
        target_compile_options(m1tmc_packet_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_packet_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(m1tmc_packet_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_packet_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME packet_tests COMMAND m1tmc_packet_tests)

    add_executable(
        m1tmc_play_tests
        tests/PlayPacketDecoderTests.cpp
        src/codec/VarInt.cpp
        src/codec/PacketReader.cpp
        src/protocol/play/PlayPacketDecoder.cpp
        src/protocol/play/PlayPacketTransformer.cpp
        src/protocol/play/PlayPacketTransformPipeline.cpp
        src/protocol/play/rules/ForceDifficultyRule.cpp
        src/protocol/play/rules/ForceHeldItemSlotRule.cpp
        src/protocol/play/PlayPacketEncoder.cpp
    )

    target_include_directories(m1tmc_play_tests PRIVATE src)

    if(MSVC)
        target_compile_options(m1tmc_play_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_play_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(m1tmc_play_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_play_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME play_tests COMMAND m1tmc_play_tests)

    add_executable(
        m1tmc_play_packet_codec_tests
        tests/PlayPacketCodecTests.cpp
        src/codec/VarInt.cpp
        src/codec/PacketReader.cpp
        src/protocol/play/PlayPacketDecoder.cpp
        src/protocol/play/PlayPacketTransformer.cpp
        src/protocol/play/PlayPacketTransformPipeline.cpp
        src/protocol/play/rules/ForceDifficultyRule.cpp
        src/protocol/play/rules/ForceHeldItemSlotRule.cpp
        src/protocol/play/PlayPacketEncoder.cpp
        src/protocol/play/PlayPacketName.cpp
        src/protocol/play/PlayPacketObserver.cpp
        src/protocol/play/PlayPacketTransformApplier.cpp
        src/protocol/MinecraftPacketEncoder.cpp
        src/codec/MinecraftCompression.cpp
    )

    target_include_directories(m1tmc_play_packet_codec_tests PRIVATE src)
    target_link_libraries(m1tmc_play_packet_codec_tests PRIVATE ZLIB::ZLIB)

    if(MSVC)
        target_compile_options(m1tmc_play_packet_codec_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_play_packet_codec_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(m1tmc_play_packet_codec_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_play_packet_codec_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME play_packet_codec_tests COMMAND m1tmc_play_packet_codec_tests)

    add_executable(
        m1tmc_play_packet_transform_pipeline_tests
        tests/PlayPacketTransformPipelineTests.cpp
        src/codec/VarInt.cpp
        src/codec/PacketReader.cpp
        src/protocol/play/PlayPacketDecoder.cpp
        src/protocol/play/PlayPacketTransformer.cpp
        src/protocol/play/PlayPacketTransformPipeline.cpp
        src/protocol/play/rules/ForceDifficultyRule.cpp
        src/protocol/play/rules/ForceHeldItemSlotRule.cpp
        src/protocol/play/PlayPacketEncoder.cpp
        src/protocol/play/PlayPacketTransformApplier.cpp
        src/protocol/MinecraftPacketEncoder.cpp
        src/codec/MinecraftCompression.cpp
    )

    target_include_directories(m1tmc_play_packet_transform_pipeline_tests PRIVATE src)
    target_link_libraries(m1tmc_play_packet_transform_pipeline_tests PRIVATE ZLIB::ZLIB)

    if(MSVC)
        target_compile_options(m1tmc_play_packet_transform_pipeline_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_play_packet_transform_pipeline_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(m1tmc_play_packet_transform_pipeline_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_play_packet_transform_pipeline_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME play_packet_transform_pipeline_tests COMMAND m1tmc_play_packet_transform_pipeline_tests)

    add_executable(
        m1tmc_play_packet_transform_applier_tests
        tests/PlayPacketTransformApplierTests.cpp
        src/codec/VarInt.cpp
        src/codec/MinecraftCompression.cpp
        src/protocol/MinecraftPacketEncoder.cpp
        src/protocol/play/PlayPacketTransformApplier.cpp
    )

    target_include_directories(m1tmc_play_packet_transform_applier_tests PRIVATE src)
    target_link_libraries(m1tmc_play_packet_transform_applier_tests PRIVATE ZLIB::ZLIB)

    if(MSVC)
        target_compile_options(m1tmc_play_packet_transform_applier_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_play_packet_transform_applier_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(m1tmc_play_packet_transform_applier_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_play_packet_transform_applier_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME play_packet_transform_applier_tests COMMAND m1tmc_play_packet_transform_applier_tests)

    add_executable(
        m1tmc_play_packet_name_tests
        tests/PlayPacketNameTests.cpp
        src/protocol/play/PlayPacketName.cpp
    )

    target_include_directories(m1tmc_play_packet_name_tests PRIVATE src)

    if(MSVC)
        target_compile_options(m1tmc_play_packet_name_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_play_packet_name_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(m1tmc_play_packet_name_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_play_packet_name_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME play_packet_name_tests COMMAND m1tmc_play_packet_name_tests)

    add_executable(
        m1tmc_play_packet_logging_tests
        tests/PlayPacketLoggingTests.cpp
        src/protocol/play/PlayPacketLogging.cpp
        src/protocol/play/PlayPacketName.cpp
    )

    target_include_directories(m1tmc_play_packet_logging_tests PRIVATE src)

    if(MSVC)
        target_compile_options(m1tmc_play_packet_logging_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_play_packet_logging_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(m1tmc_play_packet_logging_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_play_packet_logging_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME play_packet_logging_tests COMMAND m1tmc_play_packet_logging_tests)

    add_executable(
        m1tmc_play_packet_observer_tests
        tests/PlayPacketObserverTests.cpp
        src/protocol/play/PlayPacketObserver.cpp
        src/protocol/play/PlayPacketName.cpp
    )

    target_include_directories(m1tmc_play_packet_observer_tests PRIVATE src)

    if(MSVC)
        target_compile_options(m1tmc_play_packet_observer_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_play_packet_observer_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(m1tmc_play_packet_observer_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_play_packet_observer_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME play_packet_observer_tests COMMAND m1tmc_play_packet_observer_tests)
    add_executable(
        m1tmc_play_packet_event_tests
        tests/PlayPacketEventTests.cpp
        src/events/PlayPacketEventDispatcher.cpp
        src/events/PlayPacketEventSource.cpp
        src/codec/VarInt.cpp
        src/codec/PacketReader.cpp
        src/protocol/play/PlayPacketName.cpp
        src/protocol/play/PlayPacketObserver.cpp
        src/protocol/play/PlayPacketDecoder.cpp
        src/protocol/play/PlayPacketEncoder.cpp
        src/protocol/play/PlayPacketTransformer.cpp
        src/protocol/play/PlayPacketTransformPipeline.cpp
        src/protocol/play/rules/ForceDifficultyRule.cpp
        src/protocol/play/rules/ForceHeldItemSlotRule.cpp
    )

    target_include_directories(m1tmc_play_packet_event_tests PRIVATE src ${BOOST_INCLUDE_DIRECTORY})
    target_link_libraries(m1tmc_play_packet_event_tests PRIVATE Threads::Threads)

    if(MSVC)
        target_compile_options(m1tmc_play_packet_event_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_play_packet_event_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(m1tmc_play_packet_event_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_play_packet_event_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME play_packet_event_tests COMMAND m1tmc_play_packet_event_tests)
    set_tests_properties(play_packet_event_tests PROPERTIES TIMEOUT 15)

    add_executable(
        m1tmc_play_packet_capture_serializer_tests
        tests/PlayPacketCaptureSerializerTests.cpp
        src/capture/PlayPacketCaptureSerializer.cpp
        src/events/PlayPacketEventSource.cpp
        src/codec/VarInt.cpp
        src/codec/PacketReader.cpp
        src/protocol/play/PlayPacketName.cpp
        src/protocol/play/PlayPacketObserver.cpp
        src/protocol/play/PlayPacketDecoder.cpp
        src/protocol/play/PlayPacketEncoder.cpp
        src/protocol/play/PlayPacketTransformer.cpp
        src/protocol/play/PlayPacketTransformPipeline.cpp
        src/protocol/play/rules/ForceDifficultyRule.cpp
        src/protocol/play/rules/ForceHeldItemSlotRule.cpp
    )
    target_include_directories(m1tmc_play_packet_capture_serializer_tests PRIVATE src)
    target_link_libraries(m1tmc_play_packet_capture_serializer_tests PRIVATE nlohmann_json::nlohmann_json)

    if(MSVC)
        target_compile_options(m1tmc_play_packet_capture_serializer_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_play_packet_capture_serializer_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(m1tmc_play_packet_capture_serializer_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_play_packet_capture_serializer_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME play_packet_capture_serializer_tests COMMAND m1tmc_play_packet_capture_serializer_tests)

    add_executable(
        m1tmc_play_packet_capture_writer_tests
        tests/PlayPacketCaptureWriterTests.cpp
        src/capture/PlayPacketCaptureWriter.cpp
        src/capture/PlayPacketCaptureSerializer.cpp
        src/events/PlayPacketEventSource.cpp
        src/codec/VarInt.cpp
        src/codec/PacketReader.cpp
        src/protocol/play/PlayPacketName.cpp
        src/protocol/play/PlayPacketObserver.cpp
        src/protocol/play/PlayPacketDecoder.cpp
        src/protocol/play/PlayPacketEncoder.cpp
        src/protocol/play/PlayPacketTransformer.cpp
        src/protocol/play/PlayPacketTransformPipeline.cpp
        src/protocol/play/rules/ForceDifficultyRule.cpp
        src/protocol/play/rules/ForceHeldItemSlotRule.cpp
    )

    target_include_directories(m1tmc_play_packet_capture_writer_tests PRIVATE src)
    target_link_libraries(m1tmc_play_packet_capture_writer_tests PRIVATE nlohmann_json::nlohmann_json)

    if(MSVC)
        target_compile_options(m1tmc_play_packet_capture_writer_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_play_packet_capture_writer_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(m1tmc_play_packet_capture_writer_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_play_packet_capture_writer_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME play_packet_capture_writer_tests COMMAND m1tmc_play_packet_capture_writer_tests)
    add_executable(m1tmc_agent_key_receiver_tests tests/AgentKeyReceiverTests.cpp src/agent/AgentKeyReceiver.cpp)
    target_include_directories(m1tmc_agent_key_receiver_tests PRIVATE src ${BOOST_INCLUDE_DIRECTORY})
    target_link_libraries(m1tmc_agent_key_receiver_tests PRIVATE Threads::Threads)

    if(MSVC)
        target_compile_options(m1tmc_agent_key_receiver_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_agent_key_receiver_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_agent_key_receiver_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_agent_key_receiver_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME agent_key_receiver_tests COMMAND m1tmc_agent_key_receiver_tests)
    set_tests_properties(agent_key_receiver_tests PROPERTIES TIMEOUT 15)

    add_executable(m1tmc_agent_key_store_tests tests/AgentKeyStoreTests.cpp src/agent/AgentKey.cpp src/agent/AgentKeyStore.cpp)
    target_include_directories(m1tmc_agent_key_store_tests PRIVATE src)
    target_link_libraries(m1tmc_agent_key_store_tests PRIVATE Threads::Threads OpenSSL::Crypto)
    target_compile_definitions(m1tmc_agent_key_receiver_tests PRIVATE BOOST_ASIO_NO_DEPRECATED)

    if(MSVC)
        target_compile_options(m1tmc_agent_key_store_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_agent_key_store_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_agent_key_store_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_agent_key_store_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME agent_key_store_tests COMMAND m1tmc_agent_key_store_tests)

    add_executable(m1tmc_agent_session_tests tests/AgentSessionTests.cpp src/agent/AgentKeyReceiver.cpp src/agent/AgentKey.cpp src/agent/AgentKeyStore.cpp src/crypto/AesCfb8Cipher.cpp)
    target_include_directories(m1tmc_agent_session_tests PRIVATE src ${BOOST_INCLUDE_DIRECTORY})
    target_link_libraries(m1tmc_agent_session_tests PRIVATE Threads::Threads OpenSSL::Crypto)
    target_compile_definitions(m1tmc_agent_session_tests PRIVATE BOOST_ASIO_NO_DEPRECATED)

    if(MSVC)
        target_compile_options(m1tmc_agent_session_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_agent_session_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_agent_session_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_agent_session_tests PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME agent_session_tests COMMAND m1tmc_agent_session_tests)
    set_tests_properties(agent_session_tests PROPERTIES TIMEOUT 15)
    add_executable(m1tmc_packet_injection_tests tests/PacketInjectionTests.cpp src/control/ConsoleCommand.cpp src/control/PacketInjection.cpp src/codec/VarInt.cpp src/codec/PacketReader.cpp src/codec/MinecraftFrameDecoder.cpp src/codec/MinecraftFrameEncoder.cpp src/codec/MinecraftCompression.cpp src/protocol/MinecraftPacketEncoder.cpp src/protocol/MinecraftPacketDecoder.cpp src/protocol/play/PlayPacketDecoder.cpp src/crypto/AesCfb8Cipher.cpp)
    target_include_directories(m1tmc_packet_injection_tests PRIVATE src ${BOOST_INCLUDE_DIRECTORY})
    target_link_libraries(m1tmc_packet_injection_tests PRIVATE OpenSSL::Crypto ZLIB::ZLIB Threads::Threads)
    target_compile_definitions(m1tmc_packet_injection_tests PRIVATE BOOST_ASIO_NO_DEPRECATED)
    if(MSVC)
        target_compile_options(m1tmc_packet_injection_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_packet_injection_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_packet_injection_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_packet_injection_tests PRIVATE -fsanitize=address,undefined)
    endif()
    add_test(NAME packet_injection_tests COMMAND m1tmc_packet_injection_tests)
    add_executable(m1tmc_packet_history_tests tests/PacketHistoryTests.cpp src/control/PacketHistory.cpp src/control/ConsoleCommand.cpp)
    target_include_directories(m1tmc_packet_history_tests PRIVATE src)
    if(NOT MSVC)
        target_compile_options(m1tmc_packet_history_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_packet_history_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_packet_history_tests PRIVATE -fsanitize=address,undefined)
    endif()
    add_test(NAME packet_history_tests COMMAND m1tmc_packet_history_tests)
    add_executable(m1tmc_packet_draft_tests tests/PacketDraftTests.cpp src/control/PacketDraftStore.cpp src/control/PacketHistory.cpp src/control/PacketInjection.cpp src/control/ConsoleCommand.cpp src/codec/VarInt.cpp src/codec/PacketReader.cpp src/codec/MinecraftCompression.cpp src/codec/MinecraftFrameEncoder.cpp src/protocol/MinecraftPacketEncoder.cpp src/protocol/play/PlayPacketDecoder.cpp)
    target_include_directories(m1tmc_packet_draft_tests PRIVATE src)
    target_link_libraries(m1tmc_packet_draft_tests PRIVATE ZLIB::ZLIB)
    if(MSVC)
        target_compile_options(m1tmc_packet_draft_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_packet_draft_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_packet_draft_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_packet_draft_tests PRIVATE -fsanitize=address,undefined)
    endif()
    add_test(NAME packet_draft_tests COMMAND m1tmc_packet_draft_tests)
    target_sources(m1tmc_packet_history_tests PRIVATE src/control/PacketInspection.cpp src/protocol/play/PlayPacketName.cpp src/protocol/play/PlayPacketDecoder.cpp src/codec/PacketReader.cpp src/codec/VarInt.cpp)
    target_sources(m1tmc_packet_draft_tests PRIVATE src/control/PacketInspection.cpp src/protocol/play/PlayPacketName.cpp)
    target_sources(m1tmc_play_packet_capture_writer_tests PRIVATE src/capture/PlayPacketCaptureOptions.cpp)
    add_executable(m1tmc_tui_tests tests/TuiTests.cpp src/ui/TuiScripts.cpp src/ui/TuiModel.cpp src/ui/TerminalUi.cpp src/control/PacketHistory.cpp src/control/PacketInspection.cpp src/protocol/play/PlayPacketName.cpp src/protocol/play/PlayPacketDecoder.cpp src/codec/PacketReader.cpp src/codec/VarInt.cpp)
    target_include_directories(m1tmc_tui_tests PRIVATE src ${BOOST_INCLUDE_DIRECTORY})
    target_sources(m1tmc_tui_tests PRIVATE src/control/PacketInterception.cpp src/control/PacketHex.cpp src/ui/TuiInterception.cpp src/control/ConsoleCommand.cpp src/ui/TerminalLog.cpp src/control/DraftWorkspace.cpp src/ui/TuiByteInspector.cpp src/ui/TuiRepeater.cpp src/ui/TuiDocumentEditor.cpp src/control/PacketDraftStore.cpp src/control/PacketInjection.cpp src/codec/MinecraftCompression.cpp src/codec/MinecraftFrameEncoder.cpp src/protocol/MinecraftPacketEncoder.cpp)
    target_link_libraries(m1tmc_tui_tests PRIVATE Threads::Threads ZLIB::ZLIB)
    target_sources(m1tmc_tui_tests PRIVATE src/ui/TuiEntities.cpp src/research/EntityTracker.cpp)
    target_compile_definitions(m1tmc_tui_tests PRIVATE BOOST_ASIO_NO_DEPRECATED)
    if(NOT MSVC)
        target_compile_options(m1tmc_tui_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_tui_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_tui_tests PRIVATE -fsanitize=address,undefined)
    endif()
    add_test(NAME tui_tests COMMAND m1tmc_tui_tests)
    foreach(target m1tmc_packet_history_tests m1tmc_packet_draft_tests m1tmc_tui_tests)
        target_link_libraries(${target} PRIVATE m1tmc_packet_structure)
    endforeach()
    add_executable(m1tmc_packet_structure_tests tests/StructuredPacketTests.cpp)
    target_link_libraries(m1tmc_packet_structure_tests PRIVATE m1tmc_packet_structure)
    if(NOT MSVC)
        target_compile_options(m1tmc_packet_structure_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME packet_structure_tests COMMAND m1tmc_packet_structure_tests)
    add_executable(m1tmc_packet_field_tests tests/PacketFieldEditorTests.cpp)
    target_link_libraries(m1tmc_packet_field_tests PRIVATE m1tmc_packet_structure)
    if(NOT MSVC)
        target_compile_options(m1tmc_packet_field_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME packet_field_tests COMMAND m1tmc_packet_field_tests)
    add_executable(m1tmc_packet_field_map_tests tests/PacketFieldMapTests.cpp)
    target_link_libraries(m1tmc_packet_field_map_tests PRIVATE m1tmc_packet_structure)
    if(NOT MSVC)
        target_compile_options(m1tmc_packet_field_map_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME packet_field_map_tests COMMAND m1tmc_packet_field_map_tests)
    add_executable(m1tmc_packet_interception_tests tests/PacketInterceptionTests.cpp src/control/PacketInterception.cpp src/control/ConsoleCommand.cpp src/control/PacketInjection.cpp src/codec/VarInt.cpp src/codec/PacketReader.cpp src/codec/MinecraftFrameDecoder.cpp src/codec/MinecraftFrameEncoder.cpp src/codec/MinecraftCompression.cpp src/protocol/MinecraftPacketEncoder.cpp src/protocol/MinecraftPacketDecoder.cpp src/protocol/play/PlayPacketDecoder.cpp src/crypto/AesCfb8Cipher.cpp)
    target_include_directories(m1tmc_packet_interception_tests PRIVATE src)
    target_link_libraries(m1tmc_packet_interception_tests PRIVATE m1tmc_packet_structure OpenSSL::Crypto ZLIB::ZLIB)
    if(MSVC)
        target_compile_options(m1tmc_packet_interception_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_packet_interception_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_packet_interception_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_packet_interception_tests PRIVATE -fsanitize=address,undefined)
    endif()
    add_test(NAME packet_interception_tests COMMAND m1tmc_packet_interception_tests)
    add_executable(m1tmc_tui_interception_tests tests/TuiInterceptionTests.cpp src/ui/TuiInterception.cpp src/control/PacketInterception.cpp src/control/ConsoleCommand.cpp src/control/PacketInspection.cpp src/protocol/play/PlayPacketName.cpp src/protocol/play/PlayPacketDecoder.cpp src/codec/PacketReader.cpp src/codec/VarInt.cpp)
    target_sources(m1tmc_tui_interception_tests PRIVATE src/control/PacketHex.cpp src/control/PacketInjection.cpp src/codec/MinecraftCompression.cpp src/codec/MinecraftFrameEncoder.cpp src/protocol/MinecraftPacketEncoder.cpp)
    target_link_libraries(m1tmc_tui_interception_tests PRIVATE m1tmc_packet_structure ZLIB::ZLIB)
    if(MSVC)
        target_compile_options(m1tmc_tui_interception_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_tui_interception_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_tui_interception_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_tui_interception_tests PRIVATE -fsanitize=address,undefined)
    endif()
    add_test(NAME tui_interception_tests COMMAND m1tmc_tui_interception_tests)
    add_executable(m1tmc_capture_reader_tests tests/CaptureReaderTests.cpp src/capture/CaptureReader.cpp src/capture/CaptureInspection.cpp src/capture/PlayPacketCaptureSerializer.cpp src/events/PlayPacketEventSource.cpp src/control/PacketInspection.cpp src/protocol/play/PlayPacketName.cpp src/protocol/play/PlayPacketDecoder.cpp src/protocol/play/PlayPacketObserver.cpp src/protocol/play/PlayPacketTransformer.cpp src/protocol/play/PlayPacketTransformPipeline.cpp src/protocol/play/PlayPacketEncoder.cpp src/protocol/play/rules/ForceDifficultyRule.cpp src/protocol/play/rules/ForceHeldItemSlotRule.cpp src/codec/PacketReader.cpp src/codec/VarInt.cpp)
    target_link_libraries(m1tmc_capture_reader_tests PRIVATE m1tmc_packet_structure nlohmann_json::nlohmann_json)
    if(MSVC)
        target_compile_options(m1tmc_capture_reader_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_capture_reader_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_capture_reader_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_capture_reader_tests PRIVATE -fsanitize=address,undefined)
    endif()
    target_sources(m1tmc_capture_reader_tests PRIVATE src/capture/CaptureAnalysis.cpp src/capture/CaptureComparison.cpp)
    add_test(NAME capture_reader_tests COMMAND m1tmc_capture_reader_tests)
    add_executable(m1tmc_capture_browser_tests tests/CaptureBrowserTests.cpp src/capture/CaptureIndex.cpp src/capture/CaptureReader.cpp src/capture/CaptureInspection.cpp src/ui/CaptureBrowser.cpp src/ui/TuiScripts.cpp src/ui/TerminalUi.cpp src/ui/TuiModel.cpp src/ui/TuiRepeater.cpp src/ui/TuiDocumentEditor.cpp src/ui/TuiInterception.cpp src/ui/TuiByteInspector.cpp src/ui/TerminalLog.cpp src/control/PacketInspection.cpp src/control/PacketHistory.cpp src/control/PacketDraftStore.cpp src/control/DraftWorkspace.cpp src/control/ConsoleCommand.cpp src/control/PacketInterception.cpp src/control/PacketInjection.cpp src/control/PacketHex.cpp src/protocol/play/PlayPacketName.cpp src/protocol/play/PlayPacketDecoder.cpp src/codec/PacketReader.cpp src/codec/VarInt.cpp src/codec/MinecraftCompression.cpp src/codec/MinecraftFrameEncoder.cpp src/protocol/MinecraftPacketEncoder.cpp)
    target_include_directories(m1tmc_capture_browser_tests PRIVATE src ${BOOST_INCLUDE_DIRECTORY})
    target_link_libraries(m1tmc_capture_browser_tests PRIVATE m1tmc_packet_structure nlohmann_json::nlohmann_json ZLIB::ZLIB Threads::Threads)
    target_sources(m1tmc_capture_browser_tests PRIVATE src/ui/TuiEntities.cpp src/research/EntityTracker.cpp)
    target_compile_definitions(m1tmc_capture_browser_tests PRIVATE BOOST_ASIO_NO_DEPRECATED)
    if(MSVC)
        target_compile_options(m1tmc_capture_browser_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_capture_browser_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_capture_browser_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_capture_browser_tests PRIVATE -fsanitize=address,undefined)
    endif()
    target_sources(m1tmc_capture_browser_tests PRIVATE src/capture/CaptureAnalysis.cpp src/capture/CaptureComparison.cpp)
    add_test(NAME capture_browser_tests COMMAND m1tmc_capture_browser_tests)
    add_executable(m1tmc_entity_browser_tests tests/TuiEntitiesTests.cpp src/ui/TuiEntities.cpp src/research/EntityTracker.cpp src/ui/TerminalUi.cpp src/ui/TuiModel.cpp src/ui/TuiScripts.cpp src/ui/TuiInterception.cpp src/ui/TuiByteInspector.cpp src/ui/TuiRepeater.cpp src/ui/TuiDocumentEditor.cpp src/ui/TerminalLog.cpp src/control/DraftWorkspace.cpp src/control/PacketDraftStore.cpp src/control/PacketInjection.cpp src/control/PacketHistory.cpp src/control/PacketInspection.cpp src/control/PacketInterception.cpp src/control/PacketHex.cpp src/control/ConsoleCommand.cpp src/protocol/play/PlayPacketName.cpp src/protocol/play/PlayPacketDecoder.cpp src/codec/PacketReader.cpp src/codec/VarInt.cpp src/codec/MinecraftCompression.cpp src/codec/MinecraftFrameEncoder.cpp src/protocol/MinecraftPacketEncoder.cpp)
    target_include_directories(m1tmc_entity_browser_tests PRIVATE src ${BOOST_INCLUDE_DIRECTORY})
    target_link_libraries(m1tmc_entity_browser_tests PRIVATE m1tmc_packet_structure ZLIB::ZLIB Threads::Threads)
    target_compile_definitions(m1tmc_entity_browser_tests PRIVATE BOOST_ASIO_NO_DEPRECATED)
    if(MSVC)
        target_compile_options(m1tmc_entity_browser_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_entity_browser_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_entity_browser_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_entity_browser_tests PRIVATE -fsanitize=address,undefined)
    endif()
    add_test(NAME entity_browser_tests COMMAND m1tmc_entity_browser_tests)
    add_executable(m1tmc_entity_packet_tests tests/TuiEntityPacketTests.cpp src/ui/TuiEntities.cpp src/research/EntityTracker.cpp src/ui/TerminalUi.cpp src/ui/TuiModel.cpp src/ui/TuiScripts.cpp src/ui/TuiInterception.cpp src/ui/TuiByteInspector.cpp src/ui/TuiRepeater.cpp src/ui/TuiDocumentEditor.cpp src/ui/TerminalLog.cpp src/control/DraftWorkspace.cpp src/control/PacketDraftStore.cpp src/control/PacketInjection.cpp src/control/PacketHistory.cpp src/control/PacketInspection.cpp src/control/PacketInterception.cpp src/control/PacketHex.cpp src/control/ConsoleCommand.cpp src/protocol/play/PlayPacketName.cpp src/protocol/play/PlayPacketDecoder.cpp src/codec/PacketReader.cpp src/codec/VarInt.cpp src/codec/MinecraftCompression.cpp src/codec/MinecraftFrameEncoder.cpp src/protocol/MinecraftPacketEncoder.cpp)
    target_include_directories(m1tmc_entity_packet_tests PRIVATE src ${BOOST_INCLUDE_DIRECTORY})
    target_link_libraries(m1tmc_entity_packet_tests PRIVATE m1tmc_packet_structure ZLIB::ZLIB Threads::Threads)
    target_compile_definitions(m1tmc_entity_packet_tests PRIVATE BOOST_ASIO_NO_DEPRECATED)
    if(MSVC)
        target_compile_options(m1tmc_entity_packet_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_entity_packet_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_entity_packet_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_entity_packet_tests PRIVATE -fsanitize=address,undefined)
    endif()
    add_test(NAME entity_packet_tests COMMAND m1tmc_entity_packet_tests)
    add_executable(m1tmc_fingerprint_browser_tests tests/TuiFingerprintTests.cpp src/ui/TuiEntities.cpp src/research/EntityTracker.cpp src/ui/TerminalUi.cpp src/ui/TuiModel.cpp src/ui/TuiScripts.cpp src/ui/TuiInterception.cpp src/ui/TuiByteInspector.cpp src/ui/TuiRepeater.cpp src/ui/TuiDocumentEditor.cpp src/ui/TerminalLog.cpp src/control/DraftWorkspace.cpp src/control/PacketDraftStore.cpp src/control/PacketInjection.cpp src/control/PacketHistory.cpp src/control/PacketInspection.cpp src/control/PacketInterception.cpp src/control/PacketHex.cpp src/control/ConsoleCommand.cpp src/protocol/play/PlayPacketName.cpp src/protocol/play/PlayPacketDecoder.cpp src/codec/PacketReader.cpp src/codec/VarInt.cpp src/codec/MinecraftCompression.cpp src/codec/MinecraftFrameEncoder.cpp src/protocol/MinecraftPacketEncoder.cpp)
    target_include_directories(m1tmc_fingerprint_browser_tests PRIVATE src ${BOOST_INCLUDE_DIRECTORY})
    target_link_libraries(m1tmc_fingerprint_browser_tests PRIVATE m1tmc_packet_structure ZLIB::ZLIB Threads::Threads)
    target_compile_definitions(m1tmc_fingerprint_browser_tests PRIVATE BOOST_ASIO_NO_DEPRECATED)
    if(MSVC)
        target_compile_options(m1tmc_fingerprint_browser_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_fingerprint_browser_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_fingerprint_browser_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_fingerprint_browser_tests PRIVATE -fsanitize=address,undefined)
    endif()
    add_test(NAME fingerprint_browser_tests COMMAND m1tmc_fingerprint_browser_tests)
    foreach(target IN ITEMS m1tmc_tui_tests m1tmc_capture_browser_tests m1tmc_entity_browser_tests m1tmc_entity_packet_tests m1tmc_fingerprint_browser_tests)
        target_link_libraries(${target} PRIVATE m1tmc_mutation_ui)
        target_sources(${target} PRIVATE src/ui/TuiFingerprint.cpp src/research/FingerprintCollector.cpp src/research/FingerprintContext.cpp src/research/CommandEvidence.cpp src/research/FingerprintAnalysis.cpp src/research/FingerprintSignatures.cpp src/research/FingerprintArchive.cpp src/research/FingerprintComparison.cpp src/control/FingerprintInspection.cpp)
        target_link_libraries(${target} PRIVATE nlohmann_json::nlohmann_json OpenSSL::Crypto)
    endforeach()
    add_executable(m1tmc_capture_comparison_tests tests/CaptureComparisonTests.cpp src/capture/CaptureComparison.cpp src/capture/CaptureReader.cpp src/capture/CaptureAnalysis.cpp src/control/PacketInspection.cpp src/protocol/play/PlayPacketName.cpp src/protocol/play/PlayPacketDecoder.cpp src/codec/PacketReader.cpp src/codec/VarInt.cpp)
    target_link_libraries(m1tmc_capture_comparison_tests PRIVATE m1tmc_packet_structure nlohmann_json::nlohmann_json)
    if(MSVC)
        target_compile_options(m1tmc_capture_comparison_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(m1tmc_capture_comparison_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_capture_comparison_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_capture_comparison_tests PRIVATE -fsanitize=address,undefined)
    endif()
    add_test(NAME capture_comparison_tests COMMAND m1tmc_capture_comparison_tests)
endif()

if(BUILD_TESTING)
    add_executable(m1tmc_protocol_coverage_tests tests/ProtocolCoverageTests.cpp)
    target_link_libraries(m1tmc_protocol_coverage_tests PRIVATE m1tmc_packet_structure)
    add_test(NAME protocol_coverage_tests COMMAND m1tmc_protocol_coverage_tests)
endif()

if(BUILD_TESTING)
    add_executable(m1tmc_nbt_inspection_tests tests/NbtInspectionTests.cpp)
    target_link_libraries(m1tmc_nbt_inspection_tests PRIVATE m1tmc_packet_structure)
    if(NOT MSVC)
        target_compile_options(m1tmc_nbt_inspection_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_nbt_inspection_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    endif()
    add_test(NAME nbt_inspection_tests COMMAND m1tmc_nbt_inspection_tests)
endif()

if(BUILD_TESTING)
    add_executable(m1tmc_packet_document_tests tests/PacketDocumentTests.cpp)
    target_link_libraries(m1tmc_packet_document_tests PRIVATE m1tmc_packet_structure nlohmann_json::nlohmann_json)
    if(NOT MSVC)
        target_compile_options(m1tmc_packet_document_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME packet_document_tests COMMAND m1tmc_packet_document_tests)

    add_executable(m1tmc_nbt_field_tests tests/NbtFieldEditorTests.cpp)
    target_link_libraries(m1tmc_nbt_field_tests PRIVATE m1tmc_packet_structure)
    if(NOT MSVC)
        target_compile_options(m1tmc_nbt_field_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_nbt_field_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    endif()
    add_test(NAME nbt_field_tests COMMAND m1tmc_nbt_field_tests)
endif()

if(BUILD_TESTING)
    add_executable(m1tmc_custom_payload_tests tests/CustomPayloadTests.cpp)
    target_link_libraries(m1tmc_custom_payload_tests PRIVATE m1tmc_packet_structure)
    if(NOT MSVC)
        target_compile_options(m1tmc_custom_payload_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_custom_payload_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    endif()
    add_test(NAME custom_payload_tests COMMAND m1tmc_custom_payload_tests)
endif()

if(BUILD_TESTING)
    add_executable(m1tmc_experiment_tests tests/ExperimentTests.cpp src/control/PacketReplacement.cpp src/control/PacketInjection.cpp src/codec/MinecraftFrameEncoder.cpp src/codec/MinecraftCompression.cpp src/protocol/MinecraftPacketEncoder.cpp src/control/ExperimentFlow.cpp src/control/ExperimentValue.cpp src/control/ExperimentRunner.cpp src/control/ExperimentScript.cpp src/control/ConsoleCommand.cpp src/protocol/play/PlayPacketDecoder.cpp src/codec/PacketReader.cpp src/codec/VarInt.cpp)
    target_include_directories(m1tmc_experiment_tests PRIVATE src "${BOOST_INCLUDE_DIRECTORY}")
    target_link_libraries(m1tmc_experiment_tests PRIVATE Threads::Threads m1tmc_packet_structure ZLIB::ZLIB)
    if(NOT MSVC)
        target_compile_options(m1tmc_experiment_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(M1TMC_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(m1tmc_experiment_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(m1tmc_experiment_tests PRIVATE -fsanitize=address,undefined)
    endif()
    add_test(NAME experiment_tests COMMAND m1tmc_experiment_tests)
endif()
