#pragma once

/* Compile-time attribute schemas.
 *
 * An attribute definition binds a name (string literal), a column type,
 * flags and a default once, as a type:
 *
 *   using Pos  = attr::AttrDef<"pos", attr::Column<math::double3>>;
 *   struct Next : attr::AttrDef<".c.next", attr::Column<uint32_t>, attr::ColumnFlags::Topo> {
 *     static uint32_t default_value() { return 0xffffffffu; }   // custom default
 *   };
 *   using CoedgeSchema = attr::Schema<Next, ...>;
 *
 * A TypedGroup<Schema> registers the schema's attributes as the group's
 * builtin columns, in order, and resolves them by name at compile time:
 *
 *   attr::TypedGroup<VertexSchema> verts;
 *   verts.get<"pos">().set(i, p);   // Column<double3>&; no slot indices
 *
 * Errors hoisted to compile time: unknown names, duplicate names in a
 * schema, non-column types, and using a column as the wrong type. Optional
 * (non-builtin) attributes reuse the same definitions through
 * attr::ensure<Def>(group) / attr::find<Def>(group), so a name is never
 * spelled apart from its type. AttrFamily (below) does the same for
 * attributes whose instance name is only known at run time. */

#include <array>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <tuple>
#include <type_traits>

#include "group.h"
#include "../util/sort.h"
#include "../util/string.h"
#include "../util/vector.h"

