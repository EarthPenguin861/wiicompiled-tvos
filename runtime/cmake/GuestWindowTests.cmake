# Checked path against every layout of the tvOS guest memory backend, on Linux.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    foreach(_window 0 514 1024)
        set(_target mkw_guest_window_${_window}_tests)
        add_executable(${_target}
            "${MKW_TEST_RUNTIME_DIR}/tests/guest_window_tests.cpp"
            "${MKW_TEST_RUNTIME_DIR}/src/memory.cpp"
            "${MKW_TEST_RUNTIME_DIR}/src/platform/tvos/guest_flat_memory_tvos.cpp"
            "${MKW_TEST_RUNTIME_DIR}/src/recomp_mod_loader.cpp"
            "${MKW_TEST_RUNTIME_DIR}/src/hle/hollywood_gpio.cpp"
            "${MKW_TEST_RUNTIME_DIR}/src/ppc_quantized.cpp")
        target_include_directories(${_target} PRIVATE
            "${MKW_TEST_RUNTIME_DIR}/include" "${MKW_TEST_RUNTIME_DIR}/third_party/toml11")
        target_compile_definitions(${_target} PRIVATE MKW_GUEST_WINDOW_HOST_TEST)
        if(NOT _window EQUAL 0)
            target_compile_definitions(${_target} PRIVATE MKW_GUEST_WINDOW_MB=${_window})
        endif()
        target_compile_features(${_target} PRIVATE cxx_std_20)
        target_compile_options(${_target} PRIVATE -O2 -w)
        set_target_properties(${_target} PROPERTIES UNITY_BUILD OFF)
        find_package(Threads REQUIRED)
        target_link_libraries(${_target} PRIVATE Threads::Threads)
        add_test(NAME ${_target} COMMAND ${_target})
    endforeach()
endif()

# The MKW_FAST_SINGLES forms of the guest float helpers against the forms they replace (AArch64 hosts).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(mkw_fast_paths_tests "${MKW_TEST_RUNTIME_DIR}/tests/fast_paths_tests.cpp")
    target_include_directories(mkw_fast_paths_tests PRIVATE "${MKW_TEST_RUNTIME_DIR}/include")
    target_compile_definitions(mkw_fast_paths_tests PRIVATE MKW_GUEST_WINDOW_HOST_TEST)
    target_compile_features(mkw_fast_paths_tests PRIVATE cxx_std_20)
    target_compile_options(mkw_fast_paths_tests PRIVATE -O2 -fno-fast-math -ffp-contract=off -w)
    add_test(NAME mkw_fast_paths_tests COMMAND mkw_fast_paths_tests)
endif()
