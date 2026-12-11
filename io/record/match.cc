#include "../record_value.h"

#include <cstring>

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

/* The last program field with this name, or -1. */
static int byName(FieldType program, std::string_view name)
{
  for (int i = program.fieldCount() - 1; i >= 0; i--) {
    if (program.field(i).name() == name) {
      return i;
    }
  }
  return -1;
}

bool matchFields(FieldType file, FieldType program, util::span<const FieldAlias> aliases, util::span<FieldMatch> out)
{
  if (file.kind() != FieldKind::Struct || program.kind() != FieldKind::Struct ||
      out.size() != size_t(file.fieldCount()))
  {
    return false;
  }
  for (int i = 0; i < file.fieldCount(); i++) {
    const Field f = file.field(i);
    FieldMatch m;
    m.field = byName(program, f.name());
    /* a name that is a program field's own never goes by an alias */
    for (size_t a = 0; m.field < 0 && a < aliases.size(); a++) {
      for (const std::string_view &former : aliases[a].formerly) {
        if (former == f.name()) {
          m.field = byName(program, aliases[a].field);
          m.byAlias = m.field >= 0;
          break;
        }
      }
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
