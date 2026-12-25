# EndoThirdParties.cmake
#
# This file handles all third-party dependencies for Endo Shell.
# It first tries to find packages on the system, and falls back to CPM if not found.
# When ENABLE_STATIC_LINKING is ON, all dependencies are built from source via CPM
# to ensure static libraries are available.

set(CPM_VERSION "0.40.8")
set(CPM_HASH_SUM "78ba32abdf798bc616bab7c73aac32a17bbd7b06ad9e26a6add69de8f3ae4791")

if(CPM_SOURCE_CACHE)
    set(CPM_DOWNLOAD_LOCATION "${CPM_SOURCE_CACHE}/cpm/CPM_${CPM_VERSION}.cmake")
elseif(DEFINED ENV{CPM_SOURCE_CACHE})
    set(CPM_DOWNLOAD_LOCATION "$ENV{CPM_SOURCE_CACHE}/cpm/CPM_${CPM_VERSION}.cmake")
else()
    set(CPM_DOWNLOAD_LOCATION "${CMAKE_CURRENT_BINARY_DIR}/cmake/CPM_${CPM_VERSION}.cmake")
endif()

file(
  DOWNLOAD
  https://github.com/cpm-cmake/CPM.cmake/releases/download/v${CPM_VERSION}/CPM.cmake
  ${CPM_DOWNLOAD_LOCATION}
  EXPECTED_HASH SHA256=${CPM_HASH_SUM}
)
include(${CPM_DOWNLOAD_LOCATION})

# Helper macro for displaying dependency status
macro(EndoThirdPartiesSummary2)
    message(STATUS "==============================================================================")
    message(STATUS "    Endo Shell ThirdParties")
    message(STATUS "------------------------------------------------------------------------------")
    if(NOT EMSCRIPTEN)
        message(STATUS "Catch2              ${THIRDPARTY_BUILTIN_Catch2}")
    endif()
    message(STATUS "GSL                 ${THIRDPARTY_BUILTIN_GSL}")
    if(NOT EMSCRIPTEN)
        message(STATUS "yaml-cpp            ${THIRDPARTY_BUILTIN_yaml_cpp}")
    endif()
    message(STATUS "libunicode          ${THIRDPARTY_BUILTIN_libunicode}")
    message(STATUS "boxed-cpp           ${THIRDPARTY_BUILTIN_boxed_cpp}")
    message(STATUS "core-cpp            ${THIRDPARTY_BUILTIN_core_cpp}")
    message(STATUS "Isoline             ${THIRDPARTY_BUILTIN_isoline}")
    if(NOT EMSCRIPTEN)
        message(STATUS "nlohmann_json       ${THIRDPARTY_BUILTIN_nlohmann_json}")
        message(STATUS "CURL                ${THIRDPARTY_BUILTIN_CURL}")
        message(STATUS "Z3                  ${THIRDPARTY_BUILTIN_z3}")
        if(ENABLE_STATIC_LINKING)
            message(STATUS "mbedTLS             ${THIRDPARTY_BUILTIN_mbedtls}")
        endif()
        if(ENDO_HAS_LOCAL_LLM)
            message(STATUS "llama.cpp           ${THIRDPARTY_BUILTIN_llama_cpp}")
        endif()
    endif()
    message(STATUS "------------------------------------------------------------------------------")
endmacro()

# ==============================================================================
# Catch2 v3 - Unit testing framework
# ==============================================================================
if(NOT EMSCRIPTEN AND ENDO_TESTING)
    find_package(Catch2 3 QUIET)
    if(TARGET Catch2::Catch2)
        set(THIRDPARTY_BUILTIN_Catch2 "system package")
    else()
        CPMAddPackage(
            NAME Catch2
            VERSION 3.8.0
            GITHUB_REPOSITORY catchorg/Catch2
            EXCLUDE_FROM_ALL YES
            SYSTEM YES
        )
        set(THIRDPARTY_BUILTIN_Catch2 "CPM (v3.8.0)")
    endif()
    # The global -D_UNICODE definition causes Catch2WithMain to define wmain()
    # instead of main(), leading to unresolved symbol errors on MSVC.
    # Undefine _UNICODE for Catch2WithMain so it provides the standard main().
    if(WIN32 AND TARGET Catch2WithMain)
        target_compile_options(Catch2WithMain PRIVATE /U_UNICODE)
    endif()
endif()

