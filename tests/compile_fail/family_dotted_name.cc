#include "../../attr/schema.h"
using namespace litestl::attr;
using UvFamily = AttrFamily<"uv.sub", Role<"coord", Column<litestl::math::float2>>>;
int main()
{
  AttrGroup g;
  UvFamily::find<"coord">(g, "main"); // a dotted family would break the three-part names
  return 0;
}
