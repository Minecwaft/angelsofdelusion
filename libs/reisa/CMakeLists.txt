set(REISA_MODULES
  src/reisa.cppm
  src/core.cppm
  src/entities.cppm
  src/meta.cppm
  src/storage.cppm
  src/sparse_set.cppm
  src/paged.cppm
  src/tag.cppm
  src/singleton.cppm
  src/table.cppm
  src/change.cppm
  src/events.cppm
  src/relation.cppm
  src/query.cppm
  src/world.cppm
  src/command.cppm
  src/schedule.cppm
  src/snapshot.cppm
  src/dynamic.cppm
  src/trace.cppm
)
set(REISA_PRIVATE_MODULES)

option(REISA_TESTS "Build the regression suite" ON)
option(REISA_BENCH "Build reisa_bench" ON)
option(REISA_SUNNA "Build the reisa.sunna replication bridge" ON)

option(REISA_WIDE_COMPONENTS "Evaluate 512-bit component masks throughout Reisa" OFF)
add_library(reisa STATIC)
if(REISA_WIDE_COMPONENTS)
  # PUBLIC: importers read the mask width from reisa's BMI, but a consumer's own #ifdef on this
  # macro must see the same value.
  target_compile_definitions(reisa PUBLIC REISA_WIDE_COMPONENTS)
endif()
add_library(reisa::reisa ALIAS reisa)
private_gcc_enable_modules(reisa PROFILE stack_profile)
target_sources(reisa PUBLIC FILE_SET CXX_MODULES BASE_DIRS src FILES ${REISA_MODULES})
target_sources(reisa PRIVATE FILE_SET reisa_private TYPE CXX_MODULES BASE_DIRS src FILES ${REISA_PRIVATE_MODULES})
target_compile_definitions(reisa PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(reisa PUBLIC private_gcc::std29 hoshino::hoshino mincore synchronization)

stack_modules(reisa_persistence MODULES src/checkpoint.cppm LINK reisa)
add_library(reisa::persistence ALIAS reisa_persistence)

# reisa::sunna: a world as a sunna::game, the one domain bridge between two libraries.
if(REISA_SUNNA)
  add_library(reisa_sunna STATIC)
  add_library(reisa::sunna ALIAS reisa_sunna)
  private_gcc_enable_modules(reisa_sunna PROFILE stack_profile)
  target_sources(reisa_sunna PUBLIC FILE_SET CXX_MODULES BASE_DIRS src FILES src/sunna_bridge.cppm)
  target_link_libraries(reisa_sunna PUBLIC reisa::reisa sunna::sunna)
endif()

if(REISA_TESTS)
  add_subdirectory(tests)
endif()
if(REISA_BENCH)
  add_subdirectory(bench)
endif()

stack_publish_effects(reisa)
