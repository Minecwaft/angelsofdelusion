set(REISA_BENCH_MODULES
  entities.cppm
  iteration.cppm
  churn.cppm
  scaling.cppm
  events.cppm
  hierarchy.cppm
  parallel.cppm
  snapshot.cppm
  dynamic.cppm
  suite.cppm
)
# main.cpp is generated rather than switched by a compile definition: a per-target definition would
# make CMake synthesize a second `std` CMI for this target.
set(REISA_REPLICATION_IMPORT "")
set(REISA_REPLICATION_COMMAND "")
if(REISA_SUNNA)
  list(APPEND REISA_BENCH_MODULES replication.cppm)
  set(REISA_REPLICATION_IMPORT "import reisa_bench.replication;")
  set(REISA_REPLICATION_COMMAND [[, {"--replicas", ^^reisa_bench::replica_footprint}, {"--staged", ^^reisa_bench::staged_replay}, {"--session-replay", ^^reisa_bench::session_replay}]])
endif()
configure_file(main.cpp.in main.cpp @ONLY)
add_executable(reisa_bench "${CMAKE_CURRENT_BINARY_DIR}/main.cpp")
private_gcc_enable_modules(reisa_bench PROFILE stack_profile)
target_sources(reisa_bench PRIVATE FILE_SET CXX_MODULES FILES ${REISA_BENCH_MODULES})
target_link_libraries(reisa_bench PRIVATE reisa::reisa madi::alloc)
if(REISA_SUNNA)
  target_link_libraries(reisa_bench PRIVATE reisa::sunna)
endif()

madi_discover_benchmarks(reisa_bench PREFIX "bench.reisa." LABEL reisa)
