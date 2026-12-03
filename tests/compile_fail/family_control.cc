// Positive control: must compile (proves the include setup of the family tests).
#include "../../attr/schema.h"
using namespace litestl::attr;
using UvFamily = AttrFamily<"uv", Role<"coord", Column<litestl::math::float2>>>;
int main()
{
  AttrGroup g;
  UvFamily::ensure<"coord">(g, "main");
  return 0;
}
