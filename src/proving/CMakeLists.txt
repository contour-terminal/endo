# Says in errors what is not proven about a program: joins the front end and the verifier, and knows no runtime.
add_library(endo-proving STATIC Proving.cpp Proving.hpp)
target_include_directories(endo-proving PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(endo-proving PUBLIC endo-frontend endo-typedtree endo-verifier)
enable_sanitizers(endo-proving)
enable_clang_tidy(endo-proving)
