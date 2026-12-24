# The verifier: proves that the checks in a program never fail. It works on the typed tree and knows neither the front
# end nor the runtime; docs/superpowers/plans/2026-12-24-contracts-and-verifier-1-3.md is its plan.

add_library(endo-verifier STATIC
    Proofs.cpp
    Proofs.hpp
    Questions.cpp
    Questions.hpp
    SmtLib.cpp
    SmtLib.hpp
    Solver.hpp
    Terms.cpp
    Terms.hpp
    Z3Solver.cpp
    Z3Solver.hpp
)
target_include_directories(endo-verifier PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(endo-verifier PUBLIC endo-typedtree core::platform)
enable_sanitizers(endo-verifier)
enable_clang_tidy(endo-verifier)

if(ENDO_TESTING)
    add_executable(test-endo-verifier
        test_main.cpp
        SmtLib_test.cpp
        Questions_test.cpp
    )
    target_link_libraries(test-endo-verifier PRIVATE endo-verifier endo-frontend endo-platform core::testing
                                                     Catch2::Catch2)
    # A solver for the tests that ask one: -DENDO_TEST_Z3=<path>. Without it, they are skipped.
    set(ENDO_TEST_Z3 "" CACHE FILEPATH "The Z3 that the tests of the verifier ask")
    target_compile_definitions(test-endo-verifier PRIVATE
        ENDO_TEST_Z3="${ENDO_TEST_Z3}"
        ENDO_STRICT_TESTS_DIR="${CMAKE_SOURCE_DIR}/tests")
    add_test(NAME test-endo-verifier COMMAND test-endo-verifier)
    enable_sanitizers(test-endo-verifier)
    enable_clang_tidy(test-endo-verifier)
    enable_static_linking(test-endo-verifier)

    # Runs programs too, so it needs the runtime.
    add_executable(test-endo-soundness
        ../runtime/test_main.cpp
        Soundness_test.cpp
    )
    target_link_libraries(test-endo-soundness PRIVATE endo-verifier endo-program endo-frontend endo-platform
                                                      core::testing Catch2::Catch2)
    target_compile_definitions(test-endo-soundness PRIVATE ENDO_TEST_Z3="${ENDO_TEST_Z3}")
    add_test(NAME test-endo-soundness COMMAND test-endo-soundness)
    enable_sanitizers(test-endo-soundness)
    enable_clang_tidy(test-endo-soundness)
    enable_static_linking(test-endo-soundness)
endif()
