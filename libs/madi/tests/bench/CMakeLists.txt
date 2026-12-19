madi_add_test_runner(madi_bench_tests PREFIX "madi.bench." LABEL madi MODULES
  measure.cppm clock.cppm stats.cppm counters.cppm assembly.cppm discovery.cppm)
target_link_libraries(madi_bench_tests PRIVATE madi::bench madi::alloc)

add_executable(madi_bench_sample runner.cpp)
private_gcc_enable_modules(madi_bench_sample PROFILE stack_profile)
target_sources(madi_bench_sample PRIVATE FILE_SET CXX_MODULES FILES cases.cppm)
target_link_libraries(madi_bench_sample PRIVATE madi::bench madi::alloc)
madi_discover_benchmarks(madi_bench_sample PREFIX "bench.madi.sample." LABEL madi)
add_dependencies(madi_bench_tests madi_bench_sample)
add_test(NAME madi.bench.runner COMMAND "${POWERSHELL7_EXECUTABLE}" -NoProfile -File
  "${CMAKE_CURRENT_SOURCE_DIR}/runner.ps1" -Executable "$<TARGET_FILE:madi_bench_sample>")

if(CMAKE_BUILD_TYPE STREQUAL "Release")
  add_test(NAME madi.bench.assembly COMMAND "${POWERSHELL7_EXECUTABLE}" -NoProfile -File
    "${CMAKE_CURRENT_SOURCE_DIR}/assembly.ps1" -Objdump "${CMAKE_OBJDUMP}" -Binary "$<TARGET_FILE:madi_bench_tests>")
endif()

set_tests_properties(madi.bench.runner madi.bench.assembly PROPERTIES LABELS madi)

# Programs that must not compile; each names its expected diagnostic on line 1.
stack_add_rejections(madi_bench LINK madi::bench CASES
  reject/signature.cpp reject/duplicate.cpp reject/template_signature.cpp reject/arity.cpp
  reject/pack.cpp reject/constraint.cpp reject/args_arity.cpp reject/forbid.cpp
  reject/relative_unknown.cpp reject/fixture_const.cpp reject/types_missing.cpp)
