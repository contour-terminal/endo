# SPDX-License-Identifier: Apache-2.0
#
# Holds cmake/ThirdPartyNotices.cmake to cmake/EndoThirdParties.cmake, and checks that the comparison notices
# what is wrong. The configuration compares them as well; this also shows that it would fail.
#
# Run via:
#   cmake -DWORK_DIR=<dir> -P cmake/tests/TestThirdPartyNotices.cmake

if(NOT WORK_DIR)
    message(FATAL_ERROR "third-party-notices: WORK_DIR must be set.")
endif()
include("${CMAKE_CURRENT_LIST_DIR}/../ThirdPartyNotices.cmake")
set(_real "${CMAKE_CURRENT_LIST_DIR}/../EndoThirdParties.cmake")

endo_check_notices("${_real}" _wrong)
if(_wrong)
    message(FATAL_ERROR "third-party-notices: ${_wrong}")
endif()

# Changes the text of the real file, and expects a complaint.
function(expect_complaint what expected search replacement)
    file(READ "${_real}" _text)
    string(REPLACE "${search}" "${replacement}" _changed "${_text}")
    if(_changed STREQUAL _text)
        message(FATAL_ERROR "third-party-notices: '${search}' is not in EndoThirdParties.cmake any more")
    endif()
    file(WRITE "${WORK_DIR}/ChangedThirdParties.cmake" "${_changed}")
    endo_check_notices("${WORK_DIR}/ChangedThirdParties.cmake" _wrong)
    if(NOT _wrong MATCHES "${expected}")
        message(FATAL_ERROR "third-party-notices: ${what}: expected '${expected}', got '${_wrong}'")
    endif()
endfunction()

expect_complaint("a new library" "newlib has no row" "NAME stb" "NAME newlib)\nCPMAddPackage(NAME stb")
expect_complaint("a library that is gone" "stb is listed, but no package" "NAME stb" "NAME GSL")
expect_complaint("another way to write it" "of which [0-9]+ start with a NAME" "NAME stb" "URI gh:nothings/stb")

# Every row is in the file, with its text.
set(_notices "${WORK_DIR}/THIRD-PARTY-NOTICES.txt")
file(REMOVE "${_notices}")
endo_write_notices("${_notices}")
file(READ "${_notices}" _text)
foreach(_row IN LISTS ENDO_NOTICES ENDO_MORE_NOTICES)
    string(REPLACE "|" ";" _parts "${_row}")
    list(GET _parts 0 _name)
    list(GET _parts 3 _file)
    file(READ "${CMAKE_CURRENT_LIST_DIR}/../../packaging/licences/${_file}" _licence)
    foreach(_expected IN ITEMS "- ${_name}: " "\n${_name}\n")
        string(FIND "${_text}" "${_expected}" _position)
        if(_position EQUAL -1)
            message(FATAL_ERROR "third-party-notices: the file does not name ${_name}")
        endif()
    endforeach()
    string(FIND "${_text}" "${_licence}" _position)
    if(_position EQUAL -1)
        message(FATAL_ERROR "third-party-notices: the file lacks the text of ${_name}")
    endif()
endforeach()
if(NOT _text MATCHES "Apache License[ \n]+Version 2.0, January 2004")
    message(FATAL_ERROR "third-party-notices: the file lacks the Apache License")
endif()
