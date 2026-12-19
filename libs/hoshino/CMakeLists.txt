set(HOSHINO_MODULES src/hoshino.cppm src/reflection.cppm src/settings.cppm src/result.cppm src/win32.cppm src/platform.cppm src/containers.cppm src/binary.cppm src/delta.cppm src/format.cppm src/tools.cppm src/text.cppm src/memory.cppm src/jobs.cppm src/radix.cppm src/dense.cppm src/hash.cppm src/crc.cppm src/rng.cppm src/clock.cppm src/effects.cppm src/trace.cppm)

find_package(xxHash CONFIG REQUIRED)
add_library(hoshino STATIC)
add_library(hoshino::hoshino ALIAS hoshino)
private_gcc_enable_modules(hoshino PROFILE stack_profile)
target_sources(hoshino PUBLIC FILE_SET CXX_MODULES BASE_DIRS src FILES ${HOSHINO_MODULES})
target_link_libraries(hoshino PUBLIC private_gcc::std29 unordered_dense::unordered_dense PRIVATE xxHash::xxhash mincore advapi32 synchronization user32 dwmapi ole32)

target_compile_definitions(hoshino PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
stack_publish_effects(hoshino)

# hoshino.zip: the ZIP32 reader and the one Zstandard binding, opt-in so the core stays std, ankerl
# and xxHash only.
find_package(zstd CONFIG REQUIRED)
add_library(hoshino_zip STATIC EXCLUDE_FROM_ALL)
add_library(hoshino::zip ALIAS hoshino_zip)
private_gcc_enable_modules(hoshino_zip PROFILE stack_profile)
target_sources(hoshino_zip PUBLIC FILE_SET CXX_MODULES BASE_DIRS zip FILES zip/zip.cppm)
target_link_libraries(hoshino_zip PRIVATE zstd::libzstd_static PUBLIC private_gcc::std29 hoshino)
option(HOSHINO_TESTS "Build hoshino's tests" ON)
if(HOSHINO_TESTS)
  madi_add_test_runner(hoshino_tests PREFIX "hoshino." LABEL hoshino MODULES tests/shared.cppm tests/binary.cppm tests/win32.cppm tests/dense.cppm tests/hash.cppm tests/rng.cppm tests/clock.cppm tests/effects.cppm tests/trace.cppm tests/zip.cppm)
  target_link_libraries(hoshino_tests PRIVATE hoshino hoshino_zip bcrypt ws2_32)
endif()

stack_add_rejections(hoshino LINK hoshino CASES tests/reject/hot_allocates.cpp tests/reject/pure_static_write.cpp
  tests/reject/durable_base.cpp tests/reject/durable_bit_field.cpp tests/reject/durable_nested_base.cpp
  tests/reject/durable_id_collision.cpp)
