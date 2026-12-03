// A comparator returning bool converts to an int but is never negative, so it
// would leave the vector unsorted. Vector::sort must reject it.
#include "../../util/vector.h"
int main()
{
  litestl::util::Vector<int> v;
  v.append(2);
  v.append(1);
  v.sort([](const int &a, const int &b) { return a < b; });
  return v[0];
}
