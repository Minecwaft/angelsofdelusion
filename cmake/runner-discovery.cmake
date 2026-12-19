function(stack_discover_runner target kind script)
  cmake_parse_arguments(P "" "PREFIX;LABEL" "ARGS" ${ARGN})
  set(list_file "${CMAKE_CURRENT_BINARY_DIR}/${target}_${kind}.cmake")
  set(loader_file "${CMAKE_CURRENT_BINARY_DIR}/${target}_${kind}_include.cmake")
  set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${script}")
  add_custom_command(TARGET ${target} POST_BUILD
    COMMAND "${CMAKE_COMMAND}" "-DEXECUTABLE=$<TARGET_FILE:${target}>" "-DOUTPUT=${list_file}"
      "-DPREFIX=${P_PREFIX}" "-DLABEL=${P_LABEL}" "-DARGS=${P_ARGS}" -P "${script}"
    BYPRODUCTS "${list_file}"
    VERBATIM)
  file(GENERATE OUTPUT "${loader_file}" CONTENT
    "if(EXISTS [==[$<TARGET_FILE:${target}>]==] AND EXISTS [==[${list_file}]==])\n  include([==[${list_file}]==])\nendif()\n")
  set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${loader_file}")
endfunction()
