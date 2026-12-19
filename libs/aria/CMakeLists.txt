if(NOT ARIA)
  return()
endif()
set(ARIA_MODULES src/aria.cppm src/types.cppm src/device.cppm src/surface.cppm)
set(ARIA_PRIVATE_MODULES src/vk_common.cppm)
set(ARIA_SOURCES src/vk_impl.cpp src/vk_device.cpp src/vk_resources.cpp src/vk_record.cpp src/vk_swapchain.cpp)
find_package(volk CONFIG REQUIRED)
find_package(VulkanHeaders CONFIG REQUIRED)
find_package(VulkanMemoryAllocator CONFIG REQUIRED)
# Keep the fault policy local to the GPU test runner. Both builds use the same
# checked Vulkan calls, ownership transitions and recovery paths.
function(aria_backend target policy)
  set(root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
  foreach(files ARIA_MODULES ARIA_PRIVATE_MODULES ARIA_SOURCES)
    list(TRANSFORM ${files} PREPEND "${root}/")
  endforeach()
  add_library(${target} STATIC EXCLUDE_FROM_ALL)
  private_gcc_enable_modules(${target} PROFILE stack_profile)
  target_sources(${target} PUBLIC FILE_SET CXX_MODULES BASE_DIRS "${root}" FILES ${ARIA_MODULES}
                  PRIVATE FILE_SET ${target}_private TYPE CXX_MODULES BASE_DIRS "${root}"
                  FILES ${ARIA_PRIVATE_MODULES} ${policy})
  target_sources(${target} PRIVATE ${ARIA_SOURCES})
  target_link_libraries(${target} PUBLIC private_gcc::std29 hoshino::hoshino)
  target_link_libraries(${target} PRIVATE volk::volk_headers Vulkan::Headers GPUOpen::VulkanMemoryAllocator)
  stack_publish_effects(${target})
endfunction()
aria_backend(aria src/policy.cppm)
add_library(aria::aria ALIAS aria)

find_program(ARIA_GLSLANG glslangValidator REQUIRED
  HINTS "${VCPKG_INSTALLED_DIR}/${VCPKG_HOST_TRIPLET}/tools/glslang" NO_DEFAULT_PATH)
set(aria_shader_dir "${CMAKE_CURRENT_BINARY_DIR}/shaders")
set(aria_shaders)
foreach(shader IN ITEMS tests/shaders/rect.vert tests/shaders/rect.frag tests/shaders/quad.vert
                        tests/shaders/quad.frag tests/shaders/depth.vert demo/shaders/cube.vert demo/shaders/cube.frag)
  get_filename_component(name "${shader}" NAME)
  set(spv "${aria_shader_dir}/${name}.spv")
  add_custom_command(OUTPUT "${spv}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${aria_shader_dir}"
    COMMAND "${ARIA_GLSLANG}" --quiet -V --target-env vulkan1.4 -o "${spv}" "${CMAKE_CURRENT_SOURCE_DIR}/${shader}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${shader}" VERBATIM)
  list(APPEND aria_shaders "${spv}")
endforeach()
add_custom_target(aria_test_shaders DEPENDS ${aria_shaders})

add_subdirectory(tests)

# GPU benchmarks: recording cost and copies into mappable device memory. They open the real device,
# so their smoke checks (bench.aria.*) run only when selected.
stack_tool(aria_bench bench/runner.cpp aria madi::bench madi::alloc)
stack_modules(aria_extraction MODULES tests/extraction.cppm LINK aria ibuki::ibuki reisa::reisa)
target_link_libraries(aria_bench PRIVATE aria_extraction)
add_dependencies(aria_bench aria_test_shaders)
target_compile_options(aria_bench PRIVATE "--embed-dir=${aria_shader_dir}")
madi_discover_benchmarks(aria_bench PREFIX "bench.aria." LABEL aria)

# The live window demo for manual presentation acceptance (README). It opens a window, so nothing
# runs it automatically.
stack_tool(aria_surface_demo demo/surface.cpp aria nangong::nangong)
add_dependencies(aria_surface_demo aria_test_shaders)
target_compile_options(aria_surface_demo PRIVATE "--embed-dir=${aria_shader_dir}")


stack_add_rejection(aria private_probe SOURCE tests/reject/private_probe.cpp LINK aria)
