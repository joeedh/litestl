#include "../attr/bool_column.h"
#include "../attr/schema.h"

#include "splitmix64.h"
#include "test_harness.h"

test_init;

using namespace litestl;
using namespace litestl::attr;

/* host domain tags: litestl only carries them */
struct Coedge {};
struct Edge {};
struct Face {};

struct Chart : Role<"chart", Column<uint32_t>, Face> {
  static uint32_t default_value()
  {
    return 0xffffffffu;
  }
};

using UvFamily = AttrFamily<"uv",
                            Role<"coord", Column<math::float2>, Coedge>,
                            Role<"seam", BoolColumn, Edge>,
                            Role<"pin", BoolColumn, Coedge>,
                            Chart,
                            Role<"page", Column<uint32_t>, Face, ColumnFlags::Temp>>;

static_assert(UvFamily::name == "uv" && UvFamily::role_count == 5);
static_assert(UvFamily::index_of("pin") == 2 && UvFamily::index_of("nope") == UvFamily::npos);
static_assert(std::is_same_v<UvFamily::primary_role::column_type, Column<math::float2>>);
static_assert(std::is_same_v<UvFamily::role<"seam">::tag, Edge>);
static_assert(std::is_same_v<UvFamily::role<"seam">::column_type, BoolColumn>);
static_assert(std::is_same_v<UvFamily::role<"chart">, Chart>);
static_assert(std::is_same_v<decltype(UvFamily::ensure<"coord">(std::declval<AttrGroup &>(), "")),
                             Column<math::float2> *>);
static_assert(std::is_same_v<decltype(UvFamily::find<"pin">(std::declval<const AttrGroup &>(), "")),
                             const BoolColumn *>);
static_assert(FamilyRole<Chart> && !FamilyRole<AttrDef<"x", Column<float>>>);

static std::string_view sv(const util::string &s)
{
  return std::string_view(s);
}

static void run_roles()
{
  AttrGroup g(4);
  g.resize(10);

  auto *coord = UvFamily::ensure<"coord">(g, "main");
  test_assert(coord && coord->size() == 10);
  test_assert(g.find_any("uv.main.coord") == coord);
  test_assert(UvFamily::find<"coord">(g, "main") == coord);
  test_assert(UvFamily::ensure<"coord">(g, "main") == coord);
  const AttrGroup &cg = g;
  test_assert(UvFamily::find<"coord">(cg, "main") == coord);
  test_assert(!UvFamily::find<"coord">(g, "other") && !UvFamily::find<"seam">(g, "main"));

  BoolColumn *seam = UvFamily::ensure<"seam">(g, "main");
  test_assert(seam && g.find_any("uv.main.seam") == seam);
  set_bool(*seam, 3, true);
  test_assert(get_bool(*UvFamily::find<"seam">(g, "main"), 3));

  auto *chart = UvFamily::ensure<"chart">(g, "main");
  test_assert(chart && (*chart)[9] == 0xffffffffu); /* role default */
  auto *page = UvFamily::ensure<"page">(g, "main");
  test_assert(page && has_flag(page->flags(), ColumnFlags::Temp)); /* role flags */

  test_assert(sv(UvFamily::column_name<"pin">("main")) == "uv.main.pin");
  test_assert(sv(UvFamily::column_name<"coord">("UVMap.001")) == "uv.UVMap%2E001.coord");
  test_assert(sv(UvFamily::prefix("UVMap.001")) == "uv.UVMap%2E001.");
  auto *imported = UvFamily::ensure<"coord">(g, "UVMap.001");
  test_assert(imported && imported != coord && g.find_any("uv.UVMap%2E001.coord") == imported);

  /* a column of another type under the role's name is not handed out */
  test_assert(g.ensure<Column<float>>("uv.wrong.coord"));
  test_assert(!UvFamily::find<"coord">(g, "wrong") && !UvFamily::ensure<"coord">(g, "wrong"));
  /* same type, other default or flags: ensure refuses as attr::ensure does, find returns it */
  test_assert(g.ensure<Column<uint32_t>>("uv.zero.chart", 0u));
  test_assert(!UvFamily::ensure<"chart">(g, "zero") && UvFamily::find<"chart">(g, "zero"));

  /* the empty instance name is not allowed */
  test_assert(!UvFamily::ensure<"coord">(g, "") && !UvFamily::find<"coord">(g, ""));
  test_assert(UvFamily::column_name<"coord">("").size() == 0);
  test_assert(UvFamily::instance_columns(g, "").size() == 0 && UvFamily::remove_instance(g, "") == 0);
}

