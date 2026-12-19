include_guard(GLOBAL)

# PREFIX scopes CTest names and LABEL tags the owning project.
function(madi_discover_benchmarks target)
  stack_discover_runner("${target}" madi_benchmarks "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/bench-discover.cmake" ${ARGN})
endfunction()
