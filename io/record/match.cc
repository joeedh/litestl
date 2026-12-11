#include "../record_value.h"

#include <algorithm>
#include <cstring>
#include <new>

namespace litestl::io {

bool sameType(FieldType a, FieldType b)
{
  const util::span<const uint8_t> x = a.bytes(), y = b.bytes();
  return a.valid() && b.valid() && x.size() == y.size() &&
         (x.empty() || x.data() == y.data() || memcmp(x.data(), y.data(), x.size()) == 0);
}

static bool sameMeta(Field a, Field b)
{
  const util::span<const uint8_t> x = a.meta(), y = b.meta();
  return x.size() == y.size() && (x.empty() || memcmp(x.data(), y.data(), x.size()) == 0);
}

namespace {

/* A name the program answers to, and the field that takes it. `rank` orders
 * entries of one name so the one that wins comes first, and makes every key
 * unique (so the sort's order is fixed). */
struct Entry {
  std::string_view name;
  uint64_t rank;
  int field;
};

bool entryLess(const Entry &a, const Entry &b)
{
  return a.name != b.name ? a.name < b.name : a.rank < b.rank;
}

/* The first entry with the name, or null. */
const Entry *findName(const Entry *begin, const Entry *end, std::string_view name)
{
  size_t lo = 0, hi = size_t(end - begin);
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    if (begin[mid].name < name) {
      lo = mid + 1;
    }
    else {
      hi = mid;
    }
  }
  return lo < size_t(end - begin) && begin[lo].name == name ? begin + lo : nullptr;
}

/* A buffer of entries from tryAlloc. */
struct Entries {
  Entry *data = nullptr;
  size_t size = 0;
  explicit Entries(size_t cap)
  {
    if (cap && cap <= ~size_t(0) / sizeof(Entry)) {
      data = static_cast<Entry *>(alloc::tryAlloc("io::matchFields", cap * sizeof(Entry)));
    }
  }
  ~Entries()
  {
    if (data) {
      alloc::release(data);
    }
  }
  Entries(const Entries &) = delete;
  Entries &operator=(const Entries &) = delete;
};

} // namespace

bool matchFields(FieldType file, FieldType program, util::span<const FieldAlias> aliases, util::span<FieldMatch> out)
{
  if (file.kind() != FieldKind::Struct || program.kind() != FieldKind::Struct ||
      out.size() != size_t(file.fieldCount()))
  {
    return false;
  }
  if (file.fieldCount() == 0) {
    return true;
  }
  /* Own names: of a repeated name, the last field ranks first. */
  const size_t ownCount = size_t(program.fieldCount());
  Entries own(ownCount);
  if (ownCount && !own.data) {
    return false;
  }
  for (size_t i = 0; i < ownCount; i++) {
    new (&own.data[own.size++]) Entry{program.field(int(i)).name(), ~uint64_t(0) - i, int(i)};
  }
  std::sort(own.data, own.data + own.size, entryLess);

  /* Former names: the first alias given ranks first; one whose field the
   * program lacks is left out. */
  size_t formerCount = 0;
  for (const FieldAlias &a : aliases) {
    formerCount += a.formerly.size();
  }
  Entries former(formerCount);
  if (formerCount && !former.data) {
    return false;
  }
  for (size_t a = 0; a < aliases.size(); a++) {
    const Entry *to = findName(own.data, own.data + own.size, aliases[a].field);
    for (size_t j = 0; to && j < aliases[a].formerly.size(); j++) {
      new (&former.data[former.size++]) Entry{aliases[a].formerly[j], (uint64_t(a) << 32) | j, to->field};
    }
  }
  std::sort(former.data, former.data + former.size, entryLess);

  for (int i = 0; i < file.fieldCount(); i++) {
    const Field f = file.field(i);
    FieldMatch m;
    /* a name that is a program field's own never goes by an alias */
    if (const Entry *e = findName(own.data, own.data + own.size, f.name())) {
      m.field = e->field;
    }
    else if (const Entry *e2 = findName(former.data, former.data + former.size, f.name())) {
      m.field = e2->field;
      m.byAlias = true;
    }
    if (m.field >= 0) {
      const Field p = program.field(m.field);
      m.sameType = sameType(f.type(), p.type());
      m.sameMeta = sameMeta(f, p);
    }
    out[size_t(i)] = m;
  }
  return true;
}

} // namespace litestl::io
