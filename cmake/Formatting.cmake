function(m1tmc_add_format_targets source_directory)
    find_package(Python3 QUIET COMPONENTS Interpreter)
    find_program(M1TMC_CLANG_FORMAT clang-format)
    if(NOT Python3_Interpreter_FOUND OR NOT M1TMC_CLANG_FORMAT)
        return()
    endif()
    set(format_script "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../scripts/format.py")
    foreach(action IN ITEMS format check-format)
        set(arguments --root "${source_directory}" --clang-format "${M1TMC_CLANG_FORMAT}")
        if(action STREQUAL "format")
            list(APPEND arguments --write)
        endif()
        add_custom_target(${action}
            COMMAND "${Python3_EXECUTABLE}" "${format_script}" ${arguments}
            WORKING_DIRECTORY "${source_directory}"
            VERBATIM
        )
    endforeach()
endfunction()
