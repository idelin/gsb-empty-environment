set(module_build_dir "${GSB_BINARY_DIR}/module-smoke")
file(MAKE_DIRECTORY "${module_build_dir}")

set(module_pcm "${module_build_dir}/gsb.sexpr.pcm")
set(module_object "${module_build_dir}/gsb_sexpr.cppm.o")
set(module_executable "${module_build_dir}/module_smoke")

function(gsb_run_command description)
  execute_process(
    COMMAND ${ARGN}
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_STRIP_TRAILING_WHITESPACE)
  if(NOT result EQUAL 0)
    message(FATAL_ERROR
      "${description} failed (${result}):\n${output}\n${error}")
  endif()
endfunction()

gsb_run_command("Compiling gsb.sexpr module interface"
  "${GSB_CXX_COMPILER}" -std=c++20 -fcxx-modules
  "-I${GSB_SOURCE_DIR}/include"
  -fmodule-name=gsb.sexpr
  "-fmodule-output=${module_pcm}"
  -c "${GSB_SOURCE_DIR}/src/gsb_sexpr.cppm"
  -o "${module_object}")

gsb_run_command("Compiling module smoke consumer"
  "${GSB_CXX_COMPILER}" -std=c++20 -fcxx-modules
  "-fmodule-file=gsb.sexpr=${module_pcm}"
  "${GSB_SOURCE_DIR}/tests/module_smoke.cpp"
  "${module_object}"
  -o "${module_executable}")

gsb_run_command("Running module smoke" "${module_executable}")
message(STATUS "gsb.sexpr module smoke passed")
