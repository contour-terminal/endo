# SPDX-License-Identifier: Apache-2.0
#
# THIRD-PARTY-NOTICES.txt: the notices of all libraries that a package of endo can contain, made from the list
# below. Every package has the same file, so it also says where a library is only in some of them.
#
# The licence texts are in packaging/licences and not taken from the sources of the libraries: a library that
# was found on the system has none, and it is part of endo all the same if it consists of headers.

# One row for each library: name | home page | where it is | text in packaging/licences
# These are the packages of EndoThirdParties.cmake, by the names that CPMAddPackage() knows them by.
set(ENDO_NOTICES
    "boxed-cpp|https://github.com/contour-terminal/boxed-cpp|in every endo|boxed-cpp.txt"
    "core-cpp|https://github.com/contour-terminal/core-cpp|in every endo|core-cpp.txt"
    "GSL|https://github.com/microsoft/GSL|in every endo|gsl.txt"
    "isoline|https://github.com/contour-terminal/isoline|in every endo|isoline.txt"
    "libunicode|https://github.com/contour-terminal/libunicode|in every endo|libunicode.txt"
    "nlohmann_json|https://github.com/nlohmann/json|in every endo|nlohmann-json.txt"
    "stb|https://github.com/nothings/stb|in every endo|stb.txt"
    "yaml-cpp|https://github.com/jbeder/yaml-cpp|in endo, or beside it on Windows, but the .deb uses that of the system|yaml-cpp.txt"
    "CURL|https://curl.se|in the static endo for Linux, and beside endo on Windows, but others use that of the system|curl.txt"
    "mbedtls|https://github.com/Mbed-TLS/mbedtls|in the static endo for Linux|mbedtls.txt"
    "z3|https://github.com/Z3Prover/z3|in the static endo for Linux, and beside every other endo|z3.txt"
    "llama_cpp|https://github.com/ggml-org/llama.cpp|only if endo was built with its agent, which no package is|llama-cpp.txt"
)

# What comes with these, or with the system that a package is built on.
set(ENDO_MORE_NOTICES
    "Unicode data|https://www.unicode.org|in every endo, by way of libunicode|unicode.txt"
    "zlib|https://zlib.net|beside endo on Windows, for curl|zlib.txt"
    "musl|https://musl.libc.org|in the static endo for Linux|musl.txt"
    "libc++ and libunwind|https://llvm.org|beside endo on macOS|llvm.txt"
)

# The packages of EndoThirdParties.cmake that no endo contains.
set(ENDO_NOTICES_NOT_NEEDED
    "Catch2" # Only the tests use it.
)

# Compares the list with what a file adds by CPMAddPackage().
#   third_parties  The file, such as EndoThirdParties.cmake.
#   result         Gets what is wrong, as a list of sentences; empty if nothing is.
function(endo_check_notices third_parties result)
    file(READ "${third_parties}" _text)
    string(REGEX REPLACE "#[^\n]*" "" _text "${_text}")
    # What this does not understand must not go unnoticed.
    string(REGEX MATCHALL "CPMAddPackage[ \t\n]*\\(" _calls "${_text}")
    string(REGEX MATCHALL "CPMAddPackage[ \t\n]*\\([ \t\n]*NAME[ \t\n]+[^ \t\n)]+" _named "${_text}")
    list(LENGTH _calls _call_count)
    list(LENGTH _named _named_count)
    set(_wrong "")
    if(_call_count EQUAL 0 OR NOT _call_count EQUAL _named_count)
        list(APPEND _wrong "there are ${_call_count} calls of CPMAddPackage(), of which ${_named_count} start with a NAME")
    endif()

    set(_packages "")
    foreach(_call IN LISTS _named)
        string(REGEX REPLACE "^.*[ \t\n]" "" _package "${_call}")
        list(APPEND _packages "${_package}")
    endforeach()
    list(REMOVE_DUPLICATES _packages)

    set(_listed "")
    foreach(_row IN LISTS ENDO_NOTICES ENDO_MORE_NOTICES)
        string(REGEX MATCH "^([^|]+)\\|[^|]+\\|[^|]+\\|([^|]+)$" _ "${_row}")
        if(NOT CMAKE_MATCH_1)
            list(APPEND _wrong "a row has not four parts: ${_row}")
            continue()
        endif()
        set(_name "${CMAKE_MATCH_1}")
        if(_row IN_LIST ENDO_NOTICES)
            list(APPEND _listed "${_name}")
        endif()
        if(NOT EXISTS "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../packaging/licences/${CMAKE_MATCH_2}")
            list(APPEND _wrong "packaging/licences has no ${CMAKE_MATCH_2} for ${_name}")
        endif()
    endforeach()
    foreach(_package IN LISTS _packages)
        if(NOT _package IN_LIST _listed AND NOT _package IN_LIST ENDO_NOTICES_NOT_NEEDED)
            list(APPEND _wrong "${_package} has no row in ENDO_NOTICES")
        endif()
    endforeach()
    foreach(_name IN LISTS _listed ENDO_NOTICES_NOT_NEEDED)
        if(NOT _name IN_LIST _packages)
            list(APPEND _wrong "${_name} is listed, but no package")
        endif()
    endforeach()
    set(${result} "${_wrong}" PARENT_SCOPE)
endfunction()

# Writes the file with all notices.
#   output  Its path.
function(endo_write_notices output)
    set(_licences "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../packaging/licences")
    string(REPEAT "=" 78 _line)
    set(_all "Endo contains the following libraries, or comes with them. Thanks to all who wrote them.\n\n")
    set(_texts "")
    foreach(_row IN LISTS ENDO_NOTICES ENDO_MORE_NOTICES)
        string(REPLACE "|" ";" _parts "${_row}")
        list(GET _parts 0 _name)
        list(GET _parts 1 _home)
        list(GET _parts 2 _place)
        list(GET _parts 3 _file)
        string(APPEND _all "- ${_name}: ${_place}\n")
        file(READ "${_licences}/${_file}" _text)
        string(APPEND _texts "\n${_line}\n${_name}\n${_home}\n${_line}\n\n${_text}")
    endforeach()
    # That of endo is the same.
    file(READ "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../LICENSE.txt" _apache)
    string(APPEND _texts "\n${_line}\nThe Apache License, Version 2.0\n${_line}\n\n${_apache}")
    # Only written if it differs, so that nothing is built again for it.
    file(WRITE "${output}.new" "${_all}${_texts}")
    file(COPY_FILE "${output}.new" "${output}" ONLY_IF_DIFFERENT)
    file(REMOVE "${output}.new")
endfunction()
