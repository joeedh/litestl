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
# includes the attr headers agrees on the store layout. Defaults to ON in Debug.
if (CMAKE_BUILD_TYPE STREQUAL "Debug")
  set(_lt_write_guard_default ON)
else()
  set(_lt_write_guard_default OFF)
endif()
option(LITESTL_WRITE_GUARD "Check attr stores against their owner's write guard" ${_lt_write_guard_default})
if (LITESTL_WRITE_GUARD)
  target_compile_definitions(attr PUBLIC LITESTL_WRITE_GUARD=1)
else()
  target_compile_definitions(attr PUBLIC LITESTL_WRITE_GUARD=0)
endif()
if (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
  target_compile_options(attr PUBLIC /fp:precise)
else()
  target_compile_options(attr PUBLIC
    -ffp-contract=off -fno-fast-math -fno-associative-math
    -fno-unsafe-math-optimizations -fno-reciprocal-math)
endif()
