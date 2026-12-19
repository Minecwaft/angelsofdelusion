set(REISA_TEST_MODULES
  core.cppm
  memory.cppm
  entities.cppm
  world.cppm
  checkpoint.cppm
  storage.cppm
  query.cppm
  change.cppm
  command.cppm
  relation.cppm
  schedule.cppm
  snapshot.cppm
  dynamic.cppm
  tooling.cppm
  model.cppm
  doro.cppm
)

if(REISA_SUNNA)
  list(APPEND REISA_TEST_MODULES sunna.cppm reconciliation.cppm)
endif()
madi_add_test_runner(reisa_tests PREFIX "reisa." LABEL reisa MODULES ${REISA_TEST_MODULES})
target_link_libraries(reisa_tests PRIVATE reisa::persistence madi::bench madi::alloc doro::doro)
if(REISA_SUNNA)
  target_link_libraries(reisa_tests PRIVATE reisa::sunna)
endif()

# Programs that must not compile; each names its expected diagnostic on line 1.
stack_add_rejections(reisa LINK reisa::reisa CASES
  reject/nested_pointer.cpp reject/nested_padding.cpp reject/optional_tag.cpp reject/shared_commands.cpp
  reject/padded_component.cpp reject/pointer_member.cpp reject/system_write_without_term.cpp
  reject/system_allocates.cpp reject/bad_backend.cpp)
if(REISA_SUNNA)
  stack_add_rejections(reisa LINK reisa::reisa reisa::sunna CASES
    reject/replicated_storage.cpp reject/replica_capacity.cpp reject/replica_impure.cpp
    reject/replica_empty.cpp reject/replica_duplicate.cpp reject/replica_foreign.cpp reject/replica_unclassified.cpp reject/replica_reconstruct.cpp)
endif()
