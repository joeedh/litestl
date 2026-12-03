// Positive control: a three-way comparator must compile.
#include "../../util/vector.h"
int main()
{
  litestl::util::Vector<int> v;
  v.append(2);
  v.append(1);
  v.sort([](const int &a, const int &b) { return a - b; });
  return v[0];
}
