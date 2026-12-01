# litestl::attr — paged copy-on-write attribute columns (documentation/attributes.md).
# FP flags are PUBLIC: mix kernels are header templates instantiated in
# consumer translation units as well as here, and must not be contracted.
add_library(attr STATIC
  registry.cc
  group.cc
  pool_store.cc
)
target_link_libraries(attr PUBLIC util math)
target_include_directories(attr PUBLIC .. ../..)
# Owner write guards (write_guard.h). PUBLIC, so every translation unit that
# includes the attr headers agrees on the store layout. AUTO (the default) turns
# them on in Debug configurations, by a generator expression, so multi-config
# generators (which leave CMAKE_BUILD_TYPE empty) get them in Debug too.
set(LITESTL_WRITE_GUARD "AUTO" CACHE STRING
    "Check attr stores against their owner's write guard: AUTO (on in Debug configurations), ON or OFF")
set_property(CACHE LITESTL_WRITE_GUARD PROPERTY STRINGS AUTO ON OFF)
if (LITESTL_WRITE_GUARD STREQUAL "AUTO")
  target_compile_definitions(attr PUBLIC LITESTL_WRITE_GUARD=$<IF:$<CONFIG:Debug>,1,0>)
elseif (LITESTL_WRITE_GUARD)
  target_compile_definitions(attr PUBLIC LITESTL_WRITE_GUARD=1)
else()
  target_compile_definitions(attr PUBLIC LITESTL_WRITE_GUARD=0)
endif()
# No FMA contraction. clang-cl's /fp:precise allows it (-ffp-contract=on: a target
# with FMA enabled fuses a*b+c), so clang-cl gets clang's flag in its place; its
# default model is precise anyway, and both together warn on every file.
if (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC" AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  target_compile_options(attr PUBLIC /clang:-ffp-contract=off)
elseif (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
  target_compile_options(attr PUBLIC /fp:precise)
else()
  target_compile_options(attr PUBLIC
    -ffp-contract=off -fno-fast-math -fno-associative-math
    -fno-unsafe-math-optimizations -fno-reciprocal-math)
endif()
