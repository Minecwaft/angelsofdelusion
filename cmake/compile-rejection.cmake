include_guard(GLOBAL)

# EXPECT overrides the first-line diagnostic for variants of the same test.
set(STACK_REJECTION_SCRIPT "${CMAKE_CURRENT_LIST_DIR}/compile-rejection-check.cmake")

function(stack_add_rejection project case)
  cmake_parse_arguments(P "" "SOURCE;EXPECT" "LINK;DEFINES" ${ARGN})
  get_filename_component(source "${P_SOURCE}" ABSOLUTE)
  set(expected "${P_EXPECT}")
  if(expected STREQUAL "")
    # Regenerate the diagnostic when a case changes its first line.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
    file(STRINGS "${source}" first LIMIT_COUNT 1)
    if(NOT first MATCHES "^// expect-error: (.+)$")
      message(FATAL_ERROR "${source}: line 1 must be `// expect-error: <text>`")
    endif()
    set(expected "${CMAKE_MATCH_1}")
  endif()
  set(target ${project}_invalid_${case})
  add_executable(${target} EXCLUDE_FROM_ALL "${source}")
  private_gcc_enable_modules(${target} PROFILE stack_profile)
  target_link_libraries(${target} PRIVATE ${P_LINK})
  if(P_DEFINES)
    target_compile_definitions(${target} PRIVATE ${P_DEFINES})
  endif()
  # The text goes through a file so brackets, quotes and semicolons reach the check unchanged.
  set(expect_file "${CMAKE_CURRENT_BINARY_DIR}/reject/${case}.expect")
  file(WRITE "${expect_file}" "${expected}")
  add_test(NAME reject.${project}.${case} COMMAND "${CMAKE_COMMAND}" "-DBUILD=${CMAKE_BINARY_DIR}"
    "-DTARGET=${target}" "-DEXPECT_FILE=${expect_file}" -P "${STACK_REJECTION_SCRIPT}")
  # Each check drives the shared Ninja tree, so two must not run at once.
  set_tests_properties(reject.${project}.${case} PROPERTIES RUN_SERIAL TRUE LABELS "${project};reject")
endfunction()

function(stack_add_rejections project)
  cmake_parse_arguments(P "" "" "LINK;CASES" ${ARGN})
  foreach(source IN LISTS P_CASES)
    get_filename_component(case "${source}" NAME_WE)
    stack_add_rejection(${project} ${case} SOURCE "${source}" LINK ${P_LINK})
  endforeach()
endfunction()
