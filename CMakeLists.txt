# SPDX-License-Identifier: MPL-2.0

cmake_minimum_required(VERSION 3.20)

if(CMAKE_HOST_APPLE AND NOT CMAKE_OSX_DEPLOYMENT_TARGET AND "$ENV{MACOSX_DEPLOYMENT_TARGET}" STREQUAL "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "13.3" CACHE STRING "Minimum macOS deployment version" FORCE)
endif()

project(m1tmc VERSION 0.1.3 LANGUAGES CXX)

include(GNUInstallDirs)
include(cmake/EngineApi.cmake)

install(FILES LICENSE THIRD_PARTY_NOTICES.md DESTINATION ".")
install(FILES third_party/minecraft-data/LICENSE DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/licenses/m1tmc/minecraft-data")

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)

if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

set(FASTFLOAT_TEST OFF CACHE BOOL "" FORCE)
set(FASTFLOAT_BENCHMARKS OFF CACHE BOOL "" FORCE)
set(FASTFLOAT_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(fast_float
    URL https://codeload.github.com/fastfloat/fast_float/tar.gz/refs/tags/v8.4.0
    URL_HASH SHA256=0bf4277827259720028bbef6c11d400f07482608bea5952b289baaef6af141a4
)
FetchContent_MakeAvailable(fast_float)
install(FILES
    "${fast_float_SOURCE_DIR}/LICENSE-APACHE"
    "${fast_float_SOURCE_DIR}/LICENSE-BOOST"
    "${fast_float_SOURCE_DIR}/LICENSE-MIT"
    DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/licenses/m1tmc/fast_float"
)

if(APPLE)
    include(cmake/MacOS.cmake)
endif()

if(WIN32 AND (NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR NOT MSVC))
    message(FATAL_ERROR "Windows builds require ClangCL with the MSVC standard library (-T ClangCL); cl.exe cannot compile the embedded schema literals.")
endif()

find_path(BOOST_INCLUDE_DIRECTORY boost/asio.hpp REQUIRED)
find_package(Threads REQUIRED)
find_package(nlohmann_json REQUIRED)
find_package(OpenSSL REQUIRED COMPONENTS Crypto SSL)
find_package(SQLite3 3.38 REQUIRED)
find_package(ZLIB REQUIRED)

option(M1TMC_BUILD_TUI "Build the Community CLI and terminal interface" ON)

if(M1TMC_BUILD_TUI)
    find_package(ftxui 7.0.3 EXACT CONFIG QUIET)

    if(NOT ftxui_FOUND)
        message(STATUS "FTXUI 7.0.3 package not found; using FetchContent (source download requires GitHub access)")
        set(FTXUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(FTXUI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        set(FTXUI_BUILD_DOCS OFF CACHE BOOL "" FORCE)
        set(FTXUI_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
        FetchContent_Declare(ftxui
            URL https://github.com/ArthurSonzogni/FTXUI/archive/refs/tags/v7.0.3.tar.gz
            URL_HASH SHA256=e7c62ffe19009759821b4f0f8df7f2a6fb83784c3a9f1477d81f56d3ee723c88
        )
        FetchContent_MakeAvailable(ftxui)
        install(FILES "${ftxui_SOURCE_DIR}/LICENSE" DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/licenses/m1tmc/ftxui")
    else()
        message(STATUS "Using installed FTXUI 7.0.3: ${ftxui_DIR}")
        install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ftxui/LICENSE" DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/licenses/m1tmc/ftxui")
    endif()
endif()

option(M1TMC_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
include(CTest)
option(M1TMC_BUILD_TESTS "Build Community test suites" ${BUILD_TESTING})

add_library(m1tmc_build_options INTERFACE)
target_compile_definitions(m1tmc_build_options INTERFACE BOOST_ASIO_NO_DEPRECATED)

if(MSVC)
    target_compile_definitions(m1tmc_build_options INTERFACE _USE_DETAILED_FUNCTION_NAME_IN_SOURCE_LOCATION=0)
    target_compile_options(m1tmc_build_options INTERFACE /W4 /permissive- /utf-8 /Zc:__cplusplus)
else()
    target_compile_options(m1tmc_build_options INTERFACE -Wall -Wextra -Wpedantic)
endif()

if(WIN32)
    target_compile_definitions(m1tmc_build_options INTERFACE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00 _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(m1tmc_build_options INTERFACE ws2_32 mswsock advapi32 bcrypt)

    if(MSVC)
        target_link_options(m1tmc_build_options INTERFACE /STACK:8388608)
    endif()

    set(M1TMC_FILES_SOURCE src/platform/FilesWindows.cpp)
    set(M1TMC_TERMINAL_SOURCE src/ui/terminal/TerminalIoWindows.cpp)
else()
    set(M1TMC_FILES_SOURCE src/platform/FilesPosix.cpp)
    set(M1TMC_TERMINAL_SOURCE src/ui/terminal/TerminalIoPosix.cpp)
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

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/src/protocol/data/EntityTypes.json" M1TMC_ENTITY_TYPES)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/protocol/data/EntityTypes.json")
configure_file("src/protocol/data/EntityTypeData.hpp.in" "generated/EntityTypeData.hpp" @ONLY)

set(M1TMC_ENTITY_REFERENCE_PINS "${CMAKE_CURRENT_SOURCE_DIR}/data-generation/EntityReferenceSources.json")
file(READ "${M1TMC_ENTITY_REFERENCE_PINS}" M1TMC_ENTITY_REFERENCE_SOURCES)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${M1TMC_ENTITY_REFERENCE_PINS}")
set(M1TMC_ENTITY_REFERENCE_INPUT_HASHES "")

foreach(source IN ITEMS ExtractGeometry.java GenerateEntityReferences.py GenerateLegacyMappings.py LegacyGeometryMappings.json)
    set(source_path "${CMAKE_CURRENT_SOURCE_DIR}/data-generation/${source}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source_path}")

    file(SHA256 "${source_path}" source_hash)
    string(APPEND M1TMC_ENTITY_REFERENCE_INPUT_HASHES "${source_hash}")
endforeach()

string(SHA256 M1TMC_ENTITY_REFERENCE_EXTRACTOR_SHA256 "${M1TMC_ENTITY_REFERENCE_INPUT_HASHES}")
file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/data-generation/ExtractGeometry.java" M1TMC_ENTITY_REFERENCE_JAVA_SHA256)
configure_file("src/protocol/data/EntityReferenceSources.hpp.in" "generated/EntityReferenceSources.hpp" @ONLY)

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/src/protocol/data/BlockStates.json.gz" M1TMC_BLOCK_STATES HEX)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/protocol/data/BlockStates.json.gz")
string(REGEX REPLACE "(..)" "0x\\1," M1TMC_BLOCK_STATES "${M1TMC_BLOCK_STATES}")
configure_file("src/protocol/data/BlockStateData.hpp.in" "generated/BlockStateData.hpp" @ONLY)

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/translations/en.json" M1TMC_ENGLISH_CATALOG HEX)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/translations/en.json")
string(REPEAT "[0-9a-f][0-9a-f]" 16 M1TMC_ENGLISH_CATALOG_LINE)
string(REGEX REPLACE "(${M1TMC_ENGLISH_CATALOG_LINE})" "\\1\n" M1TMC_ENGLISH_CATALOG "${M1TMC_ENGLISH_CATALOG}")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "'\\\\x\\1'," M1TMC_ENGLISH_CATALOG "${M1TMC_ENGLISH_CATALOG}")
string(REPLACE "\n" "\n    " M1TMC_ENGLISH_CATALOG "${M1TMC_ENGLISH_CATALOG}")
set(M1TMC_ENGLISH_CATALOG "    ${M1TMC_ENGLISH_CATALOG}")
configure_file("src/ui/localization/EnglishCatalog.hpp.in" "generated/EnglishCatalog.hpp" @ONLY)
install(DIRECTORY translations/ DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/m1tmc/translations" FILES_MATCHING PATTERN "*.json")

add_library(m1tmc_core STATIC
    src/ui/localization/Localization.cpp
    ${M1TMC_FILES_SOURCE}
    src/codec/Binary.cpp
    src/codec/FloatParsing.cpp
    src/codec/Hex.cpp
    src/codec/MinecraftCompression.cpp
    src/codec/MinecraftFrameDecoder.cpp
    src/codec/MinecraftFrameEncoder.cpp
    src/codec/PacketReader.cpp
    src/codec/Utf8.cpp
    src/codec/VarInt.cpp
    src/crypto/Crypto.cpp
    src/platform/Files.cpp
    src/protocol/BlockGeometry.cpp
    src/protocol/BlockState.cpp
    src/protocol/ChunkPacketDecoder.cpp
    src/protocol/CustomPayloadSchemas.cpp
    src/protocol/EntityType.cpp
    src/protocol/GeometryData.cpp
    src/protocol/HandshakePacketDecoder.cpp
    src/protocol/HandshakePacketEncoder.cpp
    src/protocol/LocalEntityReference.cpp
    src/protocol/LocalGeometry.cpp
    src/protocol/MinecraftPacketDecoder.cpp
    src/protocol/InterfacePackets.cpp
    src/protocol/MenuPackets.cpp
    src/protocol/DisplayPackets.cpp
    src/protocol/EffectPackets.cpp
    src/protocol/MinecraftPacketEncoder.cpp
    src/protocol/NbtDocument.cpp
    src/protocol/PacketCatalog.cpp
    src/protocol/PacketDocumentEditor.cpp
    src/protocol/PacketFieldEditor.cpp
    src/protocol/PacketFieldMap.cpp
    src/protocol/PacketFields.cpp
    src/protocol/PacketFieldCapabilities.cpp
    src/protocol/PacketJsonEditor.cpp
    src/protocol/PacketValidation.cpp
    src/protocol/ProtocolCoverage.cpp
    src/protocol/ProtocolCoverageCommand.cpp
    src/protocol/PlayPacketLayouts.cpp
    src/protocol/ProtocolVersion.cpp
    src/protocol/StructuredPacketDecoder.cpp
    src/protocol/WorldRegistryDecoder.cpp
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
    PRIVATE FastFloat::fast_float OpenSSL::Crypto ZLIB::ZLIB Threads::Threads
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

function(m1tmc_windows_version target product)
    set(resource "${CMAKE_CURRENT_BINARY_DIR}/${target}-version.rc")
    configure_file("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/cmake/Version.rc.in" "${resource}" @ONLY)
    target_sources(${target} PRIVATE "${resource}")
endfunction()

add_executable(m1tmc-geometry data-generation/GeometryTool.cpp)
if(WIN32)
    m1tmc_windows_version(m1tmc-geometry "m1tmc Geometry")
endif()
target_link_libraries(m1tmc-geometry PRIVATE m1tmc_core)
set_target_properties(m1tmc-geometry PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
foreach(geometry_source IN ITEMS GeometrySetup.java ExtractGeometry.java LegacyGeometryMappings.json)
    configure_file("data-generation/${geometry_source}" "${CMAKE_BINARY_DIR}/geometry/${geometry_source}" COPYONLY)
    install(FILES "data-generation/${geometry_source}" DESTINATION "${CMAKE_INSTALL_BINDIR}/geometry")
endforeach()
install(TARGETS m1tmc-geometry RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")

add_library(m1tmc_research STATIC
    src/research/entities/EntityGeometry.cpp
    src/research/entities/EntityLifecycle.cpp
    src/research/entities/EntityMetadata.cpp
    src/research/entities/EntityObservations.cpp
    src/research/entities/EntityPosition.cpp
    src/research/entities/EntitySnapshots.cpp
    src/research/entities/EntityTracker.cpp
    src/research/entities/EntityViewpoint.cpp
    src/research/entities/ObservedViewpoint.cpp
    src/research/fingerprints/CommandEvidence.cpp
    src/research/fingerprints/FingerprintAnalysis.cpp
    src/research/fingerprints/FingerprintArchive.cpp
    src/research/fingerprints/FingerprintCollector.cpp
    src/research/fingerprints/FingerprintComparison.cpp
    src/research/fingerprints/FingerprintPresentation.cpp
    src/research/fingerprints/FingerprintContext.cpp
    src/research/fingerprints/FingerprintGameplay.cpp
    src/research/fingerprints/FingerprintSignatures.cpp
    src/research/world/WorldActivity.cpp
    src/research/world/WorldChunks.cpp
    src/research/world/WorldDimension.cpp
    src/research/world/WorldGeometry.cpp
    src/research/world/WorldPicking.cpp
    src/research/world/WorldQueries.cpp
    src/research/world/WorldTarget.cpp
    src/research/world/WorldTerrain.cpp
    src/research/world/WorldTracker.cpp
)
target_link_libraries(m1tmc_research PUBLIC m1tmc_events)

add_library(m1tmc_workbench STATIC
    src/capture/CaptureAnalysis.cpp
    src/capture/CaptureComparison.cpp
    src/capture/CaptureEntities.cpp
    src/capture/CaptureIndex.cpp
    src/capture/CaptureInspection.cpp
    src/capture/CaptureInspectionOptions.cpp
    src/capture/CapturePayload.cpp
    src/capture/CaptureProfile.cpp
    src/capture/CaptureReader.cpp
    src/capture/CaptureRecord.cpp
    src/capture/PlayPacketCaptureOptions.cpp
    src/capture/PlayPacketCaptureSerializer.cpp
    src/capture/PlayPacketCaptureWriter.cpp
    src/control/EntityAliases.cpp
    src/control/PacketInjection.cpp
    src/control/MinecraftInterface.cpp
    src/control/InventoryMenu.cpp
    src/control/WorldVisual.cpp
    src/control/MinecraftVisuals.cpp
    src/control/MinecraftEffects.cpp
    src/control/MinecraftOptions.cpp
    src/control/ProxyConnection.cpp
    src/control/testing/PacketTestRun.cpp
    src/control/testing/PacketTestRunAnalysis.cpp
    src/control/testing/PacketTestRunDescription.cpp
    src/control/testing/PacketTestRunFiles.cpp
    src/control/drafts/DraftWorkspace.cpp
    src/control/drafts/PacketDraftStore.cpp
    src/control/programs/ProgramEntityValue.cpp
    src/control/programs/ProgramExpression.cpp
    src/control/programs/InventoryObservation.cpp
    src/control/programs/RegionObservation.cpp
    src/control/programs/NativeLibrary.cpp
    src/control/programs/NativeBinary.cpp
    src/control/programs/NativeCollections.cpp
    src/control/programs/NativeEncoding.cpp
    src/control/programs/NativeNumbers.cpp
    src/control/programs/NativeText.cpp
    src/control/programs/NativeTime.cpp
    src/control/programs/ProgramFlow.cpp
    src/control/programs/ProgramRegion.cpp
    src/control/programs/ProgramEvents.cpp
    src/control/programs/ProgramStorage.cpp
    src/control/programs/ProgramOperations.cpp
    src/control/programs/TemporalHistory.cpp
    src/control/programs/DeliveryQueue.cpp
    src/control/programs/Webhook.cpp
    src/control/programs/ProgramRunner.cpp
    src/control/programs/Program.cpp
    src/control/programs/ProgramTrace.cpp
    src/control/programs/ProgramValue.cpp
    src/control/programs/PacketFieldObservations.cpp
    src/control/fingerprints/FingerprintCommands.cpp
    src/control/fingerprints/FingerprintInspection.cpp
    src/control/inspection/PacketByteInspection.cpp
    src/control/inspection/PacketHex.cpp
    src/control/inspection/PacketHistory.cpp
    src/control/inspection/PacketInspection.cpp
    src/control/interception/InterceptionRules.cpp
    src/control/interception/PacketInterception.cpp
    src/control/interception/PacketReplacement.cpp
    src/control/interception/PacketReplacementRules.cpp
    src/control/variations/PacketVariationWorkspace.cpp
    src/control/variations/PacketVariation.cpp
    src/control/variations/PacketVariantArchive.cpp
    src/control/variations/PacketVariantInspection.cpp
)
target_link_libraries(m1tmc_workbench PUBLIC m1tmc_research PRIVATE SQLite::SQLite3 OpenSSL::SSL ZLIB::ZLIB)

if(WIN32)
    target_sources(m1tmc_workbench PRIVATE src/capture/CaptureInputWindows.cpp)
endif()

add_library(m1tmc_transport STATIC
    src/transport/ProxyServer.cpp
    src/transport/ProxyServerSessions.cpp
    src/transport/ProxySession.cpp
    src/transport/ProxySessionDrafts.cpp
    src/transport/ProxySessionInterception.cpp
    src/transport/ProxySessionLogin.cpp
    src/transport/ProxySessionObservations.cpp
    src/transport/ProxySessionProtocol.cpp
    src/transport/ProxySessionRelay.cpp
    src/transport/ProxySessionReplacements.cpp
    src/transport/ProxySessionWrites.cpp
    src/transport/ProxySessionInterface.cpp
)
target_link_libraries(m1tmc_transport PUBLIC m1tmc_agent m1tmc_workbench)

add_library(m1tmc_connection STATIC
    src/app/ConnectionExecution.cpp
    src/app/ConnectionObservations.cpp
    src/app/ConnectionService.cpp
    src/app/ConnectionWorld.cpp
    src/app/EntityReferencePreparation.cpp
    src/platform/ProcessTree.cpp
    src/app/PacketLogging.cpp
    src/app/ProxyOptions.cpp
    src/app/ProxySettings.cpp
)
target_link_libraries(m1tmc_connection PUBLIC m1tmc_transport)
target_compile_definitions(m1tmc_connection PRIVATE
    M1TMC_GEOMETRY_DEV_DIRECTORY="${CMAKE_BINARY_DIR}/geometry"
    M1TMC_GEOMETRY_DEV_AGENT="${CMAKE_CURRENT_SOURCE_DIR}/agent/build/libs/m1tmc-agent.jar"
)
set_property(TARGET m1tmc_connection PROPERTY M1TMC_ENGINE_API_VERSION "${M1TMC_ENGINE_API_VERSION}")

if(M1TMC_BUILD_TUI)
    add_library(m1tmc_ui STATIC
        ${M1TMC_TERMINAL_SOURCE}
        src/ui/TuiHelp.cpp
        src/ui/TuiModel.cpp
        src/ui/TuiModelView.cpp
        src/ui/TuiPreferences.cpp
        src/ui/TuiWorkspace.cpp
        src/ui/TuiWorkspaceInput.cpp
        src/ui/TuiWorkspaceMouse.cpp
        src/ui/TuiWorkspaceView.cpp
        src/ui/components/TuiByteInspector.cpp
        src/ui/components/TuiByteInspectorView.cpp
        src/ui/components/TuiDocumentEditor.cpp
        src/ui/components/TuiPacketTestStyle.cpp
        src/ui/components/TuiFieldInput.cpp
        src/ui/components/TuiLayout.cpp
        src/ui/components/TuiListViewports.cpp
        src/ui/components/TuiPacketPresentation.cpp
        src/ui/components/TuiTextInput.cpp
        src/ui/terminal/TerminalLog.cpp
        src/ui/terminal/TerminalLogView.cpp
        src/ui/terminal/TerminalUi.cpp
        src/ui/workspaces/CaptureBrowser.cpp
        src/ui/workspaces/CaptureBrowserView.cpp
        src/ui/workspaces/TuiTestResults.cpp
        src/ui/workspaces/TuiTestResultsView.cpp
        src/ui/workspaces/TuiCaptureFiles.cpp
        src/ui/workspaces/TuiConnection.cpp
        src/ui/workspaces/TuiConnectionView.cpp
        src/ui/workspaces/TuiEntities.cpp
        src/ui/workspaces/TuiEntitiesView.cpp
        src/ui/workspaces/TuiFingerprint.cpp
        src/ui/workspaces/TuiFingerprintView.cpp
        src/ui/workspaces/TuiInterception.cpp
        src/ui/workspaces/TuiInterceptionView.cpp
        src/ui/workspaces/TuiPacketTesting.cpp
        src/ui/workspaces/TuiPacketTestingControls.cpp
        src/ui/workspaces/TuiPacketTestingView.cpp
        src/ui/workspaces/TuiPacketCatalog.cpp
        src/ui/workspaces/TuiRepeater.cpp
        src/ui/workspaces/TuiRepeaterView.cpp
        src/ui/workspaces/TuiScripts.cpp
        src/ui/workspaces/TuiScriptsView.cpp
    )
    target_include_directories(m1tmc_ui PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_link_libraries(m1tmc_ui PUBLIC m1tmc_workbench ftxui::component)

    add_library(m1tmc_app STATIC
        src/app/ProxyApplication.cpp
        src/app/ProxyApplicationWorkspaces.cpp
    )
    target_link_libraries(m1tmc_app PUBLIC m1tmc_connection m1tmc_ui)

    add_executable(m1tmc src/main.cpp)
    target_compile_definitions(m1tmc PRIVATE M1TMC_VERSION="${PROJECT_VERSION}")
    target_compile_definitions(m1tmc_ui PRIVATE M1TMC_VERSION="${PROJECT_VERSION}")
    if(WIN32)
        m1tmc_windows_version(m1tmc "m1tmc Community")
    endif()
    target_link_libraries(m1tmc PRIVATE m1tmc_app)

    if(WIN32 AND MSVC)
        target_link_options(m1tmc PRIVATE "/MANIFEST:EMBED" "/MANIFESTINPUT:${CMAKE_CURRENT_SOURCE_DIR}/cmake/Windows.manifest")
    endif()

    install(TARGETS m1tmc RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
    install(FILES README.md DESTINATION ".")
    install(FILES
        docs/m1tmc-logo-light.svg
        docs/m1tmc-logo-dark.svg
        docs/m1tmc-community.png
        DESTINATION docs
    )
endif()

if(BUILD_TESTING AND M1TMC_BUILD_TESTS)
    add_subdirectory(tests)
endif()
