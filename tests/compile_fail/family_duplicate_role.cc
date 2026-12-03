#include "../../attr/schema.h"
using namespace litestl::attr;
using UvFamily = AttrFamily<"uv", Role<"coord", Column<litestl::math::float2>>, Role<"coord", Column<float>>>;
int main()
{
  AttrGroup g;
  UvFamily::find<"coord">(g, "main"); // two roles named "coord"
  return 0;
}
