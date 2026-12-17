/* FlagOperators' compound assignments change their left operand, and so the binding
 * descriptors of unsigned numbers carry NumberFlags::Unsigned. They used to return the
 * result and drop it, so `|=` did nothing: every unsigned number was described as
 * signed, and the N-API runtime copied a Uint8Array for a span<uint8_t> element by
 * element instead of sharing it. */
#include "../binding/binding.h"
#include "../util/compiler_util.h"
#include "test_util.h"

#include <cstdint>

test_init;

namespace {

enum class Bits { None = 0, A = 1 << 0, B = 1 << 1, C = 1 << 2 };
FlagOperators(Bits);

constexpr Bits orAssigned()
{
  Bits b = Bits::A;
  b |= Bits::B;
  return b;
}
static_assert(orAssigned() == (Bits::A | Bits::B), "|= changes its left operand");

/* Bind<T>() describes T with a Number<T>; reading it as another instantiation (it was
 * Number<char> for every T) is a type confusion that UBSan's vptr check reports. */
template <typename T> bool isUnsigned()
{
  const litestl::binding::BindingBase *b = litestl::binding::Bind<T>();
  return (int(static_cast<const litestl::binding::types::Number<T> *>(b)->flags) &
          int(litestl::binding::NumberFlags::Unsigned)) != 0;
}

} // namespace

int main()
{
  using namespace litestl::binding;
  litestl::alloc::PermanentGuard guard;

  Bits b = Bits::A;
  Bits &same = (b |= Bits::C);
  test_assert(&same == &b);
  test_assert(b == (Bits::A | Bits::C));
  b &= Bits::C;
  test_assert(b == Bits::C);
  b ^= Bits::B | Bits::C;
  test_assert(b == Bits::B);

  test_assert(isUnsigned<uint8_t>());
  test_assert(isUnsigned<uint16_t>());
  test_assert(isUnsigned<uint32_t>());
  test_assert(isUnsigned<uint64_t>());
  test_assert(!isUnsigned<int8_t>());
  test_assert(!isUnsigned<int32_t>());
  test_assert(!isUnsigned<int64_t>());

  return test_end();
}
