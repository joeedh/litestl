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

bool isUnsigned(const litestl::binding::BindingBase *b)
{
  using N = litestl::binding::types::Number<char>;
  return (int(reinterpret_cast<const N *>(b)->flags) &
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

  test_assert(isUnsigned(Bind<uint8_t>()));
  test_assert(isUnsigned(Bind<uint16_t>()));
  test_assert(isUnsigned(Bind<uint32_t>()));
  test_assert(isUnsigned(Bind<uint64_t>()));
  test_assert(!isUnsigned(Bind<int8_t>()));
  test_assert(!isUnsigned(Bind<int32_t>()));
  test_assert(!isUnsigned(Bind<int64_t>()));

  return test_end();
}
