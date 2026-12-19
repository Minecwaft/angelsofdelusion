add_custom_target(package_all)

function(stack_game_package id)
  cmake_parse_arguments(PARSE_ARGV 1 spec "" "TARGET;DISPLAY_NAME" "FILES;TOOLS")
  if(NOT id MATCHES "^[a-z][a-z0-9_-]*$" OR id MATCHES "^(all|list)$" OR TARGET "package_${id}"
     OR spec_UNPARSED_ARGUMENTS OR spec_KEYWORDS_MISSING_VALUES OR NOT TARGET "${spec_TARGET}")
    message(FATAL_ERROR "Invalid or duplicate game package: ${id}")
  endif()
  get_target_property(kind "${spec_TARGET}" TYPE)
  if(NOT kind STREQUAL "EXECUTABLE" OR NOT spec_DISPLAY_NAME OR spec_DISPLAY_NAME MATCHES "[\t\r\n;]")
    message(FATAL_ERROR "${id} requires an executable and a single-line display name")
  endif()

  # Tab-separated destination/source pairs. The executable is always first.
  set(manifest "${CMAKE_CURRENT_BINARY_DIR}/${id}-package.tsv")
  set(entries "${id}.exe\t$<TARGET_FILE:${spec_TARGET}>\n")
  foreach(tool IN LISTS spec_TOOLS)
    if(NOT TARGET "${tool}")
      message(FATAL_ERROR "Unknown package tool: ${tool}")
    endif()
    get_target_property(kind "${tool}" TYPE)
    if(NOT kind STREQUAL "EXECUTABLE")
      message(FATAL_ERROR "Package tool must be an executable: ${tool}")
    endif()
    string(APPEND entries "${tool}.exe\t$<TARGET_FILE:${tool}>\n")
  endforeach()
  list(LENGTH spec_FILES count)
  math(EXPR odd "${count} % 2")
  if(odd)
    message(FATAL_ERROR "${id}: FILES requires destination/source pairs")
  endif()
  while(count GREATER 0)
    list(POP_FRONT spec_FILES dest source)
    if("${dest}${source}" MATCHES "[\t\r\n]" OR NOT IS_ABSOLUTE "${source}")
      message(FATAL_ERROR "${id}: invalid package entry or non-absolute source: ${dest}")
    endif()
    string(APPEND entries "${dest}\t${source}\n")
    math(EXPR count "${count} - 2")
  endwhile()
  file(GENERATE OUTPUT "${manifest}" CONTENT "${entries}")
  set_property(GLOBAL APPEND PROPERTY STACK_GAME_PACKAGES "${id}\t${spec_DISPLAY_NAME}")

  add_custom_target(package_${id}
    COMMAND "${POWERSHELL7_EXECUTABLE}" -NoProfile -File "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/package-game.ps1"
      -Game "${id}" -Manifest "${manifest}" -Strip "${CMAKE_STRIP}" -Distribution "${CMAKE_SOURCE_DIR}/dist"
    DEPENDS "${spec_TARGET}" ${spec_TOOLS}
    COMMENT "Packaging ${spec_DISPLAY_NAME}" VERBATIM)
  add_dependencies(package_all package_${id})
endfunction()

function(stack_package_catalog)
  get_property(games GLOBAL PROPERTY STACK_GAME_PACKAGES)
  list(SORT games)
  list(JOIN games "\n" catalog)
  set(path "${CMAKE_BINARY_DIR}/games/packages.tsv")
  file(GENERATE OUTPUT "${path}" CONTENT "${catalog}")
  add_custom_target(package_list COMMAND "${CMAKE_COMMAND}" -E cat "${path}"
    COMMENT "Registered game packages" VERBATIM)
endfunction()
