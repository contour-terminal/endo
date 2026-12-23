# What a command of an Endo program needs to run. endo itself does not link it yet.

add_library(endo-commands STATIC
    CommandError.hpp
    Patterns.cpp
    Patterns.hpp
)
target_include_directories(endo-commands PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(endo-commands PUBLIC core::base core::platform)
enable_sanitizers(endo-commands)
enable_clang_tidy(endo-commands)

if(ENDO_TESTING)
    add_executable(test-endo-commands
        test_main.cpp
        Patterns_test.cpp
    )
    target_link_libraries(test-endo-commands endo-commands core::testing Catch2::Catch2)
    add_test(NAME test-endo-commands COMMAND test-endo-commands)
    enable_sanitizers(test-endo-commands)
    enable_clang_tidy(test-endo-commands)
endif()