# ==============================================================================
# Microsoft GSL - Guidelines Support Library
# ==============================================================================
if(WIN32)
    find_package(Microsoft.GSL CONFIG QUIET)
else()
    find_package(Microsoft.GSL QUIET)
endif()
if(TARGET Microsoft.GSL::GSL)
    set(THIRDPARTY_BUILTIN_GSL "system package")
else()
    CPMAddPackage(
        NAME GSL
        VERSION 4.1.0
        GITHUB_REPOSITORY microsoft/GSL
        EXCLUDE_FROM_ALL YES
        SYSTEM YES
    )
    set(THIRDPARTY_BUILTIN_GSL "CPM (v4.1.0)")
endif()

# ==============================================================================
# yaml-cpp - YAML parser and emitter
# ==============================================================================
if(NOT EMSCRIPTEN)
    if(NOT ENABLE_STATIC_LINKING)
        find_package(yaml-cpp QUIET)
    endif()
    if(TARGET yaml-cpp::yaml-cpp OR TARGET yaml-cpp)
        set(THIRDPARTY_BUILTIN_yaml_cpp "system package")
    else()
        CPMAddPackage(
            NAME yaml-cpp
            GIT_TAG yaml-cpp-0.9.0
            GITHUB_REPOSITORY jbeder/yaml-cpp
            OPTIONS
                "YAML_CPP_BUILD_TESTS OFF"
                "YAML_CPP_BUILD_TOOLS OFF"
                "YAML_CPP_BUILD_CONTRIB OFF"
                "BUILD_SHARED_LIBS OFF"
            EXCLUDE_FROM_ALL YES
            SYSTEM YES
        )
        set(THIRDPARTY_BUILTIN_yaml_cpp "CPM (v0.9.0, static)")
    endif()
endif()

# ==============================================================================
# boxed-cpp - Type-safe wrapper library
# ==============================================================================
find_package(boxed-cpp QUIET)
if(TARGET boxed-cpp::boxed-cpp)
    set(THIRDPARTY_BUILTIN_boxed_cpp "system package")
else()
    CPMAddPackage(
        NAME boxed-cpp
        GITHUB_REPOSITORY contour-terminal/boxed-cpp
        GIT_TAG v1.4.3
        EXCLUDE_FROM_ALL YES
        SYSTEM YES
    )
    set(THIRDPARTY_BUILTIN_boxed_cpp "CPM (v1.4.3)")
endif()

# ==============================================================================
# libunicode - Unicode library
# ==============================================================================
# 0.9.3 fixes a scan_text() bug that drops a zero-width codepoint following an ASCII base:
# scan_text() splits a run at the ASCII/non-ASCII boundary, and the zero-width codepoint arrives in
# the non-ASCII half alone, joining the cluster the ASCII half left open without widening it — so
# the reported end lags state.next and those bytes are never emitted. Endo is downstream of that
# scanner through its own grapheme handling and through core::tui, which resolves libunicode from
# this target. Keep this at or above the version core-cpp's dependency table asks for: 0.10.0 with
# core::text, which Isoline links.
set(LIBUNICODE_REQUIRED_VERSION "0.10.0")
if(NOT ENABLE_STATIC_LINKING)
    find_package(libunicode ${LIBUNICODE_REQUIRED_VERSION} QUIET)
endif()
if(TARGET unicode::unicode OR TARGET unicode::core)
    set(THIRDPARTY_BUILTIN_libunicode "system package")
else()
    CPMAddPackage(
        NAME libunicode
        GITHUB_REPOSITORY contour-terminal/libunicode
        GIT_TAG v${LIBUNICODE_REQUIRED_VERSION}
        OPTIONS
            "LIBUNICODE_TESTING OFF"
            "LIBUNICODE_BENCHMARK OFF"
            "LIBUNICODE_TOOLS OFF"
            "LIBUNICODE_EXAMPLES OFF"
            "BUILD_SHARED_LIBS OFF"
        EXCLUDE_FROM_ALL YES
        SYSTEM YES
    )
    set(THIRDPARTY_BUILTIN_libunicode "CPM (v${LIBUNICODE_REQUIRED_VERSION}, static)")
endif()

# ==============================================================================
# nlohmann/json - JSON library (used by LSP protocol and endo builtins)
# ==============================================================================
find_package(nlohmann_json 3.11.0 QUIET)
if(TARGET nlohmann_json::nlohmann_json)
    set(THIRDPARTY_BUILTIN_nlohmann_json "system package")
