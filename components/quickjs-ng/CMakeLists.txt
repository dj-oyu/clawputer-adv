option(CP_QJS_ARENA_EXPERIMENT "Enable per-VM QuickJS arena diagnostics" OFF)
set(qjs_source "upstream/quickjs.c")
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    idf_build_get_property(python PYTHON)
    set(overlay "${CMAKE_CURRENT_SOURCE_DIR}/arena_experiment.py")
    set(qjs_source "${CMAKE_CURRENT_BINARY_DIR}/quickjs_firmware.c")
    set(arena_profile --firmware)
    if(CP_QJS_ARENA_EXPERIMENT)
        set(qjs_source "${CMAKE_CURRENT_BINARY_DIR}/quickjs_experiment.c")
        unset(arena_profile)
    endif()
    add_custom_command(OUTPUT "${qjs_source}"
        COMMAND "${python}" "${overlay}" "${qjs_source}" ${arena_profile}
        DEPENDS "${overlay}" "${CMAKE_CURRENT_SOURCE_DIR}/note_session.inc" "${CMAKE_CURRENT_SOURCE_DIR}/upstream/quickjs.c"
        VERBATIM)
endif()

idf_component_register(
    SRCS
        "upstream/dtoa.c"
        "upstream/libregexp.c"
        "upstream/libunicode.c"
        "${qjs_source}"
    INCLUDE_DIRS "upstream"
)

if(CP_QJS_ARENA_EXPERIMENT)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC CP_QJS_ARENA_EXPERIMENT=1)
endif()

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    _GNU_SOURCE
    QUICKJS_NG_BUILD
)

target_compile_options(${COMPONENT_LIB} PRIVATE
    -Wno-format
    -Wno-unused-parameter
    -Wno-sign-compare
    -Wno-missing-field-initializers
    -Wno-implicit-fallthrough
    -Wno-format-truncation
    -Wno-array-bounds
    -Wno-maybe-uninitialized
)
