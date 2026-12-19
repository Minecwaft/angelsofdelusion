set(MOJO_MODULES src/core/campaign.cppm src/core/input.cppm src/persistence/save.cppm)

add_library(mojo_core STATIC)
private_gcc_enable_modules(mojo_core PROFILE stack_profile)
target_sources(mojo_core PUBLIC FILE_SET CXX_MODULES FILES ${MOJO_MODULES})
target_link_libraries(mojo_core PUBLIC nangong::nangong sunna::sunna doro::doro)

stack_modules(mojo_sim MODULES src/sim/world.cppm src/sim/physics.cppm src/sim/golf.cppm src/sim/step.cppm src/sim/coop.cppm src/sim/online.cppm src/persistence/checkpoint.cppm LINK mojo_core mojo_assets)

set(MOJO_RENDEZVOUS_HOST "" CACHE STRING "Optional IPv4 rendezvous host")
set(MOJO_RENDEZVOUS_PORT "0" CACHE STRING "IPv4 rendezvous UDP port")
file(GLOB mojo_endpoint CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/.local/mojo-rendezvous.cmake")
if(mojo_endpoint)
  include("${mojo_endpoint}")
endif()
if(NOT (MOJO_RENDEZVOUS_HOST STREQUAL "" AND MOJO_RENDEZVOUS_PORT STREQUAL "0"))
  string(LENGTH "${MOJO_RENDEZVOUS_HOST}" host_length)
  if(NOT MOJO_RENDEZVOUS_HOST MATCHES "^[A-Za-z0-9.-]+$" OR host_length GREATER 255 OR
     NOT MOJO_RENDEZVOUS_PORT MATCHES "^[1-9][0-9]*$" OR MOJO_RENDEZVOUS_PORT GREATER 65535)
    message(FATAL_ERROR "Set both MOJO_RENDEZVOUS_HOST and MOJO_RENDEZVOUS_PORT (1-65535)")
  endif()
endif()
# Module importers must see the same endpoint definitions as mojo.online.
target_compile_definitions(mojo_sim PUBLIC
  "MOJO_RENDEZVOUS_HOST=L\"${MOJO_RENDEZVOUS_HOST}\"" "MOJO_RENDEZVOUS_PORT=${MOJO_RENDEZVOUS_PORT}")

add_library(mojo_readiness STATIC)
private_gcc_enable_modules(mojo_readiness PROFILE stack_profile)
target_sources(mojo_readiness PUBLIC FILE_SET CXX_MODULES FILES tests/readiness.cppm)
target_link_libraries(mojo_readiness PUBLIC mojo_core miyako::ecs)
if(TARGET reisa::sunna)
  target_link_libraries(mojo_readiness PUBLIC reisa::sunna)
endif()

stack_modules(mojo_traffic MODULES bench/traffic.cppm LINK mojo_sim sunna_meter madi::bench)
add_executable(mojo_tests tests/runner.cpp)
private_gcc_enable_modules(mojo_tests PROFILE stack_profile)
target_sources(mojo_tests PRIVATE FILE_SET CXX_MODULES FILES tests/stage.cppm tests/input.cppm tests/integration.cppm tests/saves.cppm tests/disc.cppm tests/assets.cppm)
target_link_libraries(mojo_tests PRIVATE mojo_readiness madi::madi madi::alloc mojo_traffic)
madi_discover_tests(mojo_tests PREFIX "mojo." LABEL mojo)

add_executable(mojo_bench bench/runner.cpp)
target_sources(mojo_bench PRIVATE FILE_SET CXX_MODULES FILES bench/routes.cppm bench/projection.cppm bench/replay.cppm bench/layout.cppm)
private_gcc_enable_modules(mojo_bench PROFILE stack_profile)
target_link_libraries(mojo_bench PRIVATE mojo_sim mojo_assets madi::bench madi::alloc mojo_traffic)
madi_discover_benchmarks(mojo_bench PREFIX "bench.mojo." LABEL mojo)

add_executable(mojo_tick_bench bench/ticks.cpp)
private_gcc_enable_modules(mojo_tick_bench PROFILE stack_profile)
# The retired AES lane state hash, kept as the tick bench's hashing control.
target_sources(mojo_tick_bench PRIVATE FILE_SET CXX_MODULES FILES bench/legacy_hash.cppm)
target_link_libraries(mojo_tick_bench PRIVATE hoshino::hoshino mojo_readiness madi::alloc)

stack_modules(mojo_assets MODULES src/engine/assets/rez.cppm src/engine/assets/formats.cppm
              src/engine/assets/assets.cppm src/engine/assets/stage.cppm src/render/effects.cppm LINK norma::norma sunna::sunna ibuki::ibuki)
stack_modules(mojo_sound MODULES src/engine/assets/sound.cppm LINK mojo_assets)
stack_modules(mojo_audio MODULES src/engine/audio.cppm LINK mojo_sound rio::rio)
stack_modules(mojo_video MODULES src/render/video.cppm LINK mojo_assets norma::mpeg2)
stack_modules(mojo_jukebox MODULES tools/demo.cppm LINK mojo_audio rio_windows)
stack_tool(mojo_audio_demo tools/demo.cpp mojo_jukebox)

# The disc CLI can simulate and decode media without a window, GPU or audio device.
find_package(PNG REQUIRED)
stack_modules(mojo_inventory MODULES tools/snapshot.cppm tools/audio.cppm tools/catalog.cppm tools/png.cppm
              tools/export.cppm tools/reference.cppm tools/arguments.cppm tools/preview_scenes.cppm
              LINK mojo_core mojo_sound norma::report hoshino::zip PNG::PNG)
stack_tool(mojo_disc tools/disc.cpp mojo_inventory mojo_audio mojo_video mojo_sim)
target_sources(mojo_disc PRIVATE FILE_SET CXX_MODULES FILES tools/audit.cppm tools/diagnostics.cppm tools/connection.cppm)
target_link_libraries(mojo_tests PRIVATE mojo_inventory mojo_sim mojo_audio)
target_sources(mojo_tests PRIVATE FILE_SET CXX_MODULES FILES tests/audio.cppm)
target_link_libraries(mojo_bench PRIVATE mojo_sound norma_fixtures)

if(ARIA)
  add_executable(mojo_main src/main.cpp)
  private_gcc_enable_modules(mojo_main PROFILE stack_profile)
  target_link_options(mojo_main PRIVATE -municode -mwindows)

  set(mojo_icon_dir "${CMAKE_CURRENT_BINARY_DIR}/icon")
  set(mojo_icon_png "${mojo_icon_dir}/mojo-marble.png")
  set(mojo_icon_ico "${mojo_icon_dir}/mojo.ico")
  set(mojo_icon_script "${CMAKE_CURRENT_SOURCE_DIR}/tools/build-icon.ps1")
  # The icon script uses APIs available in Windows PowerShell 5.1. Prefer its
  # installed executable over the WindowsApps pwsh alias in sandboxed builds.
  find_program(MOJO_ICON_POWERSHELL_EXECUTABLE NAMES powershell.exe
    HINTS "$ENV{WINDIR}/System32/WindowsPowerShell/v1.0")
  if(MOJO_ICON_POWERSHELL_EXECUTABLE)
    set(mojo_icon_powershell_args -NoProfile -ExecutionPolicy Bypass -File)
  else()
    set(MOJO_ICON_POWERSHELL_EXECUTABLE "${POWERSHELL7_EXECUTABLE}")
    set(mojo_icon_powershell_args -NoProfile -File)
  endif()
  set(mojo_disc_cue "${CMAKE_CURRENT_SOURCE_DIR}/rom/Mojo! (USA).cue")
  set(mojo_disc_bin "${CMAKE_CURRENT_SOURCE_DIR}/rom/Mojo! (USA).bin")
  set(mojo_icon_inputs "${mojo_icon_script}")
  foreach(input IN ITEMS "${mojo_disc_cue}" "${mojo_disc_bin}")
    if(EXISTS "${input}")
      list(APPEND mojo_icon_inputs "${input}")
    endif()
  endforeach()
  add_custom_command(OUTPUT "${mojo_icon_ico}"
    BYPRODUCTS "${mojo_icon_png}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${mojo_icon_dir}"
    COMMAND "${MOJO_ICON_POWERSHELL_EXECUTABLE}" ${mojo_icon_powershell_args} "${mojo_icon_script}"
      -Disc "${mojo_disc_cue}" -DiscBin "${mojo_disc_bin}" -MojoDisc "$<TARGET_FILE:mojo_disc>"
      -OutputPng "${mojo_icon_png}" -OutputIcon "${mojo_icon_ico}"
    DEPENDS mojo_disc ${mojo_icon_inputs}
    COMMENT "Extracting and embedding Mojo's default marble icon"
    VERBATIM)
  file(TO_CMAKE_PATH "${mojo_icon_ico}" mojo_icon_resource_path)
  set(mojo_icon_rc "${CMAKE_CURRENT_BINARY_DIR}/mojo_icon.rc")
  file(GENERATE OUTPUT "${mojo_icon_rc}" CONTENT "IDI_MOJO ICON \"${mojo_icon_resource_path}\"\n")
  set_source_files_properties("${mojo_icon_rc}" PROPERTIES GENERATED TRUE OBJECT_DEPENDS "${mojo_icon_ico}")
  target_sources(mojo_main PRIVATE "${mojo_icon_rc}")

  set(mojo_spv "${CMAKE_CURRENT_BINARY_DIR}/spv")
  # The shaders include draw_mode.glsl, generated from the reflected mojo::render::draw_mode.
  set(mojo_glsl "${CMAKE_CURRENT_BINARY_DIR}/glsl")
  stack_modules(mojo_draw_mode MODULES src/render/draw_mode.cppm)
  stack_tool(mojo_shader_defs tools/shader_defs.cpp mojo_draw_mode miyu_modes)
  add_custom_command(OUTPUT "${mojo_glsl}/draw_mode.glsl"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${mojo_glsl}"
    COMMAND mojo_shader_defs "${mojo_glsl}/draw_mode.glsl"
    DEPENDS mojo_shader_defs VERBATIM)
  foreach(name IN ITEMS stage.vert stage.frag)
    add_custom_command(OUTPUT "${mojo_spv}/${name}.spv"
      COMMAND "${CMAKE_COMMAND}" -E make_directory "${mojo_spv}"
      COMMAND "${ARIA_GLSLANG}" --quiet -V --target-env vulkan1.4 "-I${mojo_glsl}" -o "${mojo_spv}/${name}.spv" "${CMAKE_CURRENT_SOURCE_DIR}/src/render/${name}"
      DEPENDS "src/render/${name}" "${mojo_glsl}/draw_mode.glsl" VERBATIM)
  endforeach()
  # Atlas bounds and UI vertices are only needed by the depth-free overlay.
  foreach(stage IN ITEMS vert frag)
    add_custom_command(OUTPUT "${mojo_spv}/hud.${stage}.spv"
      COMMAND "${CMAKE_COMMAND}" -E make_directory "${mojo_spv}"
      COMMAND "${ARIA_GLSLANG}" --quiet -V --target-env vulkan1.4 -DSTAGE_UI -DSTAGE_NO_MASK "-I${mojo_glsl}"
              -o "${mojo_spv}/hud.${stage}.spv" "${CMAKE_CURRENT_SOURCE_DIR}/src/render/stage.${stage}"
      DEPENDS "src/render/stage.${stage}" "${mojo_glsl}/draw_mode.glsl" VERBATIM)
  endforeach()
  # The scene fragment shader without gl_SampleMask writes, for early depth testing.
  foreach(variant IN ITEMS nomask opaque)
    string(TOUPPER "${variant}" define)
    add_custom_command(OUTPUT "${mojo_spv}/stage_${variant}.frag.spv"
      COMMAND "${CMAKE_COMMAND}" -E make_directory "${mojo_spv}"
      COMMAND "${ARIA_GLSLANG}" --quiet -V --target-env vulkan1.4 -DSTAGE_NO_MASK "-DSTAGE_${define}" "-I${mojo_glsl}"
              -S frag -o "${mojo_spv}/stage_${variant}.frag.spv" "${CMAKE_CURRENT_SOURCE_DIR}/src/render/stage.frag"
      DEPENDS "src/render/stage.frag" "${mojo_glsl}/draw_mode.glsl" VERBATIM)
  endforeach()
  add_custom_target(mojo_shaders DEPENDS "${mojo_spv}/stage.vert.spv" "${mojo_spv}/stage.frag.spv"
                    "${mojo_spv}/hud.vert.spv" "${mojo_spv}/hud.frag.spv"
                    "${mojo_spv}/stage_nomask.frag.spv" "${mojo_spv}/stage_opaque.frag.spv")
  stack_modules(mojo_scene MODULES src/engine/scene.cppm LINK mojo_sim aria::aria)
  stack_modules(mojo_pack MODULES src/engine/pack.cppm LINK mojo_scene mojo_audio miyu::miyu)
  stack_modules(mojo_cook MODULES src/engine/cook.cppm LINK mojo_pack mojo_video)
  stack_modules(mojo_render MODULES src/render/debug.cppm src/render/live_audio.cppm src/render/live_input.cppm src/render/live_menu.cppm src/render/live.cppm src/render/lobby.cppm src/render/scene.cppm src/render/draw.cppm src/render/stage.cppm
               PRIVATE_MODULES src/render/world_pass.cppm src/render/hud_game.cppm src/render/hud_golf.cppm
               LINK mojo_pack shell mojo_draw_mode mojo_sim mojo_audio mojo_video rio_windows)
  if(NANGONG_GAMEINPUT)
    target_compile_definitions(mojo_render PUBLIC MOJO_GAMEPADS)
  endif()
  add_dependencies(mojo_render mojo_shaders)
  target_compile_options(mojo_render PRIVATE "--embed-dir=${mojo_spv}")
  target_link_libraries(mojo_bench PRIVATE mojo_render mojo_cook)
  target_sources(mojo_bench PRIVATE FILE_SET CXX_MODULES FILES bench/pack.cppm)
  target_compile_definitions(mojo_bench PRIVATE MOJO_RENDER MOJO_ROOT=L"${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(mojo_tests PRIVATE mojo_render)
  target_sources(mojo_tests PRIVATE FILE_SET CXX_MODULES FILES tests/menus.cppm tests/pack.cppm)
  target_link_libraries(mojo_tests PRIVATE mojo_cook)
  target_compile_definitions(mojo_tests PRIVATE MOJO_RENDER)
  target_link_libraries(mojo_main PRIVATE mojo_render)
  # Offscreen previews and frame timing share the drawing code and run only on request.
  add_executable(mojo_frame_bench bench/frames.cpp)
  private_gcc_enable_modules(mojo_frame_bench PROFILE stack_profile)
  target_sources(mojo_frame_bench PRIVATE FILE_SET CXX_MODULES FILES tools/preview.cppm)
  target_link_libraries(mojo_frame_bench PRIVATE mojo_render mojo_inventory)
  target_link_options(mojo_frame_bench PRIVATE -municode)
  target_compile_definitions(mojo_frame_bench PRIVATE MOJO_ROOT=L"${CMAKE_CURRENT_SOURCE_DIR}")

  # Ship the notice for Rio's approved embedded headphone measurements.
  set(mojo_sadie_license "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/share/sadie-hrtf/copyright")
  add_custom_command(TARGET mojo_main POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
      "${mojo_sadie_license}"
      "$<TARGET_FILE_DIR:mojo_main>/SADIE-II-license.txt" VERBATIM)
  stack_game_package(mojo DISPLAY_NAME "Mojo!" TARGET mojo_main TOOLS koyuki
    FILES "SADIE-II-license.txt" "${mojo_sadie_license}")
endif()
