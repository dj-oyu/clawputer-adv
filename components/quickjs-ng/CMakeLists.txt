idf_component_register(
    SRCS
        "upstream/dtoa.c"
        "upstream/libregexp.c"
        "upstream/libunicode.c"
        "upstream/quickjs.c"
    INCLUDE_DIRS "upstream"
)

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
