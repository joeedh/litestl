include(ExternalProject)
include(FetchContent)

if (NOT BUILD_WASM) 
	include(CTest)
endif()

FetchContent_Declare(
	DTL
	GIT_REPOSITORY https://github.com/joeedh/dtl.git
)
FetchContent_MakeAvailable(DTL dtl)

# On Windows a failed assert or abort() exits with code 3 instead of opening a dialog
# that hangs the run (no_dialogs.cc).
set(LITESTL_TEST_SUPPORT_SOURCES "")
if (WIN32)
  set(LITESTL_TEST_SUPPORT_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/no_dialogs.cc")
endif()

include(../build_files/test_group.cmake)

# test(<file.cc> <group> [libs...]): a test file of the executable litestl_tests_<group>, and the ctest <file.cc>_out
# that runs it. The files of a group share its libraries.
function(test file group)
  set(target litestl_tests_${group})
  get_filename_component(name ${file} NAME_WE)
  if (NOT TARGET ${target})
    litestl_group_test(${target} ${name} ${file})
    target_sources(${target} PRIVATE ${LITESTL_TEST_SUPPORT_SOURCES})
    add_dependencies(${target} dtl)
    target_link_libraries(${target} PRIVATE dtl)
    target_include_directories(${target} PRIVATE util math mesh platform binding_generators binding)
    target_compile_definitions(${target} PRIVATE LITESTL_TEST_SCALE_DEFAULT=${LITESTL_TEST_SCALE})
    # Test inputs must not depend on FMA contraction (gcc defaults to -ffp-contract=fast).
    if (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC" AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
      target_compile_options(${target} PRIVATE /clang:-ffp-contract=off) # see attr/CMakeLists.txt
    elseif (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
      target_compile_options(${target} PRIVATE /fp:precise)
    else()
      target_compile_options(${target} PRIVATE -ffp-contract=off)
    endif()
  else()
    litestl_group_test(${target} ${name} ${file})
  endif()
  target_link_libraries(${target} PRIVATE ${ARGN} util math platform)
  add_test(NAME ${file}_out COMMAND ${target} ${name})
  set_tests_properties(${file}_out PROPERTIES ENVIRONMENT
    "LSAN_OPTIONS=suppressions=${CMAKE_CURRENT_SOURCE_DIR}/lsan.supp")
endfunction()

# Heavy randomized suites: labelled "long" so consumers can skip them
# (ctest -LE long); case counts scale with LITESTL_TEST_SCALE.
function(test_long file group)
  test(${file} ${group} ${ARGN})
  set_tests_properties(${file}_out PROPERTIES LABELS long)
endfunction()

test(test_boolvector.cc util)
test(test_function.cc util)
test(test_map.cc util)
test(test_detmath.cc math detmath)
if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  # libquadmath as an offline accuracy oracle for this test only
  target_link_libraries(litestl_tests_math PRIVATE quadmath)
  set_property(SOURCE test_detmath.cc APPEND PROPERTY COMPILE_DEFINITIONS LITESTL_TEST_QUADMATH)
endif()
test(test_math_vec.cc math)
test(test_matrix.cc math)
test(test_transform.cc math)
test(test_pool.cc util)
test(test_set.cc util)
test(test_task.cc util)
test(test_vector.cc util)
test(test_shared_ptr.cc util)
test(test_binding_method.cc binding binding)
test(test_binding_constructor.cc binding binding)
test(test_binding_iface.cc binding binding)
test(test_binding_system.cc binding binding)
test(test_flag_operators.cc binding binding)
test(test_binding_functions.cc binding binding_fixture binding_generators)
test(test_string.cc util)
test(test_binfile.cc io io)
if (WIN32)
  test(test_embed_windows.cc binding binding io)
endif()
test(test_print_stack_trace.cc util platform)
test(test_value_or_errors_union.cc util)
test(test_value_or_errors_constexpr.cc util)
test_long(test_wideint.cc math)
test(test_hash128.cc util)
test(test_rng.cc util)
test_long(test_predicates.cc predicates predicates_stats)
test(test_determinism_digest.cc math predicates)
test(test_predicates_sos.cc math predicates)
test(test_predicates_value.cc predicates predicates_stats)
test(test_rc_buffer.cc util)
test(test_bytes.cc io)
test(test_io_record.cc io io)
test(test_io_record_value.cc io io)
test(test_png.cc io)
test(test_deflate.cc io)
test(test_alloc.cc util)
test(test_sort.cc util)
test(test_attr_column.cc attr attr)
test_long(test_attr_model.cc attr attr)
test(test_attr_group.cc attr attr)
test(test_attr_schema.cc attr attr)
test(test_attr_pool.cc attr attr)
test_long(test_attr_pool_model.cc attr attr)
test(test_attr_pool_threads.cc attr attr)
test(test_attr_pool_digest.cc attr attr)
test(test_attr_write_guard.cc attr attr)
test(test_solve_ldlt.cc solve solve detmath)
test(test_solve_supernodal.cc solve solve detmath)
test(test_solve_nd.cc solve solve detmath)
test(test_solve_sn_symbolic.cc solve solve)
test_long(test_solve_ldlt_large.cc solve solve)
test(test_solve_gmres.cc solve solve detmath)
test(test_solve_core.cc solve solve)
test(test_solve_guard.cc solve solve)
test(test_solve_assembly.cc solve solve)
test(test_solve_convergence.cc solve solve)
test_long(test_solve_core_large.cc solve solve)
# Compile-fail tests: each snippet must be rejected by the compiler with the
# expected diagnostic (attr schemas hoist attribute shape errors to compile
# time). The control snippet must compile, proving the include setup.
if (NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
  set(CF_FLAGS -std=c++20 -fsyntax-only)
  add_test(NAME compile_ok_schema_control
    COMMAND ${CMAKE_CXX_COMPILER} ${CF_FLAGS} ${CMAKE_CURRENT_SOURCE_DIR}/compile_fail/schema_control.cc)
  macro(compile_fail name regex)
    add_test(NAME compile_fail_${name}
      COMMAND ${CMAKE_CXX_COMPILER} ${CF_FLAGS} ${CMAKE_CURRENT_SOURCE_DIR}/compile_fail/${name}.cc)
    set_tests_properties(compile_fail_${name} PROPERTIES PASS_REGULAR_EXPRESSION "${regex}")
  endmacro()
  compile_fail(schema_unknown_name "no attribute named this in the schema")
  compile_fail(schema_duplicate_name "duplicate attribute names")
  compile_fail(schema_def_not_in_schema "attribute definition is not in the schema")
  compile_fail(schema_wrong_column_type "invalid initialization|cannot bind|non-const lvalue reference")
  compile_fail(schema_not_a_column "constraints not satisfied|not satisfied|AttrDefinition")
endif()
test(test_attr_family.cc attr attr)
if (NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
  add_test(NAME compile_ok_family_control
    COMMAND ${CMAKE_CXX_COMPILER} ${CF_FLAGS} ${CMAKE_CURRENT_SOURCE_DIR}/compile_fail/family_control.cc)
  compile_fail(family_unknown_role "no role named this in the family")
  compile_fail(family_duplicate_role "duplicate role names")
  compile_fail(family_dotted_name "family names are non-empty and use only letters")
endif()
if (NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
  add_test(NAME compile_ok_sort_control
    COMMAND ${CMAKE_CXX_COMPILER} ${CF_FLAGS} ${CMAKE_CURRENT_SOURCE_DIR}/compile_fail/sort_control.cc)
  compile_fail(sort_bool_comparator "constraints not satisfied|not satisfied|VectorSortComparator|no matching")
endif()
# Header check: every litestl header compiles on its own with only the parent of
# litestl on the include path, the way a host includes "litestl/util/vector.h".
# litestl includes its own files by relative path, so it needs nothing more.
get_filename_component(LT_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
get_filename_component(LT_ROOT_NAME "${LT_ROOT}" NAME)
get_filename_component(LT_ROOT_PARENT "${LT_ROOT}" DIRECTORY)
file(GLOB_RECURSE LT_HEADERS RELATIVE "${LT_ROOT}" CONFIGURE_DEPENDS "${LT_ROOT}/*.h")
# Skipped: binding/napi needs node_api.h, util/wasm.h is WASM only, math/lut.h is
# unfinished, and binding_method.h only compiles through binding.h (include cycle).
list(FILTER LT_HEADERS EXCLUDE REGEX
  "^(extern|tests|build|binding/napi)/|node_modules/|^util/wasm\\.h$|^math/lut\\.h$|^binding/binding_method\\.h$")
set(LT_HEADER_CHECK_SRC "")
foreach(header IN LISTS LT_HEADERS)
  string(MAKE_C_IDENTIFIER "${header}" stem)
  set(src "${CMAKE_CURRENT_BINARY_DIR}/header_check/${stem}.cc")
  file(CONFIGURE OUTPUT "${src}" CONTENT "#include \"${LT_ROOT_NAME}/${header}\"\n")
  list(APPEND LT_HEADER_CHECK_SRC "${src}")
endforeach()
add_library(litestl_header_check OBJECT ${LT_HEADER_CHECK_SRC})
target_include_directories(litestl_header_check PRIVATE "${LT_ROOT_PARENT}")
test(test_attr_digest.cc attr attr)
litestl_check_test_groups(check_litestl_test_groups)
# A7 probe: same workload compiled asking for FP contraction; attr's PUBLIC
# flags and the kernels' pragmas must keep the digest identical.
add_executable(test_attr_digest_fma attr_digest_fma.cc ${LITESTL_TEST_SUPPORT_SOURCES})
add_dependencies(test_attr_digest_fma dtl)
target_link_libraries(test_attr_digest_fma PUBLIC dtl util attr math platform)
target_include_directories(test_attr_digest_fma PUBLIC util math platform)
# clang-cl takes clang flags only through /clang:.
if (CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
  target_compile_options(test_attr_digest_fma PRIVATE /clang:-ffp-contract=fast)
else()
  target_compile_options(test_attr_digest_fma PRIVATE -ffp-contract=fast)
endif()
add_test(NAME test_attr_digest_fma COMMAND test_attr_digest_fma)

include(../build_files/macros.cmake)
if (BUILD_WASM)
 	set(LIB2
        PRIVATE platform
        PRIVATE util
        PRIVATE math
        PRIVATE binding
        PRIVATE binding_generators
    )
	
	set(MYWASM "getBindingManager\nmain\nClearMessageBuf\nGetMessageBuf")

	add_executable(test_binding_system "test_binding_system.cc")
	add_link_options(-sINITIAL_MEMORY=943718400)
	add_link_options(-sALLOW_MEMORY_GROWTH=1)
	target_link_libraries(test_binding_system PRIVATE ${LIB2})
	get_target_property(wasm_symbols binding INTERFACE_WASM_SYMBOLS)

	build_wasm_post(test_binding_system "test_binding_system.cc" "${LIB2}" "${wasm_symbols}\n${MYWASM}")
	# 1. Get the directory where the target was defined
	get_target_property(TARGET_SRC_DIR test_binding_system SOURCE_DIR)

	file(GENERATE OUTPUT "${TARGET_SRC_DIR}/test_binding_system.path.txt" CONTENT "$<TARGET_FILE:test_binding_system>")
endif()
# Benchmarks: built, not registered with ctest (run manually in Release).
add_executable(bench_attr bench_attr.cc)
target_link_libraries(bench_attr PUBLIC attr util math platform)
target_include_directories(bench_attr PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
add_executable(bench_attr_pool bench_attr_pool.cc)
target_link_libraries(bench_attr_pool PUBLIC attr util math platform)
target_include_directories(bench_attr_pool PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
add_executable(bench_ldlt bench_ldlt.cc)
target_link_libraries(bench_ldlt PUBLIC solve util math detmath platform)
target_include_directories(bench_ldlt PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
