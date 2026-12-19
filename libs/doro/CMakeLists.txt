set(DORO_MODULES
  src/doro.cppm src/api.cppm src/control.cppm src/wire.cppm src/produce.cppm src/codec.cppm src/format.cppm
  src/macros.cppm src/trace.cppm src/runtime.cppm)
set(DORO_SOURCES
  src/clock.cpp src/rings.cpp src/sinks.cpp src/writer.cpp)
set(DORO_TEST_SOURCES tests/suites.cpp tests/platform.cpp tests/allocations.cpp)
set(DORO_REJECT_CASES tests/reject/format.cpp tests/reject/pointer.cpp tests/reject/duplicate_severity.cpp
  tests/reject/bad_bound.cpp tests/reject/effect.cpp)
set(DORO_BENCH_MODULES bench/adapter.cppm)
set(DORO_BENCH_SOURCES bench/driver.cpp)

add_library(doro STATIC)
add_library(doro::doro ALIAS doro)
private_gcc_enable_modules(doro PROFILE stack_profile)
target_sources(doro PUBLIC FILE_SET CXX_MODULES BASE_DIRS src FILES ${DORO_MODULES})
target_sources(doro PRIVATE FILE_SET doro_private TYPE CXX_MODULES BASE_DIRS src FILES ${DORO_PRIVATE_MODULES})
target_sources(doro PRIVATE ${DORO_SOURCES})
target_compile_definitions(doro PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(doro PUBLIC private_gcc::std29 hoshino::hoshino
  PRIVATE synchronization)
option(DORO_TESTS "Build doro's tests" ON)
option(DORO_BENCH "Build the doro benchmark" ON)
if(DORO_TESTS)
  add_executable(doro_tests)
  private_gcc_enable_modules(doro_tests PROFILE stack_profile)
  target_sources(doro_tests PRIVATE ${DORO_TEST_SOURCES}
                 PRIVATE FILE_SET CXX_MODULES FILES tests/suites.cppm)
  target_link_libraries(doro_tests PRIVATE doro madi::madi)
  # Also one CTest per case, labelled by madi tags.
  madi_discover_tests(doro_tests PREFIX "doro." LABEL doro)
  # Programs that must not compile; each names its expected diagnostic on line 1.
  stack_add_rejections(doro LINK doro CASES ${DORO_REJECT_CASES})
endif()
if(DORO_BENCH)
  file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bench")
  set_source_files_properties(bench/driver.cpp PROPERTIES
    COMPILE_DEFINITIONS "DORO_BENCH_DIR=\"${CMAKE_CURRENT_BINARY_DIR}/bench\"")
  add_library(doro_bench_adapter STATIC)
  private_gcc_enable_modules(doro_bench_adapter PROFILE stack_profile)
  target_sources(doro_bench_adapter PUBLIC FILE_SET CXX_MODULES BASE_DIRS bench FILES ${DORO_BENCH_MODULES})
  target_link_libraries(doro_bench_adapter PUBLIC doro)
endif()
if(DORO_BENCH)
  add_executable(doro_bench bench/driver.cpp)
  private_gcc_enable_modules(doro_bench PROFILE stack_profile)
  target_link_libraries(doro_bench PRIVATE doro_bench_adapter)
endif()

stack_publish_effects(doro)
stack_add_rejection(doro private_clock SOURCE tests/reject/private_clock.cpp LINK doro)
