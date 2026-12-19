set(SUNNA_BENCH_MODULES
  kernels.cppm
  peer.cppm
  loopback.cppm
  rpc.cppm
  session.cppm
)
configure_file(main.cpp.in main.cpp @ONLY)
add_executable(sunna_bench "${CMAKE_CURRENT_BINARY_DIR}/main.cpp")
private_gcc_enable_modules(sunna_bench PROFILE stack_profile)
target_sources(sunna_bench PRIVATE FILE_SET CXX_MODULES FILES ${SUNNA_BENCH_MODULES})
target_link_libraries(sunna_bench PRIVATE sunna::sunna sunna_fixture madi::alloc)
madi_discover_benchmarks(sunna_bench PREFIX "bench.sunna." LABEL sunna)

add_executable(sunna_movement EXCLUDE_FROM_ALL movement.cpp)
private_gcc_enable_modules(sunna_movement PROFILE stack_profile)
target_link_libraries(sunna_movement PRIVATE sunna_fixture madi::bench)
