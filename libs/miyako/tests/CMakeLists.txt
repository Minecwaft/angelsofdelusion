set(MIYAKO_TEST_MODULES
  fsm_dsl.cppm
  bt_flattening.cppm
  utility_simd.cppm
  trace_spatial.cppm
  runtime_grid.cppm
  planning.cppm
  policies.cppm
  content.cppm
  rollback.cppm
)
if(TARGET reisa::sunna)
  list(APPEND MIYAKO_TEST_MODULES replicated.cppm)
endif()
if(MIYAKO_NAVMESH)
  list(APPEND MIYAKO_TEST_MODULES navmesh.cppm)
endif()
madi_add_test_runner(miyako_tests PREFIX "miyako." LABEL miyako MODULES ${MIYAKO_TEST_MODULES})
target_link_libraries(miyako_tests PRIVATE miyako::ecs miyako_flow_reference madi::alloc)
if(MIYAKO_NAVMESH)
  target_link_libraries(miyako_tests PRIVATE ibuki_nav)
endif()

if(TARGET reisa::sunna)
  target_link_libraries(miyako_tests PRIVATE reisa::sunna)
  target_compile_definitions(miyako_tests PRIVATE MIYAKO_NETWORK_FIXTURE)
endif()

stack_add_rejections(miyako LINK miyako::ecs CASES
  reject/guarded_only.cpp reject/model_aos.cpp reject/missing_resource.cpp reject/mutable_resource.cpp reject/group_resource.cpp
  reject/fsm_target.cpp reject/match_exhaustive.cpp reject/bt_duplicate.cpp
  reject/shadowed.cpp reject/parallel_all.cpp reject/parallel_one.cpp reject/missing_memory.cpp reject/incompatible_memory.cpp
  reject/inverter_composite.cpp reject/untagged_group.cpp)

foreach(goap_case IN ITEMS
    "world|reachable-world budget exceeded"
    "edge|edge budget exceeded"
    "policy|world/goal budget exceeded"
    "start|incomplete starting world"
    "fact|unknown fact"
    "enum|invalid enum fact value"
    "conflict|duplicate or contradictory assignment"
    "cost|cost must be positive"
    "binding|duplicate action binding"
    "width|schema exceeds 64 bits")
  string(REPLACE "|" ";" goap_parts "${goap_case}")
  list(GET goap_parts 0 goap_name)
  list(GET goap_parts 1 goap_text)
  string(TOUPPER "${goap_name}" goap_define)
  stack_add_rejection(miyako goap_${goap_name} SOURCE reject/goap.cpp LINK miyako::ecs
    DEFINES BAD_${goap_define} EXPECT "${goap_text}")
endforeach()
