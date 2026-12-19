add_library(miyako_bench_modules STATIC)
target_sources(miyako_bench_modules PUBLIC FILE_SET CXX_MODULES FILES
  workloads.cppm planning_bench.cppm scaling.cppm goap_growth.cppm goap_8.cppm goap_32.cppm goap_128.cppm)
private_gcc_enable_modules(miyako_bench_modules PROFILE stack_profile)
target_link_libraries(miyako_bench_modules PUBLIC miyako::ecs miyako_flow_reference madi::bench)

add_executable(miyako_bench bench_main.cpp)
private_gcc_enable_modules(miyako_bench PROFILE stack_profile)
target_link_libraries(miyako_bench PRIVATE miyako_bench_modules madi::alloc)
madi_discover_benchmarks(miyako_bench PREFIX "bench.miyako." LABEL miyako)