else()
    CPMAddPackage(
        NAME nlohmann_json
        VERSION 3.11.3
        GITHUB_REPOSITORY nlohmann/json
        OPTIONS
            "JSON_BuildTests OFF"
        EXCLUDE_FROM_ALL YES
        SYSTEM YES
    )
    set(THIRDPARTY_BUILTIN_nlohmann_json "CPM (v3.11.3)")
endif()

# ==============================================================================
# Static-only dependency: mbedTLS (TLS backend for CURL, avoids system OpenSSL)
# ==============================================================================
if(NOT EMSCRIPTEN)
    if(ENABLE_STATIC_LINKING)
        CPMAddPackage(
            NAME mbedtls
            VERSION 3.6.2
            GITHUB_REPOSITORY Mbed-TLS/mbedtls
            GIT_TAG mbedtls-3.6.2
            EXCLUDE_FROM_ALL YES
            SYSTEM YES
            OPTIONS
                "ENABLE_TESTING OFF"
                "ENABLE_PROGRAMS OFF"
                "USE_STATIC_MBEDTLS_LIBRARY ON"
                "USE_SHARED_MBEDTLS_LIBRARY OFF"
                "MBEDTLS_FATAL_WARNINGS OFF"
        )
        # Set variables that CURL's FindMbedTLS.cmake expects, since the CPM-built
        # targets aren't discoverable via find_package().
        if(mbedtls_ADDED)
            set(MBEDTLS_FOUND TRUE CACHE BOOL "" FORCE)
            set(MBEDTLS_INCLUDE_DIRS "${mbedtls_SOURCE_DIR}/include" CACHE PATH "" FORCE)
            set(MBEDTLS_LIBRARY mbedtls CACHE STRING "" FORCE)
            set(MBEDX509_LIBRARY mbedx509 CACHE STRING "" FORCE)
            set(MBEDCRYPTO_LIBRARY mbedcrypto CACHE STRING "" FORCE)
        endif()
        set(THIRDPARTY_BUILTIN_mbedtls "CPM (v3.6.2, static)")
    endif()
endif()

# ==============================================================================
# CURL - HTTP client library
# ==============================================================================
if(NOT EMSCRIPTEN)
    if(ENABLE_STATIC_LINKING)
        # Build CURL from source with mbedTLS backend, no optional deps.
        # Note: USE_LIBIDN2 has no CURL_ prefix in CURL 8.9.x.
        CPMAddPackage(
            NAME CURL
            GIT_TAG curl-8_9_1
            GITHUB_REPOSITORY curl/curl
            OPTIONS
                "BUILD_TESTING OFF"
                "BUILD_CURL_EXE OFF"
                "BUILD_SHARED_LIBS OFF"
                "CURL_USE_MBEDTLS ON"
                "CURL_USE_OPENSSL OFF"
                "CURL_USE_LIBSSH2 OFF"
                "USE_LIBIDN2 OFF"
                "CURL_USE_LIBPSL OFF"
                "CURL_DISABLE_LDAP ON"
                "CURL_DISABLE_LDAPS ON"
                "CURL_DISABLE_NTLM ON"
                "CURL_ZLIB OFF"
                "CURL_ENABLE_EXPORT_TARGET OFF"
                "HTTP_ONLY ON"
            EXCLUDE_FROM_ALL YES
            SYSTEM YES
        )
        # Ensure mbedTLS static libraries are linked transitively through CURL
        if(TARGET libcurl_static)
            target_link_libraries(libcurl_static INTERFACE mbedtls mbedx509 mbedcrypto)
        endif()
        set(THIRDPARTY_BUILTIN_CURL "CPM (v8.9.1, static, mbedTLS)")
    else()
        find_package(CURL QUIET)
        if(TARGET CURL::libcurl)
            set(THIRDPARTY_BUILTIN_CURL "system package")
        else()
            CPMAddPackage(
                NAME CURL
                GIT_TAG curl-8_9_1
                GITHUB_REPOSITORY curl/curl
                OPTIONS
                    "BUILD_TESTING OFF"
                    "BUILD_CURL_EXE OFF"
                    "BUILD_SHARED_LIBS OFF"
                EXCLUDE_FROM_ALL YES
                SYSTEM YES
            )
            set(THIRDPARTY_BUILTIN_CURL "CPM (v8.9.1)")
        endif()
    endif()
endif()

