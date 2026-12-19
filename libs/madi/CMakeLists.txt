set(MADI_MODULES
  src/madi.cppm src/common.cppm src/api.cppm src/value.cppm src/report.cppm src/junit.cppm src/expect.cppm src/engine.cppm src/discover.cppm)
set(MADI_PRIVATE_MODULES src/state.cppm)
set(MADI_SOURCES src/runtime.cpp src/isolate.cpp src/junit.cpp)

add_library(madi STATIC)
add_library(madi::madi ALIAS madi)
private_gcc_enable_modules(madi PROFILE stack_profile)
target_sources(madi PUBLIC FILE_SET CXX_MODULES BASE_DIRS src FILES ${MADI_MODULES})
target_sources(madi PRIVATE FILE_SET madi_private TYPE CXX_MODULES BASE_DIRS src FILES ${MADI_PRIVATE_MODULES})
target_sources(madi PRIVATE ${MADI_SOURCES})
target_compile_definitions(madi PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(madi PUBLIC private_gcc::std29 hoshino::hoshino)
target_sources(madi INTERFACE "$<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>:$<TARGET_OBJECTS:stack_runner_manifest>>")

# madi.bench: the benchmark half (formerly Munchkin). A second module in its own static library
# so test runners do not link the measurement runtime; it imports madi for the shared engine.
set(MADI_BENCH_MODULES
  src/bench/bench.cppm src/bench/api.cppm src/bench/clock.cppm src/bench/stats.cppm src/bench/measure.cppm
  src/bench/counters.cppm src/bench/report.cppm src/bench/discover.cppm src/bench/compare.cppm)
set(MADI_BENCH_PRIVATE_MODULES src/bench/state.cppm)
set(MADI_BENCH_SOURCES src/bench/runtime.cpp)
add_library(madi_benchmark STATIC)
add_library(madi::bench ALIAS madi_benchmark)
private_gcc_enable_modules(madi_benchmark PROFILE stack_profile)
target_sources(madi_benchmark PUBLIC FILE_SET CXX_MODULES BASE_DIRS src FILES ${MADI_BENCH_MODULES})
target_sources(madi_benchmark PRIVATE FILE_SET madi_bench_private TYPE CXX_MODULES BASE_DIRS src FILES ${MADI_BENCH_PRIVATE_MODULES})
target_sources(madi_benchmark PRIVATE ${MADI_BENCH_SOURCES})
target_compile_definitions(madi_benchmark PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(madi_benchmark PUBLIC private_gcc::std29 hoshino::hoshino madi)
target_sources(madi_benchmark INTERFACE "$<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>:$<TARGET_OBJECTS:stack_runner_manifest>>")
stack_publish_effects(madi_benchmark)

add_library(madi_alloc OBJECT src/bench/alloc.cpp)
add_library(madi::alloc ALIAS madi_alloc)
private_gcc_enable_modules(madi_alloc PROFILE stack_profile)
target_link_libraries(madi_alloc PUBLIC madi_benchmark)
target_link_options(madi_alloc INTERFACE
  "LINKER:--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free"
  "LINKER:--wrap=_aligned_malloc,--wrap=_aligned_realloc,--wrap=_aligned_free")

option(MADI_TESTS "Build madi's regression suite" ON)
option(MADI_BENCH "Build the native Madi benchmark" ON)
if(MADI_TESTS)
  add_subdirectory(tests)
  add_subdirectory(tests/bench)
endif()
if(MADI_BENCH)
  add_subdirectory(bench)
  add_subdirectory(bench/self)
endif()

stack_publish_effects(madi)
