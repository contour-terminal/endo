# Endo HTTP Client Library
# RAII wrapper around libcurl for HTTP requests.

add_library(endo-http STATIC
    CurlLibrary.hpp
    CurlLibrary.cpp
    HttpClient.hpp
    HttpClient.cpp
    LocalTcpListener.hpp
    LocalTcpListener.cpp
)

# Where the system has a shared libcurl, it is loaded only when something is fetched. The name is that of its interface,
# which has not changed since 2006.
if(UNIX AND NOT EMSCRIPTEN AND NOT ENABLE_STATIC_LINKING AND THIRDPARTY_BUILTIN_CURL STREQUAL "system package")
    if(APPLE)
        set(_curl_library "/usr/lib/libcurl.4.dylib")
    else()
        set(_curl_library "libcurl.so.4")
    endif()
    target_compile_definitions(endo-http PRIVATE ENDO_CURL_LIBRARY="${_curl_library}")
    target_include_directories(endo-http SYSTEM PUBLIC $<TARGET_PROPERTY:CURL::libcurl,INTERFACE_INCLUDE_DIRECTORIES>)
    target_link_libraries(endo-http PUBLIC ${CMAKE_DL_LIBS})
else()
    target_link_libraries(endo-http PUBLIC CURL::libcurl)
endif()
target_include_directories(endo-http PUBLIC ${CMAKE_SOURCE_DIR}/src)

# Enable sanitizers and clang-tidy for the production library (always).
enable_sanitizers(endo-http)
enable_clang_tidy(endo-http)

# Unit tests
if(ENDO_TESTING)
    add_executable(test-endo-http
        test_main.cpp
        HttpClient_test.cpp
    )
    target_link_libraries(test-endo-http endo-http core::testing Catch2::Catch2)
    add_test(NAME test-endo-http COMMAND test-endo-http)
    enable_sanitizers(test-endo-http)
    enable_clang_tidy(test-endo-http)
endif()
