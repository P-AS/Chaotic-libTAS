# Unit tests, most of them from upstream libTAS: each test program is run by libTAS, and its
# output is compared with the one in outputs/. See run-tests.sh
enable_language(C)
pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)

# run-tests.sh writes the test outputs in the current directory, and uses a
# tests/ subdirectory of the build directory
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})

foreach(_test basic fd_content mmap_types memfd_state memfd_contents pipes altstack tls_threads thread_restore)
    add_executable(${_test} ${_test}.c)
    target_link_libraries(${_test} PRIVATE PkgConfig::SDL2 Threads::Threads)

    add_test(NAME ${_test}
        COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/run-tests.sh $<TARGET_FILE:${_test}>
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
    # The tests must not use the settings and data of the user
    set_tests_properties(${_test} PROPERTIES
        RUN_SERIAL TRUE
        TIMEOUT 120
        ENVIRONMENT "srcdir=${CMAKE_CURRENT_SOURCE_DIR};top_builddir=${PROJECT_BINARY_DIR};XDG_CONFIG_HOME=${CMAKE_CURRENT_BINARY_DIR}/config;XDG_DATA_HOME=${CMAKE_CURRENT_BINARY_DIR}/data")
endforeach()
