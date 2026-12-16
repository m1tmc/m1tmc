# SPDX-License-Identifier: MPL-2.0

add_compile_options("/clang:-ffile-prefix-map=${VCPKG_INSTALLED_DIR}=dependencies")
add_link_options(/Brepro /PDBALTPATH:%_PDB%)

include("${CMAKE_CURRENT_LIST_DIR}/InstalledAgent.cmake")
