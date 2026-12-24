# SPDX-License-Identifier: Apache-2.0
#
# Smoke test for the installed endo executable. Installs the project into a
# throwaway prefix and runs `endo --version` there, so that the dynamic loader
# has to resolve every shared library from the executable's own RPATH.
#
# This is what catches a dependency living outside the loader's search path: the build-tree binary starts fine because
# CMake gives it an automatic RPATH, while the installed one dies with
# "error while loading shared libraries" -- a failure no other test sees.
#
# It also runs a program, which has to load the runtime module and the library that
# are part of the executable, and it has to say in `--version` that it compiles.
#
# Run via:
#   cmake -DBUILD_DIR=<dir> [-DCONFIG=<cfg>] -P cmake/tests/TestInstalledBinary.cmake

if(NOT BUILD_DIR)
    message(FATAL_ERROR "installed-binary: BUILD_DIR must be set.")
endif()

set(_prefix "${BUILD_DIR}/install-smoke-test")
file(REMOVE_RECURSE "${_prefix}")

set(_install_command "${CMAKE_COMMAND}" --install "${BUILD_DIR}" --prefix "${_prefix}")
if(CONFIG)
    list(APPEND _install_command --config "${CONFIG}")
endif()

execute_process(COMMAND ${_install_command} RESULT_VARIABLE _result OUTPUT_QUIET ERROR_VARIABLE _stderr)
if(NOT _result EQUAL 0)
    message(FATAL_ERROR "installed-binary: install into '${_prefix}' failed (${_result}):\n${_stderr}")
endif()

find_program(_endo endo PATHS "${_prefix}/bin" NO_DEFAULT_PATH REQUIRED)

# Clear the library search-path overrides: a developer's environment may point
# at the build tree, which would mask exactly the breakage under test. The
# installed binary must stand on its own, as it does under a login shell.
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env --unset=LD_LIBRARY_PATH --unset=DYLD_LIBRARY_PATH
            "${_endo}" --version
    RESULT_VARIABLE _result
    OUTPUT_VARIABLE _stdout
    ERROR_VARIABLE _stderr
)

if(NOT _result EQUAL 0)
    message(FATAL_ERROR
        "installed-binary: '${_endo} --version' failed (${_result}).\n"
        "The installed executable cannot resolve its shared libraries; a "
        "dependency outside the loader's search path is likely missing from "
        "its INSTALL_RPATH.\n${_stdout}${_stderr}")
endif()

# Every package is made of what is installed, so this holds for all of them.
file(GLOB_RECURSE _notices "${_prefix}/*/THIRD-PARTY-NOTICES.txt")
if(NOT _notices)
    message(FATAL_ERROR "installed-binary: the notices of the libraries are not installed.")
endif()

string(STRIP "${_stdout}" _stdout)
if(NOT _stdout)
    message(FATAL_ERROR "installed-binary: '${_endo} --version' printed nothing.")
endif()

# endo interprets without a word where it cannot compile, so that a package which never compiles would
# pass every other test. Every platform that there is a package for compiles.
if(NOT _stdout MATCHES "Engine: Isoline [0-9a-f]+, compiled")
    message(FATAL_ERROR "installed-binary: endo does not compile here:\n${_stdout}")
endif()

set(_program "${_prefix}/installed.endo")
# The module is one of those that are installed. Nothing here may help to find it: neither the working
# directory nor the user's own modules.
file(WRITE "${_program}" "uses console\n\nimport String\n\nprintln (String.rev \"24\")\n")
set(_as_a_user "${CMAKE_COMMAND}" -E env --unset=XDG_CONFIG_HOME --unset=APPDATA "HOME=${_prefix}/home")
execute_process(
    COMMAND ${_as_a_user} "${_endo}" "${_program}"
    WORKING_DIRECTORY "${_prefix}/bin"
    RESULT_VARIABLE _result
    OUTPUT_VARIABLE _output
    ERROR_VARIABLE _stderr
)
if(NOT _result EQUAL 0 OR NOT _output MATCHES "^42\r?\n$")
    message(FATAL_ERROR
        "installed-binary: '${_endo} ${_program}' did not print 42 (${_result}).\n${_output}${_stderr}")
endif()

execute_process(
    COMMAND ${_as_a_user} "${_endo}" check "${_program}"
    WORKING_DIRECTORY "${_prefix}/bin"
    RESULT_VARIABLE _result
    OUTPUT_VARIABLE _output
    ERROR_VARIABLE _stderr
)
if(NOT _result EQUAL 0)
    message(FATAL_ERROR "installed-binary: 'endo check' failed (${_result}).\n${_output}${_stderr}")
endif()

file(REMOVE_RECURSE "${_prefix}")
message(STATUS "installed-binary: ${_stdout}")