# ==============================================================================
# Z3 - the solver behind `endo check --prove`
# ==============================================================================
# Its own builds, since compiling it takes longer than all of endo. They are libraries that endo loads from
# <prefix>/lib/endo, see src/verifier/Z3Library.cpp. The digests are those of Z3's release page. For Linux, the
# plain archives need a newer glibc than our packages do; those for Python have the same library for older ones.
#
# A static endo cannot load a library, and for some systems there is no build. There, Z3 is compiled and linked in.
if(NOT EMSCRIPTEN)
    set(_endo_z3_version "5.5.0")
    # One row for each system: name and processor | file | its SHA-256 | library | headers
    set(_endo_z3_builds
        "Linux-x86_64|z3_solver-5.5.0.0-py3-none-manylinux_2_27_x86_64.whl|fd14a8733748c4e5a6f8aa458ab592753436c97ee0900a17bcfd6f618bc7d060|z3/lib/libz3.so.5.5|z3/include"
        "Linux-aarch64|z3_solver-5.5.0.0-py3-none-manylinux_2_38_aarch64.whl|c5b8e9128dc835a341ab603541e8439af2c8643ee90900f77dc37e8edd6442f4|z3/lib/libz3.so.5.5|z3/include"
        "Darwin-arm64|z3-5.5.0-arm64-osx-13.3.zip|ee0afc8a316653cf3b81a6aeb715d69fe910b761465d2e9f0d8d42de2e6bc44b|bin/libz3.dylib|include"
        "Darwin-x86_64|z3-5.5.0-x64-osx-13.3.zip|20039fc7c6d9298da5deca1bee8d2f38a5ab820080fbaa9b3df02875f2c286f1|bin/libz3.dylib|include"
        "Windows-AMD64|z3-5.5.0-x64-win.zip|973a2821a7df4e4f2df78ca689f8380cad98a7a119f4449f80aa141d6001ee5a|bin/libz3.dll|include"
    )
    set(_endo_z3_build "")
    if(NOT ENABLE_STATIC_LINKING)
        foreach(_row IN LISTS _endo_z3_builds)
            if(_row MATCHES "^${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}\\|")
                string(REPLACE "|" ";" _endo_z3_build "${_row}")
            endif()
        endforeach()
    endif()
    add_library(endo-z3 INTERFACE)
    if(_endo_z3_build)
        list(GET _endo_z3_build 1 _endo_z3_file)
        list(GET _endo_z3_build 2 _endo_z3_digest)
        list(GET _endo_z3_build 3 _endo_z3_library)
        list(GET _endo_z3_build 4 _endo_z3_headers)
        CPMAddPackage(
            NAME z3
            VERSION ${_endo_z3_version}
            URL https://github.com/Z3Prover/z3/releases/download/z3-${_endo_z3_version}/${_endo_z3_file}
            URL_HASH SHA256=${_endo_z3_digest}
            DOWNLOAD_ONLY YES
        )
        # Where endo and its tests look for it, <build>/src/lib/endo beside <build>/src/shell.
        get_filename_component(_endo_z3_name "${_endo_z3_library}" NAME)
        set(ENDO_Z3_FILE "${CMAKE_BINARY_DIR}/src/lib/endo/${_endo_z3_name}")
        if(NOT EXISTS "${ENDO_Z3_FILE}" OR "${z3_SOURCE_DIR}/${_endo_z3_library}" IS_NEWER_THAN "${ENDO_Z3_FILE}")
            file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/src/lib/endo")
            file(COPY_FILE "${z3_SOURCE_DIR}/${_endo_z3_library}" "${ENDO_Z3_FILE}")
            # Its symbols are of no use without its sources, and would have to go into the package with ours.
            if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_STRIP)
                execute_process(COMMAND "${CMAKE_STRIP}" --strip-unneeded "${ENDO_Z3_FILE}" COMMAND_ERROR_IS_FATAL ANY)
            endif()
        endif()
        target_include_directories(endo-z3 SYSTEM INTERFACE "${z3_SOURCE_DIR}/${_endo_z3_headers}")
        target_compile_definitions(endo-z3 INTERFACE ENDO_Z3_LIBRARY="${_endo_z3_name}")
        target_link_libraries(endo-z3 INTERFACE ${CMAKE_DL_LIBS})
        set(THIRDPARTY_BUILTIN_z3 "CPM (v${_endo_z3_version}, its own build)")
    else()
        CPMAddPackage(
            NAME z3
            VERSION ${_endo_z3_version}
            URL https://github.com/Z3Prover/z3/archive/refs/tags/z3-${_endo_z3_version}.tar.gz
            URL_HASH SHA256=9de78863789c12a2ff50e6498634aee51590b022593cddbf03c5b645c53c9ff2
            EXCLUDE_FROM_ALL YES
            SYSTEM YES
            OPTIONS
                "BUILD_SHARED_LIBS OFF"
                "Z3_INCLUDE_GIT_HASH OFF"
                "Z3_INCLUDE_GIT_DESCRIBE OFF"
                "Z3_BUILD_EXECUTABLE OFF"
                "Z3_BUILD_TEST_EXECUTABLES OFF"
                "Z3_ENABLE_EXAMPLE_TARGETS OFF"
        )
        target_include_directories(endo-z3 SYSTEM INTERFACE "${z3_SOURCE_DIR}/src/api")
        target_link_libraries(endo-z3 INTERFACE libz3)
        set(THIRDPARTY_BUILTIN_z3 "CPM (v${_endo_z3_version}, static)")
    endif()
