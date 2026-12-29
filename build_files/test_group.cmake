# Test executables that hold many test files. A test file keeps its own main(); compiled for a group, its main is
# renamed to <test>_main (and test_util.h's global `retval` to <test>_retval), and tests/support/group_main.cc runs the
# one named on the command line:   <group> test_foo [arguments of test_foo]
#
# litestl_group_test(<group> <test name> <file.cc> [DEFINITIONS <definition>...])
# Adds the file to the executable <group>, which the first call creates. The caller links the group and registers its
# tests: add_test(NAME <any name> COMMAND <group> <test name> [arguments]).
#
# Files of one group share a program, so names with external linkage must differ between them: put helpers in an
# unnamed namespace. The linker reports functions that clash, but it silently merges inline ones, methods of structs
# included; litestl_check_test_groups(<test name>) adds a test that finds those.
set_property(GLOBAL PROPERTY LITESTL_GROUP_MAIN "${CMAKE_CURRENT_LIST_DIR}/../tests/support/group_main.cc")

function(litestl_group_test group name file)
  cmake_parse_arguments(ARG "" "" "DEFINITIONS" ${ARGN})
  if (NOT TARGET ${group})
    get_property(runner GLOBAL PROPERTY LITESTL_GROUP_MAIN)
    cmake_path(NORMAL_PATH runner)
    set(table "${CMAKE_CURRENT_BINARY_DIR}/test_groups/${group}.inc")
    add_executable(${group} "${runner}")
    set_property(DIRECTORY APPEND PROPERTY LITESTL_TEST_GROUPS ${group})
    file(GENERATE OUTPUT "${table}" CONTENT "$<JOIN:$<TARGET_PROPERTY:${group},LITESTL_GROUP_TESTS>,\n>\n")
    target_compile_definitions(${group} PRIVATE LITESTL_GROUP_TABLE="${table}")
  endif()
  target_sources(${group} PRIVATE "${file}")

  # `int main()` or `int main(int argc, char **argv)`. A changed signature needs a new configure.
  cmake_path(ABSOLUTE_PATH file BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" OUTPUT_VARIABLE path)
  file(STRINGS "${path}" found REGEX "^(int|auto) main ?\\(")
  if (found MATCHES "main ?\\((void)?\\)")
    set(kind LITESTL_TEST_PLAIN)
  elseif (found MATCHES "main ?\\(int")
    set(kind LITESTL_TEST_ARGS)
  else()
    message(FATAL_ERROR "${file}: no main() that a test group can call")
  endif()
  set_property(TARGET ${group} APPEND PROPERTY LITESTL_GROUP_FILES "${path}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
  set_property(TARGET ${group} APPEND PROPERTY LITESTL_GROUP_TESTS "${kind}(${name})")
  set_property(SOURCE "${file}" APPEND PROPERTY COMPILE_DEFINITIONS
    "main=${name}_main" "retval=${name}_retval" ${ARG_DEFINITIONS})
endfunction()

# litestl_check_test_groups(<test name>): adds a test of the names in all groups of this directory. Without node, none.
function(litestl_check_test_groups name)
  find_program(LITESTL_NODE node)
  if (NOT LITESTL_NODE)
    message(STATUS "${name}: no node, so names that clash in a test group aren't looked for")
    return()
  endif()
  get_directory_property(groups LITESTL_TEST_GROUPS)
  set(lists)
  foreach(group IN LISTS groups)
    set(list "${CMAKE_CURRENT_BINARY_DIR}/test_groups/${group}.files")
    file(GENERATE OUTPUT "${list}" CONTENT "$<JOIN:$<TARGET_PROPERTY:${group},LITESTL_GROUP_FILES>,\n>\n")
    list(APPEND lists "${list}")
  endforeach()
  get_property(runner GLOBAL PROPERTY LITESTL_GROUP_MAIN)
  cmake_path(GET runner PARENT_PATH dir)
  cmake_path(SET script NORMALIZE "${dir}/../../build_files/check_test_groups.mjs")
  add_test(NAME ${name} COMMAND ${LITESTL_NODE} ${script} ${lists})
endfunction()
