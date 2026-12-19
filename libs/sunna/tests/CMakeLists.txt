set(SUNNA_TEST_MODULES
  api.cppm
  crc.cppm
  wire.cppm
  bus.cppm
  reliability.cppm
  peer.cppm
  crypto.cppm
  host.cppm
  rio.cppm
  nat.cppm
  rpc.cppm
  delta.cppm
  session.cppm
  models.cppm
  streams.cppm
  modes.cppm
  trace.cppm
  doro.cppm
)

madi_add_test_runner(sunna_tests PREFIX "sunna." LABEL sunna MODULES ${SUNNA_TEST_MODULES})
target_link_libraries(sunna_tests PRIVATE sunna::sunna sunna_fixture madi::alloc doro::doro)

# Programs that must not compile; each names its expected diagnostic on line 1.
stack_add_rejections(sunna LINK sunna::sunna CASES
  reject/stream.cpp reject/wire_padding.cpp reject/wire_pointer.cpp reject/wire_bool.cpp reject/wire_unannotated.cpp
  reject/rpc_pointer.cpp reject/rpc_collision.cpp reject/rpc_delivery.cpp reject/rpc_throwing.cpp reject/session_impure.cpp reject/restore_impure.cpp
  reject/replay_impure.cpp reject/trace_alloc.cpp)
