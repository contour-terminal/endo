# Endo's runtime on Isoline.
#
# The runtime module, which every compiled program is linked against, and sessions, which link and run such
# programs. See ENDO_USE_ISOLINE in cmake/EndoThirdParties.cmake.

## Sets @p variable to the tool endo-assemble-wat, a target or a path.
##
## The tool runs while endo is built. When cross-compiling it cannot be built along with the rest, so it is
## taken from the folder ENDO_HOST_TOOLS_DIR.
function(endo_find_assembler variable)
    if(CMAKE_CROSSCOMPILING)
        set(ENDO_HOST_TOOLS_DIR "" CACHE PATH "Folder with endo-assemble-wat, built for this machine")
        if(ENDO_HOST_TOOLS_DIR)
            # A multi-config generator puts the tool into a folder per configuration.
            find_program(ENDO_ASSEMBLE_WAT endo-assemble-wat
                PATHS "${ENDO_HOST_TOOLS_DIR}" PATH_SUFFIXES Release RelWithDebInfo MinSizeRel Debug
                NO_CACHE NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
        endif()
        if(NOT ENDO_ASSEMBLE_WAT)
            message(FATAL_ERROR
                "Cross-compiling endo needs the build tool endo-assemble-wat, built for this machine, but "
                "ENDO_HOST_TOOLS_DIR (\"${ENDO_HOST_TOOLS_DIR}\") does not name a folder that holds it. "
                "Build it first, without the toolchain file:\n"
                "  cmake -S \"${CMAKE_SOURCE_DIR}\" -B <host-build>\n"
                "  cmake --build <host-build> --target endo-assemble-wat\n"
                "Then configure again with -DENDO_HOST_TOOLS_DIR=<host-build>/src/runtime")
        endif()
        set(tool "${ENDO_ASSEMBLE_WAT}")
    else()
        set(tool endo-assemble-wat)
    endif()
    set(${variable} "${tool}" PARENT_SCOPE)
endfunction()

## Assembles the WebAssembly text file @p wat to @p output, a `.wasm` or a C++ source in the build folder.
function(endo_assemble_wat wat output)
    endo_find_assembler(tool)
    # Browsers have shared memory only for some pages, and the playground has one thread.
    set(options)
    if(EMSCRIPTEN)
        set(options --unshared)
    endif()
    # A target named in COMMAND or DEPENDS stands for its executable, so a changed tool runs again.
    add_custom_command(
        OUTPUT "${output}"
        COMMAND "${tool}" "${wat}" "${output}" ${options}
        DEPENDS "${wat}" "${tool}" "${CMAKE_SOURCE_DIR}/src/runtime/module/types.wat"
        COMMENT "Assembling ${wat}"
        VERBATIM
    )
endfunction()

## Assembles the WebAssembly text file @p wat with endo-assemble-wat and adds the resulting C++ source, which
## stays in the build folder, to @p target.
function(endo_embed_wat target wat)
    cmake_path(ABSOLUTE_PATH wat)
    cmake_path(GET wat STEM name)
    set(source "${CMAKE_CURRENT_BINARY_DIR}/${name}.wat.cpp")
    endo_assemble_wat("${wat}" "${source}")
    set_source_files_properties("${source}" PROPERTIES SKIP_LINTING ON)
    target_sources(${target} PRIVATE "${source}")
endfunction()

if(ENDO_USE_ISOLINE AND NOT CMAKE_CROSSCOMPILING)
    add_executable(endo-assemble-wat module/Assemble.cpp)
    target_link_libraries(endo-assemble-wat PRIVATE isoline::text)
    enable_sanitizers(endo-assemble-wat)
    enable_clang_tidy(endo-assemble-wat)
    enable_static_linking(endo-assemble-wat)

    if(ENDO_TESTING)
        # What the tool says about inputs it has to refuse: "<test>|<input>|<message>". The regular expression
        # replaces the check of the exit code, so that has a test of its own.
        set(refused
            "says-where|misspelled.wat|misspelled.wat:4:6: error: unknown operator i32.cosnt"
            "refuses-empty|empty.wat|empty.wat: error: the file is empty"
            "refuses-unreadable|.|error: cannot read the file")
        foreach(row IN LISTS refused)
            string(REPLACE "|" ";" row "${row}")
            list(GET row 0 name)
            list(GET row 1 input)
            list(GET row 2 message)
            set(command endo-assemble-wat "${CMAKE_CURRENT_SOURCE_DIR}/module/${input}"
                "${CMAKE_CURRENT_BINARY_DIR}/refused.cpp")
            add_test(NAME endo-assemble-wat-${name} COMMAND ${command})
            set_tests_properties(endo-assemble-wat-${name} PROPERTIES PASS_REGULAR_EXPRESSION "${message}")
            add_test(NAME endo-assemble-wat-${name}-fails COMMAND ${command})
            set_tests_properties(endo-assemble-wat-${name}-fails PROPERTIES WILL_FAIL ON)
        endforeach()
        # As for the playground, see endo_assemble_wat().
        foreach(name memory buffers heap counted countedBuffers countedThreads)
            add_test(NAME endo-assemble-wat-unshared-${name}
                COMMAND endo-assemble-wat "${CMAKE_CURRENT_SOURCE_DIR}/module/${name}.wat"
                    "${CMAKE_CURRENT_BINARY_DIR}/${name}.unshared.wasm" --unshared)
        endforeach()
        # The page of the playground loads such a file.
        add_test(NAME endo-assemble-wat-writes-wasm
            COMMAND endo-assemble-wat "${CMAKE_SOURCE_DIR}/src/playground/values.wat"
                "${CMAKE_CURRENT_BINARY_DIR}/values.wasm")
    endif()
endif()

# What the code generator needs of the runtime: the bytes of the runtime module, and the literals of bigint. Knows
# nothing of Isoline, so it is also part of the playground, where the engine is that of the browser.
add_library(endo-runtime-module STATIC
    Bigint.cpp
    Bigint.hpp
    RuntimeModule.cpp
    RuntimeModule.hpp
    ValueDisplay.hpp
)
target_include_directories(endo-runtime-module PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(endo-runtime-module PUBLIC core::platform)
endo_embed_wat(endo-runtime-module module/runtime.wat)
endo_embed_wat(endo-runtime-module module/threads.wat)
endo_embed_wat(endo-runtime-module module/memory.wat)
endo_embed_wat(endo-runtime-module module/buffers.wat)
endo_embed_wat(endo-runtime-module module/heap.wat)
endo_embed_wat(endo-runtime-module module/counted.wat)
endo_embed_wat(endo-runtime-module module/countedBuffers.wat)
endo_embed_wat(endo-runtime-module module/countedThreads.wat)
enable_sanitizers(endo-runtime-module)
enable_clang_tidy(endo-runtime-module)

# The built-in functions that only compute, and what their values are for a program. Knows nothing of Isoline either.
add_library(endo-natives STATIC
    Descriptions.cpp
    Descriptions.hpp
    FloatText.cpp
    FloatText.hpp
    PureFunctions.hpp
    natives/Calendar.cpp
    natives/Calendar.hpp
    natives/Json.cpp
    natives/Json.hpp
    natives/Markdown.cpp
    natives/Markdown.hpp
    natives/Records.hpp
    natives/Text.cpp
    natives/Text.hpp
)
target_link_libraries(endo-natives PUBLIC endo-runtime-module
    PRIVATE nlohmann_json::nlohmann_json unicode::unicode)
enable_sanitizers(endo-natives)
enable_clang_tidy(endo-natives)

if(ENDO_USE_ISOLINE)
    add_library(endo-runtime STATIC
        BigintFunctions.cpp
        BigintFunctions.hpp
        CommandFunctions.cpp
        CommandFunctions.hpp
        PromptFunctions.cpp
        PromptFunctions.hpp
        ShellProperties.hpp
        EmbeddedCode.cpp
        DebugAccess.hpp
        EmbeddedCode.hpp
        EngineConfig.hpp
        FloatFunctions.cpp
        FloatFunctions.hpp
        Host.hpp
        HostFunctions.cpp
        HostFunctions.hpp
        Interrupts.cpp
        Locks.cpp
        Interrupts.hpp
        ModuleOrder.cpp
        ModuleOrder.hpp
        NativeFunctions.cpp
        ProgramMemory.cpp
        ProgramMemory.hpp
        NativeFunctions.hpp
        Session.cpp
        Session.hpp
        SessionHost.cpp
        Threads.cpp
        SessionHost.hpp
        SharedModule.cpp
        SharedModule.hpp
        SharedRuntime.cpp
        SharedRuntime.hpp
        Values.cpp
        Values.hpp
        natives/Clock.cpp
        natives/Clock.hpp
        natives/Environment.cpp
        natives/Environment.hpp
        natives/Fetch.cpp
        natives/Fetch.hpp
        natives/Files.cpp
        natives/Files.hpp
        natives/Library.cpp
        natives/Library.hpp
        natives/Paths.cpp
        natives/Paths.hpp
        natives/Processes.cpp
        natives/Processes.hpp
        natives/Connections.cpp
        natives/Connections.hpp
        natives/RequestServer.cpp
        natives/RequestServer.hpp
        natives/System.hpp
        natives/SystemText.hpp
    )
    if(WIN32)
        target_sources(endo-runtime PRIVATE natives/windows/System.cpp)
    else()
        target_sources(endo-runtime PRIVATE natives/posix/System.cpp)
    endif()
    target_include_directories(endo-runtime PUBLIC ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(endo-runtime PUBLIC endo-natives endo-commands endo-http endo-platform endo-typedtree isoline::core
        PRIVATE core::net nlohmann_json::nlohmann_json unicode::unicode)
    if(CMAKE_CROSSCOMPILING)
        # endo-precompile compiles only for the machine it runs on, so there is no code. These lines are written
        # here rather than kept as a source file, which no other build would compile or check.
        set(notPrecompiled "${CMAKE_CURRENT_BINARY_DIR}/runtime.not_precompiled.cpp")
        file(CONFIGURE OUTPUT "${notPrecompiled}" @ONLY CONTENT [[
// Generated by CMake for a cross-compiled endo. Do not edit.
#include <runtime/RuntimeModule.hpp>

std::span<std::byte const> endo::runtime::precompiledRuntimeModule() noexcept
{
    return {};
}

std::span<std::byte const> endo::runtime::precompiledThreadsModule() noexcept
{
    return {};
}

std::span<std::byte const> endo::runtime::precompiledMemoryModule() noexcept
{
    return {};
}

std::span<std::byte const> endo::runtime::precompiledBuffersModule() noexcept
{
    return {};
}

std::span<std::byte const> endo::runtime::precompiledHeapModule() noexcept
{
    return {};
}

std::span<std::byte const> endo::runtime::precompiledCountedModule() noexcept
{
    return {};
}

std::span<std::byte const> endo::runtime::precompiledCountedBuffersModule() noexcept
{
    return {};
}

std::span<std::byte const> endo::runtime::precompiledCountedThreadsModule() noexcept
{
    return {};
}

endo::runtime::Precompilation endo::runtime::precompilation() noexcept
{
    return Precompilation::CrossCompiled;
}
]])
        set_source_files_properties("${notPrecompiled}" PROPERTIES SKIP_LINTING ON)
        target_sources(endo-runtime PRIVATE "${notPrecompiled}")
    else()
        # Compiles the runtime module ahead of time, since that takes longer than all the rest of a start.
        add_executable(endo-precompile module/Precompile.cpp module/Precompiling.cpp module/Precompiling.hpp)
        target_include_directories(endo-precompile PRIVATE ${CMAKE_SOURCE_DIR}/src)
        target_link_libraries(endo-precompile PRIVATE endo-runtime-module isoline::core)
        enable_sanitizers(endo-precompile)
        enable_clang_tidy(endo-precompile)
        enable_static_linking(endo-precompile)

        set(precompiled "${CMAKE_CURRENT_BINARY_DIR}/runtime.precompiled.cpp")
        add_custom_command(
            OUTPUT "${precompiled}"
            COMMAND endo-precompile "${precompiled}"
            DEPENDS endo-precompile
            COMMENT "Compiling the modules of the runtime to machine code"
            VERBATIM
        )
        set_source_files_properties("${precompiled}" PROPERTIES SKIP_LINTING ON)
        target_sources(endo-runtime PRIVATE "${precompiled}")
    endif()
    if(APPLE)
        # Isoline has thousands of inline functions, which an executable exports as weak symbols unless told
        # otherwise. The dynamic loader looks each of them up in every library: 17 ms at every start.
        target_link_options(endo-runtime INTERFACE "LINKER:-no_exported_symbols")
    endif()
    enable_sanitizers(endo-runtime)
    enable_clang_tidy(endo-runtime)
endif()

if(ENDO_TESTING)
    add_executable(test-endo-runtime
        test_main.cpp
        Bigint_test.cpp
        Interrupts_test.cpp
        Locks_test.cpp
        HeapModule_test.cpp
        MemoryModule_test.cpp
        Isoline_test.cpp
        RuntimeModule_test.cpp
        Session_test.cpp
        Threads_test.cpp
        TestEngine.hpp
        natives/Calendar_test.cpp
        natives/Clock_test.cpp
        natives/Environment_test.cpp
        natives/Fetch_test.cpp
        natives/Files_test.cpp
        natives/Json_test.cpp
        natives/Markdown_test.cpp
        natives/Paths_test.cpp
        natives/Processes_test.cpp
        natives/Connections_test.cpp
        natives/RequestServer_test.cpp
        natives/Text_test.cpp
    )
    target_compile_definitions(test-endo-runtime PRIVATE
        ENDO_HEAP_FILE="${CMAKE_CURRENT_SOURCE_DIR}/module/heap.wat")
    target_link_libraries(test-endo-runtime endo-runtime isoline::text core::testing Catch2::Catch2)
    add_test(NAME test-endo-runtime COMMAND test-endo-runtime)
    enable_sanitizers(test-endo-runtime)
    enable_clang_tidy(test-endo-runtime)
    # The static binary is a configuration of its own: signal handling, threads and executable memory
    # behave differently there, so its CI job has to run this test statically linked too.
    enable_static_linking(test-endo-runtime)
endif()
