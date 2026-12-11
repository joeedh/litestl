# Record serialization (`io/record.h`, `io/record_value.h`)

<!-- toc -->

- [What it is for](#what-it-is-for)
- [Types and records](#types-and-records)
- [The byte format](#the-byte-format)
- [Reading and writing](#reading-and-writing)
- [Forward compatibility](#forward-compatibility)
- [The generic tree](#the-generic-tree)
- [Matching a file's fields to a program's](#matching-a-files-fields-to-a-programs)
- [Limits and hostile input](#limits-and-hostile-input)
- [Example: a client that keeps fields it doesn't know](#example-a-client-that-keeps-fields-it-doesnt-know)
<!-- auto-generated with markdown-toc! regenerate with ${SCRIPT_NAME} -->

<!-- tocstop -->

## What it is for

A program saves data together with a description of its shape (a *record
type*, or schema). Later the same program, a newer or older build of it, or a
tool that has never seen the type reads the data back by that description.

Use it when data must outlive the code that wrote it:

- A newer build renamed, added or removed fields.
- An older build must load a file from a newer one, and write it back without
  losing what it didn't understand.
- A tool must show or migrate data with no C++ type for it.

Use `io/bytes.h` or `io/binfile.h` instead for fixed formats that only one
build reads. `BinFile` writes primitive values and a file header and nothing
else; it once had a schema layer of its own, which was removed, so a format
that needs a description uses records.

## Types and records

- **A record type** (`RecordType`) is a name and an ordered list of fields.
  - A field is a name, a field type, and `meta`: bytes of the client's that
    litestl keeps and never reads. coredcc puts a property's definition there.
  - The field types are `Bool`, the integers `I8` to `U64`, `F32`, `F64`,
    `String`, `Bytes`, `Array` (fixed or variable count, items optionally
    absent), `Struct` (fields inline), `Ref`, `Enum` and `Flags`.
  - A type is self-contained: a `Struct` holds its fields inline and names no
    other type. So its bytes can be copied between files unchanged.
  - Two types are the same type when their bytes are equal.
  - A type may hold a field name twice.
- **A record** is one value of a type: a presence bit per field, then the
  present fields in order. It holds no names or tags.
- **A `Ref`** takes no bytes. The n-th `Ref` of a record is row n of a table
  the client keeps beside the record (of blocks, say). Because a record holds
  no indices, a field's bytes can move to another record with its rows.

Build a type with `TypeBuilder`, or read one with `RecordType::read`. A type is
one immutable block that copies share, so copying a type allocates nothing.

## The byte format

`io/record.h`'s file comment is the specification. In short:

- Integers of lengths and counts are minimal LEB128. Scalars are fixed-width
  little-endian.
- One value has one byte form, so equal bytes mean equal values. The one
  exception is `Flags`' unnamed bits, which are the client's to keep canonical.
- A type's bytes are a format byte, a name, and the fields, each with its
  name, meta and field type.
- A record's bytes are presence bits and then values. An array has a count
  (unless fixed) and, when its items can be absent, presence bits of its own.

## Reading and writing

- `RecordWriter` writes one record into a `RecordSink`, which can refuse
  (`VectorSink` has a size limit).
  - The present fields are given up front, because presence comes first in
    the bytes.
  - Then each present field is written in order, with the call of its kind.
  - `beginStruct` and `beginArray` open a nested level.
- `RecordReader` reads one record from a span.
  - `next()` moves to the next present field, and the `read*` calls read it.
  - `skip()` passes over the field and answers its bytes, its `Ref` count and
    its first `Ref`'s ordinal.
  - A failure is sticky and carries a message. After one, every call answers
    zero.
- `RecordWriter::raw` writes a field from the bytes a skip answered. It checks
  them against the field's type and `Ref` count first.

## Forward compatibility

- Tags 1 to 18 (`Bool` to `Flags`, up to `kLastBaseTag`) are this version's
  field types. Every type added later (a tag from 19 to 0xEF) carries
  its lengths:
  - in a type's bytes, its tag and a length-prefixed body;
  - in a record, a length, a `Ref` count and the bytes.
- So a reader of this version can handle a field of a type it doesn't know: it
  sees `FieldKind::Unknown`, skips it, keeps the bytes and the `Ref` count,
  and writes them back with `raw`. This works anywhere: alone, as an array's
  item, inside a `Struct`, or as an item that can be absent.
- **Tags 0xF0 to 0xFF are reserved for clients** (`kFirstClientTag` to
  `kLastClientTag`). litestl will never give a field type one of them. A client
  writes a type of its own under one with `TypeBuilder::unknown(tag, body)` and
  writes its values with `RecordWriter::raw`; every litestl reader, of any
  version, reads it as above: `FieldKind::Unknown`, skipped, kept and written
  back. What the body and the value hold is the client's. coredcc uses 0xFE.
- A kept field's type travels with it. `TypeBuilder::type(FieldType)` copies a
  field type's bytes into a new type, so the client can write a type that
  holds the kept fields beside its own.

## The generic tree

`io::Value` holds any record, read by its type alone (`readValue`), and writes
it back (`writeValue`). The round trip is exact, including:

- absent fields and items;
- `Enum` values with no item, and `Flags`' unnamed bits;
- NaN payloads;
- values of unknown types, which the tree keeps as their bytes and `Ref` count.

`readElement` and `writeElement` do the same for one element, so a client can
read some fields itself and the rest into the tree.

**Refs in the tree.** A `Ref` value holds an ordinal: as read, its row in the
record's table. `writeValue` calls `onRef(first, count)` in the order the new
record holds its `Ref`s. A client that added, removed or moved `Ref`s builds
the new table from those calls: for each call, append the rows that the old
ordinals `first .. first + count - 1` name.

- An ordinal is the client's own handle: `writeValue` passes it through
  without reading it.
- A `Ref` the client adds needs a handle that names no old row. Use handles
  from `kNewRefHandle` (2^32) up: a record holds at most 2^32 - 1 `Ref`s, so
  no old row is that high.
- `onRef` is called as each element is written, before the record is
  finished. When `writeValue` fails, the table built so far is partial: throw
  it away.

**Values the tree refuses.** The members of a `Value` are public, but
`writeValue` refuses a value that no read could have made, so a tree it
accepts reads back equal:

- `bits` out of range for `Bool`, an integer kind or `F32`;
- an `Enum` item or a `Flags` bit past the type's items;
- a fixed array with another count, or an absent item where items can't be
  absent.

`setInt` and `setUInt` refuse a kind outside their family (`I8` to `I64`, `U8`
to `U64`) and a value that doesn't fit the kind: they answer false and leave
the value absent.

## Matching a file's fields to a program's

`matchFields(file, program, aliases, out)` answers, for each field of the
file's type, which field of the program's type takes it:

1. The program field of the same name. When the program holds the name twice,
   the last of them.
2. Else, a program field whose aliases list the name among its former names.
   Aliases are tried in the order given. A name that is some program field's
   own name never goes by an alias.
3. Else none (`field` is -1).

The answer depends only on the name, so two file fields with one name get the
same answer, and the client chooses between them. Two file fields with
different names can also get one answer. If the file has both `rough` and
`roughness`, and the program's `roughness` lists `rough` as a former name,
both map to `roughness`, and only the second has `byAlias` false. The example
below prefers the field matched by its own name.

The program's names and former names are indexed once, sorted. So a file type
with many fields costs time linear in its fields, times the log of the
program's. A file type is input, and it can hold a few hundred thousand
fields with long names.

Each answer also says whether the two field types are the same (`sameType`:
their bytes are equal, so the value can be copied as is) and whether their
meta is equal (`sameMeta`). When the types differ, the client coerces the
value itself. matchFields doesn't decide whether it can.

Nested `Struct`s aren't matched for you. Call `matchFields` on the two fields'
types, with whatever aliases that level has.

For whole types, `RecordType`'s `==` compares bytes. It answers at once for
two copies of one type. That is the fast path for a file whose type is the
program's own.

## Limits and hostile input

| Limit | Value |
|---|---|
| type nesting | `kMaxTypeDepth` = 32 |
| a name | 1 to 1,024 bytes |
| a field's meta | 64 KiB |
| `Flags` items | 64 |
| an array's count | below 2^31 |
| a record's `Ref`s | below 2^32 |
| a type's bytes | 256 MiB |

- No count is trusted past the bytes that remain: an array count is at most
  the bytes left, or eight times them when its items can be absent.
- An array item type that could take no bytes is refused when the type is
  read: a bare `Ref`, an empty `Struct`, or a fixed array of 0.
- `RecordType::read` and `readValue` charge every allocation to the client's
  `ChargeFn` before making it, then allocate with `alloc::tryAlloc`.
- `readValue` charges the payload only:
  - `n * sizeof(Value)` for a list of n values;
  - the length of a `String`, `Bytes` or kept element.

  The allocator's header and malloc's own overhead, some tens of bytes per
  allocation, aren't charged. So for many small allocations the memory used
  can approach twice the budget.
- The most one input byte can be charged is about 650 bytes on a 64-bit build.
  An array whose items are `Struct`s of 8 fields, every field absent, takes one
  byte per item and is charged `9 * sizeof(Value)` for it. Set the budget with
  that in mind.
- `writeValue` allocates the presence of each level with `alloc::tryAlloc`
  too, so a huge tree fails with "out of memory" instead of aborting.
- Nothing on an input path aborts, asserts or throws.
- `RecordReader` itself allocates nothing.

## Example: a client that keeps fields it doesn't know

A program's material has `roughness` (renamed from `rough`) and `color`. It
reads a file's material by the file's type, and keeps every field it doesn't
take, with its rows, so that saving writes them back.

```cpp
struct Kept {
  std::string_view name;
  FieldType type;   // a view into the file's type: keep the RecordType alive
  Skipped value;    // the bytes and the Refs
};

void load(const RecordType &file, const RecordType &mine, util::span<const uint8_t> bytes,
          Material &m, util::Vector<Kept> &kept)
{
  static const std::string_view formerly[] = {"rough"};
  const FieldAlias aliases[] = {{"roughness", formerly}};
  util::Vector<FieldMatch> match;
  match.resize(file.fieldCount());
  matchFields(file, mine, aliases, match);

  // Several file fields can map to one of mine ("rough" and "roughness").
  // Take the one matched by its own name if there is one, else the first;
  // keep the others as unknown fields.
  util::Vector<bool> byOwnName, taken;
  for (int i = 0; i < mine.fieldCount(); i++) {
    byOwnName.append(false);
    taken.append(false);
  }
  for (const FieldMatch &fm : match) {
    if (fm.field >= 0 && !fm.byAlias) {
      byOwnName[fm.field] = true;
    }
  }

  RecordReader r(file, bytes);
  while (r.next()) {
    const FieldMatch &fm = match[r.index()];
    const bool takes = fm.field >= 0 && !taken[fm.field] && !(fm.byAlias && byOwnName[fm.field]);
    if (takes) {
      taken[fm.field] = true;
    }
    const std::string_view to = takes ? mine.field(fm.field).name() : "";
    if (to == "roughness" && r.type().kind() == FieldKind::F64) {
      m.roughness = r.readF64();
    }
    else if (to == "color" && fm.sameType) {
      readColor(r, m.color);
    }
    else {
      const Skipped s = r.skip();
      kept.append({r.field().name(), r.type(), s});
    }
  }
  if (!r.finish()) {
    report(r.error());
  }
}
```

Saving writes a type of the kept fields and then the program's own, as
`TypeBuilder::type` copies them. The kept fields go back with
`RecordWriter::raw(value.bytes, value.refs)`, and their rows `firstRef ..`
are copied into the new record's table in the same order.
