# Runs strict source files: joins the front end, the code generator and the runtime on Isoline. endo itself
# links it only with ENDO_ISOLINE_SHELL; see ENDO_USE_ISOLINE in cmake/EndoThirdParties.cmake.
if(ENDO_USE_ISOLINE)
    add_library(endo-program STATIC
        Library.cpp
        Library.hpp
        Program.cpp
        Program.hpp
        System.cpp
        System.hpp
    )
    target_include_directories(endo-program PUBLIC ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(endo-program PUBLIC endo-codegen endo-frontend endo-runtime)
    enable_sanitizers(endo-program)
    enable_clang_tidy(endo-program)
endif()

if(ENDO_TESTING)
    add_executable(test-endo-program
        ../runtime/test_main.cpp
        Program_test.cpp
    )
    target_link_libraries(test-endo-program endo-program core::testing Catch2::Catch2)
    add_test(NAME test-endo-program COMMAND test-endo-program)
    enable_sanitizers(test-endo-program)
    enable_clang_tidy(test-endo-program)
    enable_static_linking(test-endo-program)
endif()
