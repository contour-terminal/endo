# Runs WebAssembly files as commands, on Isoline's library for its own command line. See ENDO_USE_ISOLINE in
# cmake/EndoThirdParties.cmake.
if(ENDO_USE_ISOLINE)
    add_library(endo-wasi STATIC
        Advice.cpp
        Advice.hpp
        CommandLine.cpp
        CommandLine.hpp
        WasmCommand.cpp
        WasmCommand.hpp
    )
    target_include_directories(endo-wasi PUBLIC ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(endo-wasi PUBLIC endo-platform isoline::cli)
    enable_sanitizers(endo-wasi)
    enable_clang_tidy(endo-wasi)
endif()

if(ENDO_TESTING)
    # Runs the program endo too.
    add_executable(test-endo-wasi
        test_main.cpp
        Advice_test.cpp
        CommandLine_test.cpp
        TestPrograms.hpp
        WasmCommand_test.cpp
    )
    target_link_libraries(test-endo-wasi endo-wasi isoline::component_text core::testing Catch2::Catch2)
    target_compile_definitions(test-endo-wasi PRIVATE
        ENDO_WASI_PROGRAMS="${CMAKE_CURRENT_SOURCE_DIR}/testdata"
        ENDO_PROGRAM="$<TARGET_FILE:endo-bin>")
    add_dependencies(test-endo-wasi endo-bin)
    add_test(NAME test-endo-wasi COMMAND test-endo-wasi)
    set_tests_properties(test-endo-wasi PROPERTIES TIMEOUT 300)
    enable_sanitizers(test-endo-wasi)
    enable_clang_tidy(test-endo-wasi)
    enable_static_linking(test-endo-wasi)
endif()
