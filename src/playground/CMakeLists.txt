# The playground: the front end and the code generator for a web page. What they make runs on the engine of the browser,
# as WebAssembly itself. Built only with Emscripten.

add_executable(endo-playground Bridge.cpp Compilation.cpp Compilation.hpp)
target_link_libraries(endo-playground PRIVATE endo-codegen endo-frontend endo-runtime-module nlohmann_json::nlohmann_json)
target_link_options(endo-playground PRIVATE
    # A module that a page, a worker or node can import, with a function that makes an instance.
    -sMODULARIZE=1 -sEXPORT_ES6=1 -sEXPORT_NAME=createEndoCompiler -sENVIRONMENT=web,worker,node
    -sFILESYSTEM=0 -sALLOW_MEMORY_GROWTH=1
    # The parser and the checker call themselves for each level of a program.
    -sSTACK_SIZE=4MB
    -sEXPORTED_RUNTIME_METHODS=UTF8ToString,stringToNewUTF8,HEAPU8
    -sEXPORTED_FUNCTIONS=_free
    --no-entry
)
set_target_properties(endo-playground PROPERTIES SUFFIX ".mjs")
endo_assemble_wat("${CMAKE_CURRENT_SOURCE_DIR}/texts.wat" "${CMAKE_CURRENT_BINARY_DIR}/texts.wasm")
add_custom_target(endo-playground-texts ALL DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/texts.wasm")
add_dependencies(endo-playground endo-playground-texts)
foreach(script IN ITEMS run.mjs node.mjs)
    configure_file("${script}" "${CMAKE_CURRENT_BINARY_DIR}/${script}" COPYONLY)
endforeach()
