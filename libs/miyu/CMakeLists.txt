set(miyu_spv "${CMAKE_CURRENT_BINARY_DIR}/spv")
# The shaders include draw_mode.glsl, generated from the reflected miyu::overlay_mode.
set(miyu_glsl "${CMAKE_CURRENT_BINARY_DIR}/glsl")
stack_modules(miyu_modes MODULES src/modes.cppm)
stack_tool(miyu_shader_defs src/shader_defs.cpp miyu_modes)
add_custom_command(OUTPUT "${miyu_glsl}/draw_mode.glsl"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${miyu_glsl}"
  COMMAND miyu_shader_defs "${miyu_glsl}/draw_mode.glsl"
  DEPENDS miyu_shader_defs VERBATIM)
foreach(name IN ITEMS overlay.vert overlay.frag widgets.vert widgets.frag)
  add_custom_command(OUTPUT "${miyu_spv}/${name}.spv"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${miyu_spv}"
    COMMAND "${ARIA_GLSLANG}" --quiet -V --target-env vulkan1.4 "-I${miyu_glsl}" -o "${miyu_spv}/${name}.spv" "${CMAKE_CURRENT_SOURCE_DIR}/src/${name}"
    DEPENDS "src/${name}" "${miyu_glsl}/draw_mode.glsl" VERBATIM)
  list(APPEND miyu_shaders "${miyu_spv}/${name}.spv")
endforeach()
add_custom_target(miyu_shaders DEPENDS ${miyu_shaders})

set(MIYU_MODULES src/miyu.cppm src/overlay.cppm src/glass.cppm src/draw.cppm src/pointer.cppm)
add_library(miyu STATIC EXCLUDE_FROM_ALL)
add_library(miyu::miyu ALIAS miyu)
private_gcc_enable_modules(miyu PROFILE stack_profile)
target_sources(miyu PUBLIC FILE_SET CXX_MODULES BASE_DIRS src FILES ${MIYU_MODULES})
target_link_libraries(miyu PUBLIC miyu_modes private_gcc::std29 hoshino::hoshino aria::aria nangong::nangong)
add_dependencies(miyu miyu_shaders)
target_compile_options(miyu PRIVATE "--embed-dir=${miyu_spv}")
stack_publish_effects(miyu)

madi_add_test_runner(miyu_tests PREFIX "miyu." LABEL miyu MODULES tests/miyu.cppm)
target_link_libraries(miyu_tests PRIVATE miyu)
