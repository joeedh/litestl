# litestl::solve — sparse symmetric orderings and factorizations, GMRES for
# nonsymmetric systems, and the solver core on top of them
# (documentation/solve.md).
#
# The strict FP flags are PUBLIC. The factorization's arithmetic lives in these
# .cc files, but the solver core's term kinds are templates (terms.h) whose row
# code is compiled in the consumer's translation units, so their bits depend on
# the consumer's flags too. As in attr/, clang-cl gets clang's flag in place of
# /fp:precise, which would allow contraction on a target with FMA.
add_library(solve STATIC
  csr.cc
  amd.cc
  nd.cc
  ldlt.cc
  supernodal.cc
  supernodal_factor.cc
  supernodal_kernel.cc
  gmres.cc
  problem.cc
  terms.cc
  pattern.cc
  assemble.cc
  line_search.cc
  strategy.cc
  strategy_iterative.cc
  csr.h
  amd.h
  nd.h
  ldlt.h
  supernodal.h
  supernodal_kernel.h
  gmres.h
  problem.h
  terms.h
  pattern.h
  assemble.h
  line_search.h
  linear_solver.h
  strategy.h
  strategy_run.h
)
target_link_libraries(solve PUBLIC util)
target_include_directories(solve PUBLIC .. ../..)
if (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC" AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  target_compile_options(solve PUBLIC /clang:-ffp-contract=off)
elseif (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
  target_compile_options(solve PUBLIC /fp:precise)
else()
  target_compile_options(solve PUBLIC
    -ffp-contract=off -fno-fast-math -fno-associative-math
    -fno-unsafe-math-optimizations -fno-reciprocal-math)
endif()
