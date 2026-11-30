# SPDX-License-Identifier: MPL-2.0

set(M1TMC_QUICKJS_SOURCE "${CMAKE_CURRENT_LIST_DIR}/../third_party/quickjs-ng")

function(m1tmc_add_quickjs)
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    set(BUILD_SHARED_LIBS OFF)
    set(QJS_BUILD_LIBC OFF)
    set(QJS_ENABLE_INSTALL OFF)
    set(QJS_BUILD_EXAMPLES OFF)
    set(QJS_ENABLE_ASAN "${M1TMC_ENABLE_SANITIZERS}")
    set(QJS_ENABLE_UBSAN "${M1TMC_ENABLE_SANITIZERS}")

    add_subdirectory("${M1TMC_QUICKJS_SOURCE}" "${CMAKE_CURRENT_BINARY_DIR}/quickjs-ng" EXCLUDE_FROM_ALL)
endfunction()

m1tmc_add_quickjs()

add_library(m1tmc_javascript STATIC
    src/scripting/JavaScriptBindings.cpp
    src/scripting/JavaScriptEngine.cpp
    src/scripting/JavaScriptModules.cpp
    src/scripting/JavaScriptRuntime.cpp
)

file(READ "${CMAKE_CURRENT_LIST_DIR}/../src/scripting/AsyncRuntime.js" M1TMC_JAVASCRIPT_ASYNC)
file(READ "${CMAKE_CURRENT_LIST_DIR}/../src/scripting/ValueTransfer.js" M1TMC_JAVASCRIPT_VALUE_TRANSFER)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_LIST_DIR}/../src/scripting/AsyncRuntime.js"
    "${CMAKE_CURRENT_LIST_DIR}/../src/scripting/ValueTransfer.js"
)
configure_file("${CMAKE_CURRENT_LIST_DIR}/../src/scripting/JavaScriptSources.hpp.in" "generated/JavaScriptSources.hpp" @ONLY)

target_include_directories(m1tmc_javascript PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(m1tmc_javascript PUBLIC m1tmc_events PRIVATE qjs)

install(FILES "${M1TMC_QUICKJS_SOURCE}/LICENSE" "${M1TMC_QUICKJS_SOURCE}/UNICODE-LICENSE" DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/licenses/m1tmc/quickjs-ng")
