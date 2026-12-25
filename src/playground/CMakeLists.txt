# The playground: the front end and the code generator for a web page. What they make runs on the engine of the browser,
# as WebAssembly itself. Built only with Emscripten.

add_executable(endo-playground Bridge.cpp Colours.cpp Colours.hpp Compilation.cpp Compilation.hpp Natives.cpp Natives.hpp)
target_link_libraries(endo-playground PRIVATE endo-codegen endo-frontend endo-ide endo-natives endo-runtime-module nlohmann_json::nlohmann_json)
target_link_options(endo-playground PRIVATE
    # A module that a page, a worker or node can import, with a function that makes an instance.
    -sMODULARIZE=1 -sEXPORT_ES6=1 -sEXPORT_NAME=createEndoCompiler -sENVIRONMENT=web,worker,node
    -sFILESYSTEM=0 -sALLOW_MEMORY_GROWTH=1
    # The parser and the checker call themselves for each level of a program.
    -sSTACK_SIZE=4MB
    -sEXPORTED_RUNTIME_METHODS=UTF8ToString,stringToNewUTF8,HEAPU8
    -sEXPORTED_FUNCTIONS=_malloc,_free
    --no-entry
)
set_target_properties(endo-playground PROPERTIES SUFFIX ".mjs")
endo_assemble_wat("${CMAKE_CURRENT_SOURCE_DIR}/values.wat" "${CMAKE_CURRENT_BINARY_DIR}/values.wasm")
add_custom_target(endo-playground-values ALL DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/values.wasm")
add_dependencies(endo-playground endo-playground-values)
foreach(script IN ITEMS run.mjs node.mjs test.mjs run_test.mjs)
    configure_file("${script}" "${CMAKE_CURRENT_BINARY_DIR}/${script}" COPYONLY)
endforeach()
