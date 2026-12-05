add_executable(iso9660_tests
    main.cpp
    test_normal.cpp
    test_reloc.cpp
    test_attacks.cpp
    test_robust.cpp
    test_api.cpp
)

target_link_libraries(iso9660_tests PRIVATE iso9660_scan)
target_include_directories(iso9660_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(iso9660_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME iso9660_unit_tests COMMAND iso9660_tests)

if(TARGET gen_samples AND TARGET iso9660_scan_cli)
    set(ISO9660_SAMPLE_DIR "${CMAKE_BINARY_DIR}/samples")
    add_test(NAME generate_samples COMMAND gen_samples "${ISO9660_SAMPLE_DIR}")

    # Clean samples must exit 0 (no HIGH/CRITICAL findings).
    add_test(NAME cli_normal
        COMMAND iso9660_scan_cli "${ISO9660_SAMPLE_DIR}/normal.iso")
    set_tests_properties(cli_normal PROPERTIES DEPENDS generate_samples)

    add_test(NAME cli_reloc_benign
        COMMAND iso9660_scan_cli "${ISO9660_SAMPLE_DIR}/reloc_benign.iso")
    set_tests_properties(cli_reloc_benign PROPERTIES DEPENDS generate_samples)

    add_test(NAME cli_json_normal
        COMMAND iso9660_scan_cli --json "${ISO9660_SAMPLE_DIR}/normal.iso")
    set_tests_properties(cli_json_normal PROPERTIES DEPENDS generate_samples)

    # Attack samples must exit 1 (HIGH/CRITICAL findings); WILL_FAIL inverts
    # CTest's expectation so a non-zero exit is the passing result.
    foreach(sample
        ce_cycle ce_oob cl_loop pl_loop overlap nm_attacks sl_escape sl_nul
        sl_component_oob endian_disguise integer_overflow)
        add_test(NAME cli_${sample}
            COMMAND iso9660_scan_cli "${ISO9660_SAMPLE_DIR}/${sample}.iso")
        set_tests_properties(cli_${sample} PROPERTIES
            DEPENDS generate_samples
            WILL_FAIL TRUE)
    endforeach()

    add_test(NAME cli_version COMMAND iso9660_scan_cli --version)
    add_test(NAME cli_usage_no_args COMMAND iso9660_scan_cli)
    set_tests_properties(cli_usage_no_args PROPERTIES WILL_FAIL TRUE)
endif()
