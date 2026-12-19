set(IBUKI_MODULES
  src/ibuki.cppm
  src/core.cppm
  src/math.cppm
  src/affine.cppm
  src/affine16.cppm
  src/collision.cppm
  src/spatial.cppm
  src/pathing.cppm
  src/runtime_grid.cppm
  src/flow_field.cppm
)
add_library(ibuki STATIC EXCLUDE_FROM_ALL)
add_library(ibuki::ibuki ALIAS ibuki)
private_gcc_enable_modules(ibuki PROFILE stack_profile)
target_sources(ibuki PUBLIC FILE_SET CXX_MODULES BASE_DIRS src FILES ${IBUKI_MODULES})
target_link_libraries(ibuki PUBLIC private_gcc::std29 hoshino::hoshino)
stack_publish_effects(ibuki)

if(MIYAKO_NAVMESH)
  find_package(recastnavigation CONFIG REQUIRED)
  stack_modules(ibuki_nav MODULES src/navmesh.cppm src/navigation_world.cppm LINK ibuki)
  target_link_libraries(ibuki_nav PRIVATE RecastNavigation::Detour)
endif()

madi_add_test_runner(ibuki_tests PREFIX "ibuki." LABEL ibuki MODULES tests/math.cppm)
target_link_libraries(ibuki_tests PRIVATE ibuki)
