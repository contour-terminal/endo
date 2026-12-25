# The verifier: proves that the checks in a program never fail. It works on the typed tree and knows neither the front
# end nor the runtime; docs/superpowers/plans/2026-12-24-contracts-and-verifier-1-3.md is its plan.

add_library(endo-verifier STATIC
    DirectSolver.cpp
    DirectSolver.hpp
    InstalledSolver.cpp
    InstalledSolver.hpp
    KeptProofs.cpp
    KeptProofs.hpp
    Lists.cpp
    Lists.hpp
    Messages.cpp
    Messages.hpp
    Proofs.cpp
    Proofs.hpp
    Questions.cpp
    Questions.hpp
    ScriptRunner.hpp
    SmtLib.cpp
    SmtLib.hpp
    Solver.hpp
    SolverProcess.cpp
    SolverProcess.hpp
    SolverWorker.cpp
    SolverWorker.hpp
    Terms.cpp
    Terms.hpp
    WorkerSolver.cpp
    WorkerSolver.hpp
    Z3Library.cpp
    Z3Library.hpp
)
target_include_directories(endo-verifier PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(endo-verifier PUBLIC endo-typedtree endo-platform core::platform PRIVATE endo-z3)
enable_sanitizers(endo-verifier)
enable_clang_tidy(endo-verifier)

if(ENDO_TESTING)
    add_executable(test-endo-verifier
        test_main.cpp
        KeptProofs_test.cpp
        Messages_test.cpp
        SmtLib_test.cpp
        SolverProcess_test.cpp
        Questions_test.cpp
        TestSolver.hpp
        WorkerSolver_test.cpp
    )
    target_link_libraries(test-endo-verifier PRIVATE endo-verifier endo-frontend endo-platform core::testing
                                                     Catch2::Catch2)
    target_compile_definitions(test-endo-verifier PRIVATE
        ENDO_STRICT_TESTS_DIR="${CMAKE_SOURCE_DIR}/tests")
    add_test(NAME test-endo-verifier COMMAND test-endo-verifier)
    enable_sanitizers(test-endo-verifier)
    enable_clang_tidy(test-endo-verifier)
    enable_static_linking(test-endo-verifier)

    # Runs programs too, so it needs the runtime.
    add_executable(test-endo-soundness
        test_main.cpp
        Soundness_test.cpp
        TestSolver.hpp
    )
    target_link_libraries(test-endo-soundness PRIVATE endo-verifier endo-program endo-frontend endo-platform
                                                      core::testing Catch2::Catch2)
    add_test(NAME test-endo-soundness COMMAND test-endo-soundness)
    enable_sanitizers(test-endo-soundness)
    enable_clang_tidy(test-endo-soundness)
    enable_static_linking(test-endo-soundness)
endif()
