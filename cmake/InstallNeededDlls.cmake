# Installs the DLLs that other DLLs need, such as the zlib1.dll of libcurl.dll. CMake does not know them as targets, so
# $<TARGET_RUNTIME_DLLS> does not have them. Runs during the installation, on Windows.
#
#   ENDO_DLLS         the DLLs of the program
#   ENDO_DLL_DIRS     where theirs are looked for, beside the folder of each and those of Windows
#   ENDO_DESTINATION  where to put them
file(GET_RUNTIME_DEPENDENCIES
     LIBRARIES ${ENDO_DLLS}
     DIRECTORIES ${ENDO_DLL_DIRS}
     PRE_EXCLUDE_REGEXES "^api-ms-" "^ext-ms-"
     # What Windows has itself. The runtime of the C++ compiler is there too on some machines, and Packaging.cmake adds it.
     POST_EXCLUDE_REGEXES "[/\\][Ss][Yy][Ss][Tt][Ee][Mm]32[/\\]"
     RESOLVED_DEPENDENCIES_VAR _needed)
foreach(_dll IN LISTS _needed)
    file(INSTALL DESTINATION "${ENDO_DESTINATION}" TYPE SHARED_LIBRARY FILES "${_dll}")
endforeach()
