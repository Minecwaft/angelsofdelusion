add_executable(madi_tests main.cpp)
private_gcc_enable_modules(madi_tests PROFILE stack_profile)
string(REPEAT "z" 70000 long_literal)
configure_file(large.cppm.in large.cppm @ONLY)
target_sources(madi_tests PRIVATE FILE_SET CXX_MODULES BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}"
  FILES faults.cppm cases.cppm reexport.cppm features.cppm printer.cppm "${CMAKE_CURRENT_BINARY_DIR}/large.cppm")
target_link_libraries(madi_tests PRIVATE madi::madi)

add_test(NAME madi.behavior COMMAND "${POWERSHELL7_EXECUTABLE}" -NoProfile -File "${CMAKE_CURRENT_SOURCE_DIR}/verify.ps1"
  -Executable "$<TARGET_FILE:madi_tests>")
set_tests_properties(madi.behavior PROPERTIES TIMEOUT 180 LABELS madi)

madi_discover_tests(madi_tests PREFIX "madi." LABEL madi)

# Programs that must not compile; each names its expected diagnostic on line 1.
stack_add_rejections(madi LINK madi::madi CASES
  reject/duplicate.cpp reject/signature.cpp reject/require_nonvoid.cpp reject/forbid_violation.cpp
  reject/effects_violation.cpp reject/cases_mismatch.cpp reject/types_unsubstitutable.cpp
  reject/constant_failure.cpp reject/duplicate_parameterized.cpp reject/fixture_default.cpp
  reject/suite_variable.cpp)