namespace litestl::attr {

template <util::StrLiteral Name, typename Col, ColumnFlags Flags = ColumnFlags::None> struct AttrDef {
  using column_type = Col;
  using value_type = typename Col::value_type;
  static constexpr std::string_view name = Name.sv();
  static constexpr ColumnFlags flags = Flags;
  /** Shadow in a derived struct to give a non-zero default. */
  static value_type default_value()
  {
    return value_type{};
  }
};

template <typename D>
concept AttrDefinition = requires {
  typename D::column_type;
  typename D::value_type;
  { D::name } -> std::convertible_to<std::string_view>;
  { D::flags } -> std::convertible_to<ColumnFlags>;
  { D::default_value() } -> std::convertible_to<typename D::value_type>;
} && std::is_base_of_v<ColumnBase, typename D::column_type>;

namespace detail {
template <typename...> constexpr bool always_false = false;
template <auto...> constexpr bool always_false_v = false;
} // namespace detail

template <AttrDefinition... Defs> struct Schema {
  static constexpr size_t size = sizeof...(Defs);
  static constexpr size_t npos = size_t(-1);
  static constexpr std::array<std::string_view, size> names = {Defs::name...};

  static constexpr size_t index_of(std::string_view n)
  {
    for (size_t i = 0; i < size; i++) {
      if (names[i] == n) {
        return i;
      }
    }
    return npos;
  }

  template <typename D> static constexpr size_t index_of_def()
  {
    size_t i = 0, found = npos;
    ((std::is_same_v<D, Defs> ? (found = (found == npos ? i : found), ++i) : ++i), ...);
    return found;
  }

  static constexpr bool unique_names()
  {
    for (size_t i = 0; i < size; i++) {
      for (size_t j = i + 1; j < size; j++) {
        if (names[i] == names[j]) {
          return false;
        }
      }
    }
    return true;
  }
  static_assert(unique_names(), "attr::Schema: duplicate attribute names");

  template <size_t I> using def_at = std::tuple_element_t<I, std::tuple<Defs...>>;

  /** A schema with more attributes appended (e.g. a domain plus user builtins). */
  template <AttrDefinition... More> using extend = Schema<Defs..., More...>;

  /** Adds every attribute as a builtin column, in schema order. The group
   * must not have dynamic columns yet. */
  static void register_into(AttrGroup &g)
  {
    (register_one<Defs>(g), ...);
  }

private:
  template <typename D> static void register_one(AttrGroup &g)
  {
    if (!g.template add_builtin<typename D::column_type>(D::name, D::default_value(), D::flags)) {
      fprintf(stderr, "attr::Schema: cannot register builtin \"%.*s\"\n", int(D::name.size()), D::name.data());
      abort();
    }
  }
};

/** An AttrGroup whose builtin columns are given by a compile-time Schema. */
template <typename S> class TypedGroup {
public:
  using schema = S;

  explicit TypedGroup(int page_shift = kDefaultPageShift) : g_(page_shift)
  {
    S::register_into(g_);
  }

  /** The column of the attribute named N (compile error if N isn't in S). */
  template <util::StrLiteral N> auto &get()
  {
    constexpr size_t i = S::index_of(N.sv());
    if constexpr (i == S::npos) {
      static_assert(detail::always_false_v<N>, "attr::TypedGroup::get: no attribute named this in the schema");
      return g_; /* unreachable */
    }
    else {
      using D = typename S::template def_at<i>;
      return g_.template builtin<typename D::column_type>(uint32_t(i));
    }
  }
  template <util::StrLiteral N> const auto &get() const
  {
    return const_cast<TypedGroup *>(this)->template get<N>();
  }

  /** The column of definition D (compile error if D isn't in S). */
  template <AttrDefinition D> typename D::column_type &get()
  {
    constexpr size_t i = S::template index_of_def<D>();
    static_assert(i != S::npos, "attr::TypedGroup::get: this attribute definition is not in the schema");
    return g_.template builtin<typename D::column_type>(uint32_t(i));
  }
  template <AttrDefinition D> const typename D::column_type &get() const
  {
    return const_cast<TypedGroup *>(this)->template get<D>();
  }

  /** Slot index of a named attribute, for code that needs it (MixContext,
   * claimed_slots); a compile-time constant. */
  template <util::StrLiteral N> static constexpr uint32_t slot()
  {
    constexpr size_t i = S::index_of(N.sv());
    static_assert(i != S::npos, "attr::TypedGroup::slot: no attribute named this in the schema");
    return uint32_t(i);
  }

  AttrGroup &group()
  {
    return g_;
  }
  const AttrGroup &group() const
  {
    return g_;
  }
  uint32_t size() const
  {
    return g_.size();
  }
  void resize(uint32_t n)
  {
    g_.resize(n);
  }

private:
  AttrGroup g_;
};

/** Optional (dynamic) attribute by definition: creates it with the
 * definition's default and flags, or returns null on a conflicting column. */
template <AttrDefinition D> typename D::column_type *ensure(AttrGroup &g)
{
  return g.template ensure<typename D::column_type>(D::name, D::default_value(), D::flags);
}

template <AttrDefinition D> typename D::column_type *find(AttrGroup &g)
{
  return g.template find<typename D::column_type>(D::name);
}

template <AttrDefinition D> const typename D::column_type *find(const AttrGroup &g)
{
  return const_cast<AttrGroup &>(g).template find<typename D::column_type>(D::name);
}

/* Attribute families: run-time named instances of a compile-time role set.
 *
 * A family binds a namespace and a fixed set of roles (name, column type,
 * flags, default, an optional host tag) at compile time. Only the instance
 * name is known at run time, e.g. a UV layout "main" or an imported
 * "UVMap.001":
 *
 *   using UvFamily = attr::AttrFamily<"uv",
 *       attr::Role<"coord", attr::Column<math::float2>, Coedge>,
 *       attr::Role<"seam",  attr::BoolColumn,           Edge>>;
 *   auto *uv = UvFamily::ensure<"coord">(coedges, "main");   // column "uv.main.coord"
 *
 * Columns are named <family>.<encoded instance>.<role>. The instance is
 * escaped (encode/decode), so any byte string except the empty one is a
 * valid instance name and every column name splits into exactly three parts.
 * A misspelled role is a compile error, and the role fixes the column type. */


/** One role of an AttrFamily. @p Tag is not interpreted by litestl: a host
 * can use it to say which domain (group) the role lives on and check it with
 * a static_assert on Family::role<"name">::tag. Shadow default_value() in a
 * derived struct for a non-zero default, as with AttrDef. */
template <util::StrLiteral Name, typename Col, typename Tag = void, ColumnFlags Flags = ColumnFlags::None>
struct Role {
  using column_type = Col;
  using value_type = typename Col::value_type;
  using tag = Tag;
  static constexpr std::string_view name = Name.sv();
  static constexpr ColumnFlags flags = Flags;
  static value_type default_value()
  {
    return value_type{};
  }
};

template <typename R>
concept FamilyRole = AttrDefinition<R> && requires { typename R::tag; };

namespace detail {

/* Bytes an instance name keeps as is; family and role names use only these. */
constexpr bool family_plain_byte(unsigned char c)
{
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

constexpr bool family_plain_name(std::string_view s)
{
  if (s.empty()) {
    return false;
  }
  for (char c : s) {
    if (!family_plain_byte(static_cast<unsigned char>(c))) {
      return false;
    }
  }
  return true;
}

/* Uppercase hex only, so each byte has one escaped form. */
constexpr int family_hex_value(char c)
{
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

inline void family_append(util::string &out, std::string_view s)
{
  for (char c : s) {
    out += c;
  }
}

inline util::string family_encode(std::string_view instance)
{
  static constexpr char hex[] = "0123456789ABCDEF";
  util::string out;
  for (char ch : instance) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (family_plain_byte(c)) {
      out += ch;
    }
    else {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 15];
    }
  }
  return out;
}

inline bool family_decode(std::string_view stored, util::string &out)
{
  if (stored.empty()) {
    return false;
  }
  util::string r;
  for (size_t i = 0; i < stored.size();) {
    const unsigned char c = static_cast<unsigned char>(stored[i]);
    if (family_plain_byte(c)) {
      r += char(c);
      i++;
      continue;
    }
    if (c != '%' || stored.size() - i < 3) {
      return false;
    }
    const int hi = family_hex_value(stored[i + 1]), lo = family_hex_value(stored[i + 2]);
    if (hi < 0 || lo < 0 || family_plain_byte(static_cast<unsigned char>(hi * 16 + lo))) {
      return false;
    }
    r += char(hi * 16 + lo);
    i += 3;
  }
  out = std::move(r);
  return true;
}

/* The middle part of "<family>.<middle>.<role>", or false if @p column is not
 * of that shape (the middle is not checked). */
inline bool family_split(std::string_view column,
                         std::string_view family,
                         std::string_view role,
                         std::string_view &middle)
{
  if (column.size() < family.size() + role.size() + 3 || column.substr(0, family.size()) != family ||
      column[family.size()] != '.' || column.substr(column.size() - role.size()) != role ||
      column[column.size() - role.size() - 1] != '.')
  {
    return false;
  }
  middle = column.substr(family.size() + 1, column.size() - family.size() - role.size() - 2);
  return true;
}

inline bool family_name_less(const util::string &a, const util::string &b)
{
  /* char_traits<char> compares as unsigned char: byte order */
  return std::string_view(a) < std::string_view(b);
}

} // namespace detail

template <util::StrLiteral Family, FamilyRole... Roles> struct AttrFamily {
  static constexpr std::string_view name = Family.sv();
  static constexpr size_t role_count = sizeof...(Roles);
  static constexpr size_t npos = size_t(-1);
  static constexpr std::array<std::string_view, role_count> role_names = {Roles::name...};

  static constexpr size_t index_of(std::string_view role)
  {
    for (size_t i = 0; i < role_count; i++) {
      if (role_names[i] == role) {
        return i;
      }
    }
    return npos;
  }

  static constexpr bool unique_roles()
  {
    for (size_t i = 0; i < role_count; i++) {
      for (size_t j = i + 1; j < role_count; j++) {
        if (role_names[i] == role_names[j]) {
          return false;
        }
      }
    }
    return true;
  }

  static_assert(role_count > 0, "attr::AttrFamily: a family needs at least one role");
  static_assert(detail::family_plain_name(Family.sv()),
                "attr::AttrFamily: family names are non-empty and use only letters, digits and _");
  static_assert((detail::family_plain_name(Roles::name) && ...),
                "attr::AttrFamily: role names are non-empty and use only letters, digits and _");
  static_assert(unique_roles(), "attr::AttrFamily: duplicate role names");

private:
  template <util::StrLiteral R> struct role_lookup {
    static constexpr size_t index = index_of(R.sv());
    static_assert(index != npos, "attr::AttrFamily: no role named this in the family");
    using type = std::tuple_element_t<index == npos ? 0 : index, std::tuple<Roles...>>;
  };

public:
  /** The role definition named R (compile error if the family has none). */
  template <util::StrLiteral R> using role = typename role_lookup<R>::type;
  /** The first role: instances() looks for its columns. */
  using primary_role = std::tuple_element_t<0, std::tuple<Roles...>>;

  /** The stored form of an instance name: letters, digits and _ as is, every
   * other byte as %XX (uppercase hex). */
  static util::string encode(std::string_view instance)
  {
    return detail::family_encode(instance);
  }
  /** Inverse of encode(). False, leaving @p out unchanged, unless @p stored is
   * exactly what encode() gives for some non-empty name. */
  static bool decode(std::string_view stored, util::string &out)
  {
    return detail::family_decode(stored, out);
  }

  /** "<family>.<encoded instance>.<role>"; empty if @p instance is empty. */
  template <util::StrLiteral R> static util::string column_name(std::string_view instance)
  {
    if (instance.empty()) {
      return {};
    }
    util::string out = prefix(instance);
    detail::family_append(out, R.sv());
    return out;
  }
  /** "<family>.<encoded instance>.": every column of the instance starts with it. */
  static util::string prefix(std::string_view instance)
  {
    util::string out;
    detail::family_append(out, name);
    out += '.';
    out += encode(instance);
    out += '.';
    return out;
  }

  /** The role's column for @p instance, created with the role's default and
   * flags if missing. Null if the instance name is empty, or if the name is
   * taken by a column of another type, default or flags (as attr::ensure). */
  template <util::StrLiteral R> static typename role<R>::column_type *ensure(AttrGroup &g, std::string_view instance)
  {
    using D = role<R>;
    if (instance.empty()) {
      return nullptr;
    }
    return g.ensure<typename D::column_type>(column_name<R>(instance), D::default_value(), D::flags);
  }

  /** The role's column for @p instance; null if it is missing or has another
   * column type (as attr::find). */
  template <util::StrLiteral R> static typename role<R>::column_type *find(AttrGroup &g, std::string_view instance)
  {
    if (instance.empty()) {
      return nullptr;
    }
    return g.find<typename role<R>::column_type>(column_name<R>(instance));
  }
  template <util::StrLiteral R>
  static const typename role<R>::column_type *find(const AttrGroup &g, std::string_view instance)
  {
    return find<R>(const_cast<AttrGroup &>(g), instance);
  }

  /** Decoded names of the instances present: those with a column named
   * <family>.<instance>.<primary role> of the primary role's column type,
   * in byte order of the decoded names. Malformed middles are skipped. */
  static util::Vector<util::string> instances(const AttrGroup &g)
  {
    using P = primary_role;
    util::Vector<util::string> out;
    for (uint32_t i = 0; i < g.column_count(); i++) {
      std::string_view middle;
      util::string inst;
      if (detail::family_split(g.name(i), name, P::name, middle) &&
          &g.column(i).type() == &P::column_type::static_type() && decode(middle, inst))
      {
        out.append(std::move(inst));
      }
    }
    /* names are unique in a group and decoding is injective: no ties */
    util::sort_unique_keys(util::span<util::string>(out.data(), out.size()), detail::family_name_less);
    return out;
  }

  /** Names of every column under prefix(instance), whatever its role or type,
   * in byte order. Empty for an empty instance name. */
  static util::Vector<util::string> instance_columns(const AttrGroup &g, std::string_view instance)
  {
    util::Vector<util::string> out;
    if (instance.empty()) {
      return out;
    }
    const util::string p = prefix(instance);
    for (uint32_t i = 0; i < g.column_count(); i++) {
      if (g.name(i).starts_with(std::string_view(p))) {
        util::string n;
        detail::family_append(n, g.name(i));
        out.append(std::move(n));
      }
    }
    util::sort_unique_keys(util::span<util::string>(out.data(), out.size()), detail::family_name_less);
    return out;
  }

  /** Removes every dynamic column of instance_columns(g, instance); builtins
   * are kept. Returns the number removed. */
  static uint32_t remove_instance(AttrGroup &g, std::string_view instance)
  {
    uint32_t n = 0;
    for (const util::string &c : instance_columns(g, instance)) {
      n += g.remove(c) ? 1 : 0;
    }
    return n;
  }
};

} // namespace litestl::attr
