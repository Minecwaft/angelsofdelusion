set(SUNNA_MODULES
  src/sunna.cppm
  src/api.cppm
  src/wire.cppm
  src/address.cppm
  src/transport.cppm
  src/bus.cppm
  src/reliability.cppm
  src/channel.cppm
  src/peer.cppm
  src/crypto.cppm
  src/host.cppm
  src/rio.cppm
  src/nat.cppm
  src/rpc.cppm
  src/prediction.cppm
  src/replication.cppm
  src/server_session.cppm
  src/client_session.cppm
  src/streams.cppm
  src/modes.cppm
  src/trace.cppm
)
set(SUNNA_PRIVATE_MODULES
  src/win32.cppm
)
set(SUNNA_SOURCES
  src/runtime.cpp
)

add_library(sunna STATIC)
add_library(sunna::sunna ALIAS sunna)
private_gcc_enable_modules(sunna PROFILE stack_profile)
target_sources(sunna PUBLIC FILE_SET CXX_MODULES BASE_DIRS src FILES ${SUNNA_MODULES})
target_sources(sunna PRIVATE FILE_SET sunna_private TYPE CXX_MODULES BASE_DIRS src FILES ${SUNNA_PRIVATE_MODULES})
target_sources(sunna PRIVATE ${SUNNA_SOURCES})
target_compile_definitions(sunna PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(sunna PUBLIC private_gcc::std29 hoshino::hoshino bcrypt ws2_32 iphlpapi)

option(SUNNA_TESTS "Build the regression suite" ON)
option(SUNNA_BENCH "Build sunna_bench" ON)
stack_modules(sunna_meter MODULES tests/meter.cppm LINK sunna::sunna)
if(SUNNA_TESTS OR SUNNA_BENCH)
  add_library(sunna_fixture STATIC EXCLUDE_FROM_ALL)
  private_gcc_enable_modules(sunna_fixture PROFILE stack_profile)
  target_sources(sunna_fixture PUBLIC FILE_SET CXX_MODULES FILES tests/arena.cppm tests/movement.cppm tests/capture.cppm)
  target_link_libraries(sunna_fixture PUBLIC sunna::sunna madi::alloc sunna_meter)
endif()
if(SUNNA_TESTS)
  add_subdirectory(tests)
endif()
if(SUNNA_BENCH)
  add_subdirectory(bench)
endif()

stack_publish_effects(sunna)
stack_add_rejection(sunna private_crc SOURCE tests/reject/private_crc.cpp LINK sunna)
stack_add_rejection(sunna private_delta SOURCE tests/reject/private_delta.cpp LINK sunna)
