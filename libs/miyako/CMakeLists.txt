stack_modules(miyako MODULES src/miyako.cppm src/runtime.cppm src/content.cppm LINK hoshino::hoshino)
add_library(miyako::miyako ALIAS miyako)

stack_modules(miyako_ecs MODULES
  src/ecs.cppm src/core.cppm src/codegen.cppm src/trace.cppm src/fsm.cppm
  src/bt.cppm src/utility.cppm src/goap.cppm src/flow_field.cppm
  LINK miyako reisa::reisa ibuki::ibuki)
add_library(miyako::ecs ALIAS miyako_ecs)

stack_modules(miyako_flow_reference MODULES tests/flow_reference.cppm LINK ibuki::ibuki)

option(MIYAKO_TESTS "Build the regression suite" ON)

add_executable(miyako_content EXCLUDE_FROM_ALL tools/content.cpp)
private_gcc_enable_modules(miyako_content PROFILE stack_profile)
target_link_libraries(miyako_content PRIVATE miyako::miyako)
if(MIYAKO_TESTS)
  add_subdirectory(tests)
endif()
add_subdirectory(bench)