static void run_instances()
{
  AttrGroup g(4);
  g.resize(3);
  const char *names[] = {"zeta", "main", "~x", "UVMap.001", "a b", "UVMap"};
  for (const char *n : names) {
    test_assert(UvFamily::ensure<"coord">(g, n));
  }
  /* not instances: no primary column, wrong type, malformed middle, other family */
  test_assert(UvFamily::ensure<"seam">(g, "seamonly"));
  test_assert(g.ensure<Column<float>>("uv.floaty.coord"));
  test_assert(g.ensure<Column<math::float2>>("uv.bad%2e.coord"));
  test_assert(g.ensure<Column<math::float2>>("uv.a.b.coord"));
  test_assert(g.ensure<Column<math::float2>>("uv..coord"));
  test_assert(g.ensure<Column<math::float2>>("uvx.main.coord"));
  test_assert(g.ensure<Column<math::float2>>("uv.main.coordx"));
  test_assert(g.ensure<Column<math::float2>>("uv.main.xcoord"));

  util::Vector<util::string> got = UvFamily::instances(g);
  const char *want[] = {"UVMap", "UVMap.001", "a b", "main", "zeta", "~x"}; /* byte order */
  test_assert(got.size() == 6);
  for (size_t i = 0; i < got.size() && i < 6; i++) {
    test_assert(sv(got[int(i)]) == want[i]);
  }

  /* whole-instance operations are prefix operations */
  test_assert(UvFamily::ensure<"seam">(g, "UVMap.001") && UvFamily::ensure<"pin">(g, "UVMap.001"));
  test_assert(g.ensure<Column<float>>("uv.UVMap%2E001.extra"));
  util::Vector<util::string> cols = UvFamily::instance_columns(g, "UVMap.001");
  const char *want_cols[] = {
      "uv.UVMap%2E001.coord", "uv.UVMap%2E001.extra", "uv.UVMap%2E001.pin", "uv.UVMap%2E001.seam"};
  test_assert(cols.size() == 4);
  for (size_t i = 0; i < cols.size() && i < 4; i++) {
    test_assert(sv(cols[int(i)]) == want_cols[i]);
  }
  test_assert(UvFamily::instance_columns(g, "UVMap").size() == 1); /* "uv.UVMap." stops at the dot */
  const uint32_t before = g.column_count();
  test_assert(UvFamily::remove_instance(g, "UVMap.001") == 4 && g.column_count() == before - 4);
  test_assert(!UvFamily::find<"coord">(g, "UVMap.001") && UvFamily::find<"coord">(g, "UVMap"));
  test_assert(UvFamily::instances(g).size() == 5);
  test_assert(UvFamily::remove_instance(g, "UVMap.001") == 0);

  /* builtin columns are listed but never removed */
  using Fixed = AttrDef<"uv.fixed.coord", Column<math::float2>>;
  TypedGroup<Schema<Fixed>> tg(4);
  test_assert(UvFamily::find<"coord">(tg.group(), "fixed") == &tg.get<"uv.fixed.coord">());
  test_assert(UvFamily::instances(tg.group()).size() == 1);
  test_assert(UvFamily::remove_instance(tg.group(), "fixed") == 0 && tg.group().column_count() == 1);
}

static util::string bytes(std::string_view s)
{
  util::string out;
  for (char c : s) {
    out += c;
  }
  return out;
}

static bool round_trips(std::string_view name)
{
  const util::string enc = UvFamily::encode(name);
  for (char c : sv(enc)) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                    c == '%';
    if (!ok) {
      return false;
    }
  }
  util::string dec;
  return UvFamily::decode(sv(enc), dec) && sv(dec) == name;
}

static void run_escaping()
{
  test_assert(sv(UvFamily::encode("UVMap.001")) == "UVMap%2E001");
  test_assert(sv(UvFamily::encode("a b%c")) == "a%20b%25c");
  test_assert(sv(UvFamily::encode("Az_09")) == "Az_09");
  test_assert(sv(UvFamily::encode("\xC3\xA9")) == "%C3%A9"); /* UTF-8 e-acute */
  test_assert(sv(UvFamily::encode(std::string_view("\0\xFF", 2))) == "%00%FF");

  /* every byte alone: plain bytes as is, the rest as three characters */
  for (int b = 0; b < 256; b++) {
    const char c = char(b);
    const std::string_view one(&c, 1);
    const bool plain = (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') || (b >= '0' && b <= '9') || b == '_';
    test_assert(UvFamily::encode(one).size() == (plain ? 1u : 3u));
    test_assert(round_trips(one));
  }
  /* all bytes in one name, forward and reversed */
  char all[256], rev[256];
  for (int b = 0; b < 256; b++) {
    all[b] = char(b);
    rev[b] = char(255 - b);
  }
  test_assert(round_trips(std::string_view(all, 256)) && round_trips(std::string_view(rev, 256)));
  for (const char *n : {"UVMap.001", "a.b.c", "  ", "%", "%%41", "%2E", "caf\xC3\xA9 \xE2\x82\xAC", "_"}) {
    test_assert(round_trips(n));
  }
  /* random mixed names */
  test::SplitMix64 rng(0x5eedf00dULL);
  test::FailureLog log("family round trip");
  for (int64_t i = 0; i < test::cases(2000); i++) {
    char buf[24];
    const int len = int(rng.range(1, 24));
    for (int k = 0; k < len; k++) {
      buf[k] = rng.coin() ? char("aZ9_.%"[rng.below(6)]) : char(rng.below(256));
    }
    log.count_case();
    log.check(round_trips(std::string_view(buf, size_t(len))), [&] { fprintf(stderr, "len %d", len); });
  }
  log.finish();

  /* decode: exactly one stored form per name */
  util::string out = bytes("unchanged");
  const char *bad[] = {
      "",      /* empty name */
      ".",     /* literal dot */
      "a.b",   /* literal dot */
      " ",     /* byte that must be escaped */
      "a b",   /* byte that must be escaped */
      "\xC3",  /* raw high byte */
      "%",     /* truncated escapes */
      "%2",
      "a%E",
      "%2e",   /* lowercase hex */
      "%c3%A9",
      "%G0",   /* not hex */
      "%-1",
      "%%41",
      "%41",   /* 'A' needs no escape */
      "%5F",   /* '_' */
      "%30",   /* '0' */
      "%7a",
      "%7A",   /* 'z' */
  };
  for (const char *b : bad) {
    test_assert(!UvFamily::decode(b, out));
  }
  test_assert(sv(out) == "unchanged");
  test_assert(UvFamily::decode("%00", out) && out.size() == 1 && sv(out)[0] == '\0');
  test_assert(UvFamily::decode("UVMap%2E001", out) && sv(out) == "UVMap.001");
  test_assert(UvFamily::decode("%25", out) && sv(out) == "%");
}

int main()
{
  run_roles();
  run_instances();
  run_escaping();
  return test_end();
}
