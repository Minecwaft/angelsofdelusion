aria_backend(aria_test_backend policy.cppm)

# ctest --preset aria runs the CPU suites; cases tagged gpu render on the real device and run only
# with ctest --preset aria-gpu.
madi_add_test_runner(aria_tests PREFIX "aria." LABEL aria MODULES extraction.cppm affine.cppm contract.cppm gpu.cppm)
target_link_libraries(aria_tests PRIVATE aria_test_backend ibuki::ibuki reisa::reisa nangong::nangong madi::alloc)
add_dependencies(aria_tests aria_test_shaders)
target_compile_options(aria_tests PRIVATE "--embed-dir=${aria_shader_dir}")