endif()

# ==============================================================================
# stb - Single-header image libraries (stb_image, stb_image_resize2)
# ==============================================================================
if(NOT EMSCRIPTEN)
    CPMAddPackage(
        NAME stb
        GITHUB_REPOSITORY nothings/stb
        # The commit core-cpp pins (cmake/CoreCppDependencies.cmake); master moved stb_image_resize2.h away.
        GIT_TAG f1c79c02822848a9bed4315b12c8c8f3761e1296
        DOWNLOAD_ONLY YES
    )
    if(stb_ADDED)
        add_library(stb_image INTERFACE)
        target_include_directories(stb_image SYSTEM INTERFACE "${stb_SOURCE_DIR}")
    endif()
    set(THIRDPARTY_BUILTIN_stb "CPM (f1c79c0)")
endif()

# ==============================================================================
# llama.cpp - Local LLM inference library (only needed with agent support)
# ==============================================================================
if(NOT EMSCRIPTEN AND ENDO_ENABLE_AGENT)
    if(NOT ENABLE_STATIC_LINKING)
        find_package(llama QUIET)
    endif()
    if(TARGET llama)
        set(THIRDPARTY_BUILTIN_llama_cpp "system package")
        set(ENDO_HAS_LOCAL_LLM ON)
    else()
        CPMAddPackage(
            NAME llama_cpp
            GITHUB_REPOSITORY ggml-org/llama.cpp
            GIT_TAG b5460
            OPTIONS
                "LLAMA_BUILD_TESTS OFF"
                "LLAMA_BUILD_EXAMPLES OFF"
                "LLAMA_BUILD_SERVER OFF"
                "LLAMA_CURL OFF"
                "BUILD_SHARED_LIBS OFF"
                # It would set a launcher for every target of this build, and sccache cannot run the
                # compiler together with clang-tidy.
                "GGML_CCACHE OFF"
                # GPU backends are auto-detected by llama.cpp's own CMake (CUDA, Vulkan, Metal)
            EXCLUDE_FROM_ALL YES
            SYSTEM YES
        )
        if(llama_cpp_ADDED)
            # llama.cpp b5460 omits two headers it relies on arriving transitively, and macOS
            # Clang does not supply either: <algorithm> (std::fill) and <cstdlib> (getenv/atoi
            # in src/llama-model-loader.cpp, which fails as "use of undeclared identifier
            # 'getenv'"). The <cstdlib> omission is still unfixed upstream as of v0.4.0, so it
            # outlives any pin bump.
            if(APPLE)
                # SHELL: keeps CMake from de-duplicating the repeated "-include", which would
                # otherwise collapse the two into "-include algorithm cstdlib" and make clang
                # treat cstdlib as an input file.
                target_compile_options(llama PRIVATE "SHELL:-include algorithm"
                                                     "SHELL:-include cstdlib")
            endif()
            set(THIRDPARTY_BUILTIN_llama_cpp "CPM (b5460)")
            set(ENDO_HAS_LOCAL_LLM ON)
        else()
            set(THIRDPARTY_BUILTIN_llama_cpp "not found")
            set(ENDO_HAS_LOCAL_LLM OFF)
        endif()
    endif()
endif()

