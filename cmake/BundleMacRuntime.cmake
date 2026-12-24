# SPDX-License-Identifier: Apache-2.0
#
# Makes an installed executable on macOS independent of Homebrew: copies every shared library that it needs
# from there, and those that these need, into <prefix>/lib, names them relative to the executable, and signs
# what it changed. Without this the package starts only where the same libraries are installed.
#
# The libraries stay shared ones, loaded in the same order as in the build. Linking the C++ runtime in
# instead does not work: Apple's own libraries then call `operator new` of the executable before it is
# ready, and the program ends at its start.
#
# Included by the install script, which sets:
#   ENDO_EXECUTABLE   the installed executable, <prefix>/bin/<name>
#   ENDO_SEARCH_DIRS  where to look for a library that is named with @rpath

# An install script runs with whatever policies the caller has, and IN_LIST needs a newer one than none.
cmake_policy(VERSION 3.26)

# A library under one of these, or one that has to be searched for, does not come with macOS.
set(_foreign "^(/opt/homebrew/|/usr/local/|@rpath/|@loader_path/)")

function(endo_bundle_run)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE _result OUTPUT_VARIABLE _output ERROR_VARIABLE _error)
    if(NOT _result EQUAL 0)
        message(FATAL_ERROR "bundle: '${ARGN}' failed (${_result}):\n${_error}")
    endif()
    set(_endo_output "${_output}" PARENT_SCOPE)
endfunction()

# The libraries that a file needs, without the name of the file itself, which otool lists for a library.
function(endo_needed_libraries file result)
    endo_bundle_run(otool -L "${file}")
    string(REGEX MATCHALL "\n\t[^\n]+ \\(compatibility" _lines "${_endo_output}")
    set(_libraries "")
    foreach(_line IN LISTS _lines)
        string(REGEX REPLACE "^\n\t(.+) \\(compatibility$" "\\1" _library "${_line}")
        list(APPEND _libraries "${_library}")
    endforeach()
    if(file MATCHES "\\.dylib$")
        list(POP_FRONT _libraries)
    endif()
    set(${result} "${_libraries}" PARENT_SCOPE)
endfunction()

get_filename_component(_bin_dir "${ENDO_EXECUTABLE}" DIRECTORY)
get_filename_component(_lib_dir "${_bin_dir}/../lib" ABSOLUTE)

# Each entry is an installed file and the folder that it came from, separated by '|'.
set(_pending "${ENDO_EXECUTABLE}|")
while(_pending)
    list(POP_FRONT _pending _entry)
    string(REGEX REPLACE "\\|.*$" "" _file "${_entry}")
    string(REGEX REPLACE "^.*\\|" "" _origin "${_entry}")

    set(_changes "")
    endo_needed_libraries("${_file}" _libraries)
    foreach(_library IN LISTS _libraries)
        if(NOT _library MATCHES "${_foreign}")
            continue()
        endif()
        get_filename_component(_name "${_library}" NAME)
        list(APPEND _changes -change "${_library}" "@executable_path/../lib/${_name}")
        if(EXISTS "${_lib_dir}/${_name}" AND "${_name}" IN_LIST _copied)
            continue()
        endif()

        set(_source "")
        if(_library MATCHES "^/")
            set(_source "${_library}")
        else()
            foreach(_dir IN LISTS _origin ENDO_SEARCH_DIRS)
                if(EXISTS "${_dir}/${_name}")
                    set(_source "${_dir}/${_name}")
                    break()
                endif()
            endforeach()
        endif()
        if(NOT EXISTS "${_source}")
            message(FATAL_ERROR "bundle: cannot find '${_library}', which '${_file}' needs")
        endif()

        get_filename_component(_source_dir "${_source}" DIRECTORY)
        get_filename_component(_real "${_source}" REALPATH)
        file(MAKE_DIRECTORY "${_lib_dir}")
        file(COPY_FILE "${_real}" "${_lib_dir}/${_name}")
        file(CHMOD "${_lib_dir}/${_name}"
             PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
        list(APPEND _copied "${_name}")
        list(APPEND _pending "${_lib_dir}/${_name}|${_source_dir}")
        message(STATUS "Bundled: ${_name}")
    endforeach()

    if(_file MATCHES "\\.dylib$")
        get_filename_component(_name "${_file}" NAME)
        list(APPEND _changes -id "@executable_path/../lib/${_name}")
    else()
        # The search paths into Homebrew would let a library there win over the bundled one.
        endo_bundle_run(otool -l "${_file}")
        string(REGEX MATCHALL "cmd LC_RPATH\n[^\n]+\n +path [^\n]+ \\(offset" _rpaths "${_endo_output}")
        foreach(_rpath IN LISTS _rpaths)
            string(REGEX REPLACE "^.*\n +path (.+) \\(offset$" "\\1" _path "${_rpath}")
            if(_path MATCHES "^(/opt/homebrew/|/usr/local/)")
                list(APPEND _changes -delete_rpath "${_path}")
            endif()
        endforeach()
    endif()

    if(_changes)
        endo_bundle_run(install_name_tool ${_changes} "${_file}")
        # A changed file has lost its signature, without which Apple silicon does not run it.
        endo_bundle_run(codesign --force --sign - "${_file}")
    endif()
endwhile()
