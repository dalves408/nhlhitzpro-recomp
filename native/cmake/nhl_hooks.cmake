# Guest functions that hand-written code wraps although the game calls them
# directly (RECOMP_ABI_CALL), which recomp_lookup_manual() never sees. The
# generated definition is renamed in the one file that holds it, and
# src/recomp_manual.c defines the original name, so every direct call reaches
# the wrapper and the wrapper calls the renamed original.
#   sub_002F7831  XAPI XInputGetState -> nhl_xapi_XInputGetState (netplay input)
#   sub_001D4910  game timer (rdtsc)  -> nhl_orig_001D4910 (frame-exact virtual time)
function(nhl_hook_generated_functions sources)
    set(hooks "sub_002F7831=nhl_xapi_XInputGetState" "sub_001D4910=nhl_orig_001D4910")
    foreach(hook ${hooks})
        string(REPLACE "=" ";" pair "${hook}")
        list(GET pair 0 name)
        set(found "")
        foreach(src ${sources})
            file(STRINGS "${src}" hit REGEX "^void ${name}[(]void[)]")
            if(hit)
                set_property(SOURCE "${src}" APPEND PROPERTY COMPILE_DEFINITIONS "${hook}")
                set(found "${src}")
                break()
            endif()
        endforeach()
        if(NOT found)
            message(FATAL_ERROR "nhl_hooks: no generated file defines ${name}")
        endif()
    endforeach()
endfunction()
