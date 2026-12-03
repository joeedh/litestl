#include "../../attr/schema.h"
using namespace litestl::attr;
using UvFamily = AttrFamily<"uv", Role<"coord", Column<litestl::math::float2>>>;
int main()
{
  AttrGroup g;
  UvFamily::ensure<"cord">(g, "main"); // typo: not a role of the family
  return 0;
}
