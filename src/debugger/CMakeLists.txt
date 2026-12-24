# Programs under a debugger.
add_library(endo-debugger STATIC
    Values.cpp
    Values.hpp
)
target_include_directories(endo-debugger PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(endo-debugger PUBLIC endo-codegen endo-runtime isoline::core PRIVATE endo-frontend)
enable_sanitizers(endo-debugger)
enable_clang_tidy(endo-debugger)
