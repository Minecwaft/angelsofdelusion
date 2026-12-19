add_library(norma STATIC EXCLUDE_FROM_ALL)
add_library(norma::norma ALIAS norma)
private_gcc_enable_modules(norma PROFILE stack_profile)
target_sources(norma PUBLIC FILE_SET CXX_MODULES BASE_DIRS src FILES
  src/norma.cppm src/limits.cppm src/error.cppm src/binary.cppm src/source.cppm
  src/cue.cppm src/disc.cppm src/iso9660.cppm src/archive.cppm src/system_cnf.cppm
  src/elf.cppm src/tim2.cppm src/vag.cppm src/digest.cppm
  src/batch.cppm
  src/disc_paths.cppm)
target_link_libraries(norma PUBLIC private_gcc::std29 hoshino::hoshino)
target_compile_definitions(norma PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)

add_library(norma_mpeg2 STATIC EXCLUDE_FROM_ALL)
add_library(norma::mpeg2 ALIAS norma_mpeg2)
private_gcc_enable_modules(norma_mpeg2 PROFILE stack_profile)
target_sources(norma_mpeg2 PUBLIC FILE_SET CXX_MODULES BASE_DIRS src FILES
  src/mpeg2.cppm src/mpeg2_tables.cppm src/mpeg2_kernels.cppm)
target_link_libraries(norma_mpeg2 PUBLIC norma)

# Offline forensics (fingerprints, coverage, text reports) for tools only.
add_library(norma_report STATIC EXCLUDE_FROM_ALL)
add_library(norma::report ALIAS norma_report)
private_gcc_enable_modules(norma_report PROFILE stack_profile)
target_sources(norma_report PUBLIC FILE_SET CXX_MODULES BASE_DIRS src FILES
  src/norma_report.cppm src/identify.cppm src/coverage.cppm src/report.cppm)
target_link_libraries(norma_report PUBLIC norma)

add_library(norma_fixtures STATIC EXCLUDE_FROM_ALL)
private_gcc_enable_modules(norma_fixtures PROFILE stack_profile)
target_sources(norma_fixtures PUBLIC FILE_SET CXX_MODULES FILES tests/fixtures.cppm)
target_link_libraries(norma_fixtures PUBLIC private_gcc::std29)
madi_add_test_runner(norma_tests PREFIX "norma." LABEL norma MODULES
  tests/limits.cppm tests/binary.cppm tests/source.cppm tests/cue.cppm tests/disc.cppm
  tests/iso9660.cppm tests/archive.cppm tests/system_cnf.cppm tests/elf.cppm tests/tim2.cppm tests/vag.cppm
  tests/report.cppm tests/digest.cppm tests/integration.cppm tests/mpeg2.cppm)
target_link_libraries(norma_tests PRIVATE norma_mpeg2 norma_report norma_fixtures madi::alloc madi::bench)
stack_tool(norma_tool tools/tool.cpp norma_report doro::doro)
stack_tool(norma_verify tools/verify.cpp norma_report norma_fixtures)
stack_tool(norma_bench bench/runner.cpp norma_mpeg2 norma_report norma_fixtures hoshino::zip madi::bench madi::alloc)
target_sources(norma_bench PRIVATE FILE_SET CXX_MODULES FILES bench/mpeg2.cppm)
madi_discover_benchmarks(norma_bench PREFIX "bench.norma." LABEL norma)
stack_add_rejections(norma LINK norma CASES tests/reject/hot_io.cpp tests/reject/hot_alloc.cpp)
stack_add_rejections(norma LINK norma CASES
  tests/reject/width.cpp
  tests/reject/pointer.cpp
  tests/reject/dynamic.cpp
  tests/reject/float.cpp
  tests/reject/endian.cpp
  tests/reject/literal.cpp
  tests/reject/pure_allocation.cpp
  tests/reject/pure_io.cpp
  tests/reject/pure_lock.cpp
  tests/reject/pure_state.cpp
  tests/reject/pure_throw.cpp)

stack_publish_effects(norma)
stack_add_rejection(norma private_idct SOURCE tests/reject/private_idct.cpp LINK norma_mpeg2)
