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
    # v0.27.0 and core-cpp#157, which keeps typed-ahead input; back to a tag with the next release.
    GIT_TAG 29f2a37367052a6c0e6abc9abb64fff7332fed32
    VERSION 0.27.0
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
# 29830117 of Isoline's master, and on top of it only the build of isoline::binary, so the engines are the same. Back to a
# commit of master that has isoline#510 at the next move of this pin.
set(_endo_isoline_commit bb5a80b83cae7aa77d73fd7e1166743628e98f1b)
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
    URL_HASH SHA256=4e2f557ce4d511aa0310f3bc33da3dfcd04692d281649cae12a967a044ef583c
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
