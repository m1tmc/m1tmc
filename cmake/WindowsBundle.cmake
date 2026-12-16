# SPDX-License-Identifier: MPL-2.0

add_compile_options("/clang:-ffile-prefix-map=${VCPKG_INSTALLED_DIR}=dependencies")
add_link_options(/Brepro /PDBALTPATH:%_PDB%)

function(use_installed_agent)
    get_target_property(definitions m1tmc_connection COMPILE_DEFINITIONS)
    list(FILTER definitions EXCLUDE REGEX "^M1TMC_GEOMETRY_DEV_(DIRECTORY|AGENT)=")
    set_property(TARGET m1tmc_connection PROPERTY COMPILE_DEFINITIONS "${definitions}")
    target_compile_definitions(m1tmc_connection PRIVATE M1TMC_GEOMETRY_DEV_DIRECTORY="" M1TMC_GEOMETRY_DEV_AGENT="")
endfunction()

cmake_language(DEFER CALL use_installed_agent)