# ==============================================================================
# core-cpp - the shared foundation of the Contour Terminal projects
# ==============================================================================
# core::base, core::log and core::cli everywhere; core::platform, core::async, core::net and
# core::tui natively. Declared last, so libunicode and stb_image above are the parent's targets
# core-cpp resolves its own dependencies from, and one copy of each is built. TLS stays off: endo
# has no TLS transport, so it links no OpenSSL. systemd stays off too: it backs only core-cpp's
# Linux power monitor, which endo does not use, and leaving it on would make libsystemd a build
# dependency. CPM_core-cpp_SOURCE points it at a local checkout.
set(_endo_core_cpp_native ON)
if(EMSCRIPTEN)
    set(_endo_core_cpp_native OFF)
endif()
CPMAddPackage(
    NAME core-cpp
    GITHUB_REPOSITORY contour-terminal/core-cpp
    # v0.28.0 and core-cpp#163, which reads directories without glibc; back to a tag with the next release.
    GIT_TAG d99aea84c5db5780f268cb9b1c7e74eba7c5bc12
    VERSION 0.28.0
    EXCLUDE_FROM_ALL YES
    SYSTEM YES
    OPTIONS
        "CORE_CPP_TESTING OFF"
        "CORE_CPP_WITH_TLS OFF"
        "CORE_CPP_WITH_SYSTEMD OFF"
        "CORE_CPP_WITH_TUI ${_endo_core_cpp_native}"
        # Isoline's WASI library links core::text. endo builds neither, but Isoline's configure needs
        # the target to exist.
        "CORE_CPP_WITH_TEXT ${_endo_core_cpp_native}"
)
set(THIRDPARTY_BUILTIN_core_cpp "CPM (v0.27.0)")

# ==============================================================================
# Isoline - WebAssembly runtime
# ==============================================================================
# Endo's runtime. Pinned to a commit: Isoline has no
# release yet. Fetched as an archive, since CPM would clone the whole history to reach a commit. A defect
# in Isoline is fixed there and picked up by moving the pin, never worked around here.
#
# ISOLINE_BUILD_IDENTITY_WITHOUT_CORE_CPP: Isoline hashes core-cpp's MANIFEST into the identity of
# compiled code it caches, and only a vendored core-cpp has that file. With this switch a changed
# core-cpp no longer invalidates such a cache, so endo must not keep one on disk while it is on.
# The compiled runtime module in endo (src/runtime) is safe although it is such code: it is part of the
# executable, and every build whose core-cpp or Isoline changed relinks the tool that makes it and runs it
# again, so it cannot outlive what it was compiled with.
#
# Isoline's engines do not run in a browser. There, endo has only its front end and its code generator (src/playground),
# which need no more of Isoline than isoline::binary: the model of a module, and what reads and writes it.
set(ENDO_USE_ISOLINE ON)
set(ENDO_ISOLINE_LIBRARY isoline::core)
set(_endo_isoline_binary_only OFF)
if(EMSCRIPTEN)
    set(ENDO_USE_ISOLINE OFF)
    set(ENDO_ISOLINE_LIBRARY isoline::binary)
    set(_endo_isoline_binary_only ON)
endif()
# 7ce85274ea2b and isoline#544, without which a program does not link against musl.
set(_endo_isoline_commit 580ffac648b25e9e3f1d78afd70b26b30da030a2)
# Isoline has to know about the sanitizer itself: it reserves more stack per nested call and tells
# the sanitizer about its stack switches. So enable_sanitizers() is not applied to its targets.
set(_endo_isoline_sanitize "")
if(ENABLE_ASAN)
    set(_endo_isoline_sanitize "address")
elseif(ENABLE_TSAN)
    set(_endo_isoline_sanitize "thread")
endif()
CPMAddPackage(
    NAME isoline
    URL https://github.com/contour-terminal/isoline/archive/${_endo_isoline_commit}.tar.gz
    URL_HASH SHA256=65282d2981753271e5b9ce683d5a29d7b538faf8cd772847326497b21a6fddf5
    EXCLUDE_FROM_ALL YES
    SYSTEM YES
    OPTIONS
        "ISOLINE_BINARY_ONLY ${_endo_isoline_binary_only}"
        "ISOLINE_TESTING OFF"
        "ISOLINE_INSTALL OFF"
        "ISOLINE_C_API OFF"
        "ISOLINE_BUILD_EXAMPLES OFF"
        "ISOLINE_BUILD_IDENTITY_WITHOUT_CORE_CPP ON"
        "ISOLINE_SANITIZE ${_endo_isoline_sanitize}"
)
string(SUBSTRING ${_endo_isoline_commit} 0 12 _endo_isoline_short_commit)
set(THIRDPARTY_BUILTIN_isoline "CPM (${_endo_isoline_short_commit})")
