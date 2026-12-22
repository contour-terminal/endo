# Endo's future runtime on Isoline, which will replace CoreVM.
#
# So far only a test that Isoline works in every configuration endo is built in. endo itself does not
# link Isoline yet, which is why cmake/EndoThirdParties.cmake adds Isoline only with ENDO_TESTING.

if(ENDO_TESTING)
    add_executable(test-endo-runtime
        test_main.cpp
        Isoline_test.cpp
    )
    target_link_libraries(test-endo-runtime isoline::text core::testing Catch2::Catch2)
    add_test(NAME test-endo-runtime COMMAND test-endo-runtime)
    enable_sanitizers(test-endo-runtime)
    enable_clang_tidy(test-endo-runtime)
    # The static binary is a configuration of its own: signal handling, threads and executable memory
    # behave differently there, so its CI job has to run this test statically linked too.
    enable_static_linking(test-endo-runtime)
endif()
