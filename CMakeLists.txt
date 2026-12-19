cmake_minimum_required(VERSION 4.4)
include(cmake/features.cmake)
project(angelsofdelusion LANGUAGES C CXX RC)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "angelsofdelusion requires 64-bit Windows")
endif()
if(NOT CMAKE_GENERATOR STREQUAL "Ninja" OR NOT CMAKE_BUILD_TYPE STREQUAL "Release")
  message(FATAL_ERROR "Configure with cmake --preset release")
endif()

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION OFF)
set(CMAKE_C_FLAGS_RELEASE "-O3 -DNDEBUG")
set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG")
set(stack_lto_cache "${CMAKE_BINARY_DIR}/lto-cache")
file(MAKE_DIRECTORY "${stack_lto_cache}")
# Keep the common ISA separate from CPU tuning. PREFETCHW enables write-prefetch instructions.
set(stack_isa
  -march=x86-64-v4 -mtune=znver5 -maes -mpclmul -mvaes -mvpclmulqdq -mgfni -madx
  -mavx512vbmi -mavx512vbmi2 -mavx512ifma -mavx512vnni -mavx512bitalg -mavx512vpopcntdq -mavx512bf16
  -mprfchw -mrdrnd -mrdseed -mclflushopt -mclwb -mxsavec -mxsaveopt -mxsaves -mfsgsbase -mrdpid -mpku
  -mwbnoinvd)
# Give the SDK provider and its consumers the same include-translation policy.
add_compile_options(${stack_isa} -flto=auto
  "$<$<COMPILE_LANGUAGE:CXX>:-fno-module-include-translate>")
# Static runtimes avoid picking up incompatible DLLs from PATH.
add_link_options(-O3 ${stack_isa} -flto=auto
  "-flto-incremental=${stack_lto_cache}" -flto-incremental-cache-size=512
  -static)

get_filename_component(stack_gcc_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
get_filename_component(stack_gcc_prefix "${stack_gcc_bin}" DIRECTORY)
include("${stack_gcc_prefix}/share/gcc-private/modules/PrivateGCCModules.cmake")
option(STACK_EFFECTS_OPTIMIZER_CONTRACTS "Honor audited purity and disjoint-region promises" OFF)
option(STACK_GUARDED_COPY "Specialize guarded copies at compile time and LTO" ON)
option(STACK_ENFORCE_CONTRACTS "Enforce audit contracts in addition to public contracts" OFF)
option(STACK_OUTLINE_CONTRACTS "Outline enabled contract checks" OFF)
set(stack_fork_options
  -fipa-indirect-load-specialization -fipa-table-dispatch -ftree-literal-dispatch
  -freflection-lazy-field-queries -fmodules-strip-locations)
if(STACK_EFFECTS_OPTIMIZER_CONTRACTS)
  list(APPEND stack_fork_options -feffects-optimizer-contracts)
else()
  list(APPEND stack_fork_options -fno-effects-optimizer-contracts)
endif()
if(STACK_GUARDED_COPY)
  list(APPEND stack_fork_options -fipa-guarded-copy-specialization)
else()
  list(APPEND stack_fork_options -fno-ipa-guarded-copy-specialization)
endif()
if(STACK_ENFORCE_CONTRACTS)
  list(APPEND stack_fork_options -fcontract-evaluation-semantic=enforce)
  if(STACK_OUTLINE_CONTRACTS)
    list(APPEND stack_fork_options -fcontract-checks-outlined)
  endif()
else()
  list(APPEND stack_fork_options -fcontract-evaluation-semantic=enforce -fcontract-group=audit=ignore)
endif()
private_gcc_modules_profile(stack_profile STANDARD 29 REFLECTION CONTRACTS OPTIONS ${stack_fork_options})
private_gcc_require(REVISION 133 PROFILE stack_profile FEATURES effects reflection module-reflection)
target_link_options(stack_profile INTERFACE "$<$<LINK_LANGUAGE:CXX>:${stack_fork_options}>")
# Keep a single CMI profile for the SDK and every importer.
add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:-feffects-section;-Weffects-widened;-Weffects-redundant-trusted;-Wmodule-opaque-effect;-Wcontract-always-violated=2;-Wcontract-side-effects=2>")
option(STACK_COMPILE_COST "Report the cost of heavy module evaluations" OFF)

private_gcc_add_std_modules(private_gcc_std29 PROFILE stack_profile WIN32_EFFECTS
  HEADERS "${stack_gcc_prefix}/include/c++/${CMAKE_CXX_COMPILER_VERSION}")
set_target_properties(private_gcc_std29 PROPERTIES EXCLUDE_FROM_ALL TRUE)
target_link_libraries(private_gcc_std29 PUBLIC stdc++exp)
add_library(private_gcc::std29 ALIAS private_gcc_std29)

find_package(unordered_dense CONFIG REQUIRED)
if(NOT EXISTS "${POWERSHELL7_EXECUTABLE}")
  unset(POWERSHELL7_EXECUTABLE CACHE)
endif()
find_program(POWERSHELL7_EXECUTABLE NAMES pwsh REQUIRED)
enable_testing()
include(cmake/targets.cmake)
include(cmake/packaging.cmake)
include(cmake/runner-discovery.cmake)
include(cmake/compile-rejection.cmake)
include(libs/madi/cmake/madi-functions.cmake)
include(libs/madi/cmake/bench-functions.cmake)


# UCRT creates narrow argv using the process code page. Make that conversion
# lossless before the generated runners parse UTF-8, including supervised children.
add_library(stack_runner_manifest OBJECT EXCLUDE_FROM_ALL cmake/runner.rc)
target_include_directories(stack_runner_manifest PRIVATE cmake)
set_source_files_properties(cmake/runner.rc PROPERTIES OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/runner.manifest")

add_subdirectory(libs/hoshino EXCLUDE_FROM_ALL)
add_subdirectory(libs/doro EXCLUDE_FROM_ALL)
add_subdirectory(libs/madi EXCLUDE_FROM_ALL)
add_subdirectory(libs/ibuki EXCLUDE_FROM_ALL)
add_subdirectory(libs/sunna EXCLUDE_FROM_ALL)
add_subdirectory(libs/reisa EXCLUDE_FROM_ALL)
foreach(engine_lib IN ITEMS nangong aria rio norma miyu)
  add_subdirectory(libs/${engine_lib} EXCLUDE_FROM_ALL)
endforeach()
target_link_options(norma_tool PRIVATE -municode)
if(ARIA)
  add_subdirectory(libs/shell EXCLUDE_FROM_ALL)
endif()
add_subdirectory(libs/miyako EXCLUDE_FROM_ALL)
if(ARIA)
  add_subdirectory(tools/koyuki EXCLUDE_FROM_ALL)
endif()
add_subdirectory(games/mojo EXCLUDE_FROM_ALL)
target_link_options(mojo_disc PRIVATE -municode)
target_link_options(mojo_audio_demo PRIVATE -municode)

if(STACK_COMPILE_COST)
  set_property(SOURCE libs/miyako/src/bt.cppm libs/reisa/src/world.cppm libs/sunna/src/replication.cppm games/mojo/src/render/world_pass.cppm
    DIRECTORY libs/miyako libs/reisa libs/sunna games/mojo APPEND PROPERTY COMPILE_OPTIONS -fcompile-cost-report=10)
endif()
stack_use_effects("${CMAKE_CURRENT_SOURCE_DIR}")
stack_package_catalog()
