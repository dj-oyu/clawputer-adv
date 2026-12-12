set(MINIMP3_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../third_party/minimp3")
if(NOT EXISTS "${MINIMP3_ROOT}/minimp3.h")
    message(FATAL_ERROR
        "minimp3 Git submodule is missing. Run git submodule update --init --checkout "
        "-- third_party/minimp3 (or python tools/prepare_minimp3.py) before building. "
        "CMake never downloads dependencies.")
endif()
set(MINIMP3_INCLUDE "${CMAKE_CURRENT_BINARY_DIR}/include")
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    idf_build_get_property(python PYTHON)
    set(overlay "${CMAKE_CURRENT_LIST_DIR}/workspace_overlay.py")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${overlay}" "${MINIMP3_ROOT}/minimp3.h")
    file(MAKE_DIRECTORY "${MINIMP3_INCLUDE}")
    execute_process(COMMAND "${python}" "${overlay}"
        "${MINIMP3_ROOT}/minimp3.h" "${MINIMP3_INCLUDE}/minimp3.h"
        COMMAND_ERROR_IS_FATAL ANY)
endif()
idf_component_register(SRCS "minimp3.c" INCLUDE_DIRS "${MINIMP3_INCLUDE}")
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -fstack-usage)
