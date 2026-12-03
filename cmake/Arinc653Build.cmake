# Arinc653Build.cmake
#
# Integration helper for avionics integration builds. Adds a build target that
# runs the a653-validate gate over an ARINC 653 configuration file at build
# time, so malformed/unsafe deployments fail the integration build before the
# partition loader is ever invoked.
#
# Example:
#   include(path/to/Arinc653Build.cmake)
#   arinc653_validate_config(
#       TARGET validate_my_ima_config
#       CONFIG ${CMAKE_SOURCE_DIR}/config/ima_system.json
#       STRICT_FLOW
#       WARNINGS_AS_ERRORS)

include(CMakeParseArguments)

function(arinc653_validate_config)
    set(options STRICT_FLOW WARNINGS_AS_ERRORS NO_CASCADE NO_ALIGNMENT)
    set(oneValueArgs TARGET CONFIG)
    set(multiValueArgs EXTRA_ARGS)
    cmake_parse_arguments(ARINC653 "${options}" "${oneValueArgs}" "${multiValueArgs}" ${ARGN})

    if(NOT ARINC653_TARGET)
        message(FATAL_ERROR "arinc653_validate_config: TARGET is required")
    endif()
    if(NOT ARINC653_CONFIG)
        message(FATAL_ERROR "arinc653_validate_config: CONFIG is required")
    endif()

    set(validate_args)
    if(ARINC653_STRICT_FLOW)
        list(APPEND validate_args --strict-flow)
    endif()
    if(ARINC653_WARNINGS_AS_ERRORS)
        list(APPEND validate_args --warnings-as-errors)
    endif()
    if(ARINC653_NO_CASCADE)
        list(APPEND validate_args --no-cascade)
    endif()
    if(ARINC653_NO_ALIGNMENT)
        list(APPEND validate_args --no-alignment)
    endif()
    if(ARINC653_EXTRA_ARGS)
        list(APPEND validate_args ${ARINC653_EXTRA_ARGS})
    endif()

    add_custom_target(${ARINC653_TARGET} ALL
        COMMAND $<TARGET_FILE:a653_validate> ${validate_args} ${ARINC653_CONFIG}
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        COMMENT "ARINC 653 verification gate: ${ARINC653_CONFIG}"
        VERBATIM)

    if(TARGET a653_validate)
        add_dependencies(${ARINC653_TARGET} a653_validate)
    endif()
endfunction()
