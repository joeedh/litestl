#include "../attr/bool_column.h"
#include "../attr/column.h"
#include "../attr/registry.h"

#include "test_harness.h"

test_init;

using namespace litestl;
using namespace litestl::attr;

static void smoke()
{
  Column<float> c(1.5f, 2);
  c.resize(10);
  test_assert(c[3] == 1.5f && c.page_count() == 3);
  c.set(5, 2.0f);
  test_assert(c[5] == 2.0f && c.page_state(1) == PageState::Dense);
  auto snap = c.share();
  c.set(5, 3.0f);
  test_assert(static_cast<Column<float> &>(*snap)[5] == 2.0f && c[5] == 3.0f);
  test_assert(&c.type() == ColumnTypeRegistry::global().find("f32"));
  test_assert(ColumnTypeRegistry::global().find("f64x3") && ColumnTypeRegistry::global().find("bool"));
  BoolColumn b;
  b.resize(4);
  set_bool(b, 2, true);
  test_assert(get_bool(b, 2) && !get_bool(b, 1));
}

/* fill() with a value read from the column: turning a dense page uniform
 * releases its buffer, which used to free the value before it was stored. */
static void fill_from_own_element()
{
  Column<float> c(0.0f, 2); /* 4 elements per page */
  c.resize(16);
  for (uint32_t i = 0; i < 16; i++) {
    c.set(i, float(i) + 0.5f);
  }
  test_assert(c.page_state(0) == PageState::Dense);

  c.fill(0, 4, c[3]); /* the page holding c[3] becomes uniform */
  test_assert(c.page_state(0) == PageState::Constant);
  for (uint32_t i = 0; i < 4; i++) {
    test_assert(c[i] == 3.5f);
  }

  c.fill(4, 12, c[5]); /* page 1 is released before pages 2 and 3 are filled */
  for (uint32_t i = 4; i < 16; i++) {
    test_assert(c[i] == 5.5f);
  }
}

int main()
{
  smoke();
  fill_from_own_element();
  return test_end();
}
