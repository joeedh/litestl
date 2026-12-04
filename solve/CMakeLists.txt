# litestl::solve — sparse symmetric orderings and factorizations
# (documentation/solve.md). Its arithmetic lives in these .cc files, so the strict
# FP flags are PRIVATE: the factor's bits don't depend on the consumer's flags.
add_library(solve STATIC
  csr.cc
  amd.cc
  ldlt.cc
  csr.h
  amd.h
  ldlt.h
)
target_link_libraries(solve PUBLIC util)
target_include_directories(solve PUBLIC .. ../..)
if (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC" AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  target_compile_options(solve PRIVATE /clang:-ffp-contract=off) # see attr/CMakeLists.txt
elseif (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
  target_compile_options(solve PRIVATE /fp:precise)
else()
  target_compile_options(solve PRIVATE
    -ffp-contract=off -fno-fast-math -fno-associative-math
    -fno-unsafe-math-optimizations -fno-reciprocal-math)
endif()
