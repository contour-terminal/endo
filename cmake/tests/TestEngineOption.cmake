# SPDX-License-Identifier: Apache-2.0
#
# Runs a source file or typed tree with `endo --engine=isoline` and compares what comes of it. CTest alone cannot tell one
# exit code from another. A build without ENDO_ISOLINE_SHELL has to refuse the option.
#
# Run via:
#   cmake -DENDO=<endo> -DFILE=<file> -DEXPECT_EXIT=<code> -DEXPECT_TEXT=<regex> \
#         [-DOUTPUT=unread] -P cmake/tests/TestEngineOption.cmake
#
# The program gets the arguments `first` and `second one`. With OUTPUT=unread, nobody reads the standard output.

foreach(_parameter IN ITEMS ENDO FILE EXPECT_EXIT EXPECT_TEXT)
    if("${${_parameter}}" STREQUAL "")
        message(FATAL_ERROR "engine-option: ${_parameter} must be set.")
    endif()
endforeach()

set(_reader "")
if(OUTPUT STREQUAL "unread")
    set(_reader COMMAND "${CMAKE_COMMAND}" -E true)
endif()
execute_process(
    COMMAND "${ENDO}" --engine=isoline "${FILE}" first "second one"
    ${_reader}
    RESULTS_VARIABLE _exits
    OUTPUT_VARIABLE _output
    ERROR_VARIABLE _output
)

list(GET _exits 0 _exit)
if(NOT _exit STREQUAL EXPECT_EXIT OR NOT _output MATCHES "${EXPECT_TEXT}")
    message(FATAL_ERROR
        "engine-option: expected exit code ${EXPECT_EXIT} and \"${EXPECT_TEXT}\", got ${_exit} and:\n${_output}")
endif()
