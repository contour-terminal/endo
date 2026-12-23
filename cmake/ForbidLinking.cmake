# endo_forbid_linking(<forbidden> <target>...)
#
# Fails the configuration if one of the targets links <forbidden>, directly or through another
# target. Call it after every target_link_libraries() that could add such a path. <forbidden> must be
# a target: a misspelled or removed name would otherwise pass without checking anything.

# Appends to <result> the chain of targets that leads from <target> to <forbidden>, if there is one.
function(_endo_find_link_path target forbidden result)
    set(visited "${ARGN}")
    set(found "")
    set(items "")
    foreach(property IN ITEMS LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
        get_target_property(value ${target} ${property})
        if(value)
            list(APPEND items ${value})
        endif()
    endforeach()

    # An item can be a generator expression such as $<LINK_ONLY:name>, so every word that could be a
    # target name is looked at.
    string(REGEX MATCHALL "[A-Za-z0-9_.+-]+(::[A-Za-z0-9_.+-]+)*" names "${items}")
    list(REMOVE_DUPLICATES names)

    foreach(name IN LISTS names)
        if(TARGET ${name})
            get_target_property(aliased ${name} ALIASED_TARGET)
            if(aliased)
                set(name ${aliased})
            endif()
        endif()
        if(name STREQUAL forbidden)
            set(found "${target};${name}")
            break()
        endif()
        if(TARGET ${name} AND NOT name IN_LIST visited)
            list(APPEND visited ${name})
            _endo_find_link_path(${name} ${forbidden} below ${visited})
            if(below)
                set(found "${target};${below}")
                break()
            endif()
        endif()
    endforeach()

    set(${result} "${found}" PARENT_SCOPE)
endfunction()

function(endo_forbid_linking forbidden)
    if(NOT TARGET ${forbidden})
        message(FATAL_ERROR "endo_forbid_linking: there is no target ${forbidden}")
    endif()
    foreach(target IN LISTS ARGN)
        _endo_find_link_path(${target} ${forbidden} path ${target})
        if(path)
            list(JOIN path " -> " chain)
            message(FATAL_ERROR "${target} must not depend on ${forbidden}, but it links it: ${chain}")
        endif()
    endforeach()
endfunction()
