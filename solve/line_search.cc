#include "line_search.h"

#include <cmath>

namespace litestl::solve {

LineSearchResult armijo_backtrack(double phi0,
                                  double slope,
                                  double t_natural,
                                  double t_limit,
                                  int32_t max_evaluations,
                                  const LineSearchOptions &options,
                                  util::function_ref<double(double)> phi)
{
  LineSearchResult r;
  r.first_t = t_natural;
  if (std::isfinite(t_limit)) {
    const double cap = options.first_step_of_max_step * t_limit;
    if (cap < t_natural) {
      r.first_t = cap;
      r.capped = true;
    }
  }
  if (!(slope < 0.0) || !(r.first_t > 0.0) || !std::isfinite(r.first_t)) {
    return r;
  }
  double t = r.first_t;
  for (int32_t i = 0; i <= options.max_backtracks; i++) {
    if (r.evaluations >= max_evaluations) {
      r.out_of_budget = true;
      return r;
    }
    const double v = phi(t);
    r.evaluations++;
    if (std::isfinite(v)) {
      if (v < phi0 && v <= phi0 + options.armijo * t * slope) {
        r.accepted = true;
        r.t = t;
        r.value = v;
        return r;
      }
    }
    else {
      r.nonfinite++;
    }
    t *= options.backtrack;
  }
  return r;
}

} // namespace litestl::solve
