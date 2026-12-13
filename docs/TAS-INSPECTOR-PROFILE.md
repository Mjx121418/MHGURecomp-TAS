# TAS inspector profiles

The bundled [MHGU 1.4.0 profile](../runtime/tas/inspector-default.json)
describes quest data, RNG state, hunters, monsters, part thresholds, and
command tables. Copy it to `tas-inspector.json` beside `mhgurecomp`, or
set `MHGU_TAS_INSPECTOR_PROFILE` to the absolute path of your copy before
starting the frontend. A new game session loads the file. An invalid or
missing override falls back to the bundled profile when its build ID matches.

## Addresses and types

A V2 profile names its `root` structure, which is evaluated at guest address
zero. Each structure defines an ordered array of fields. A field's storage
address is the structure's address plus the field's `offset`. The offset
defaults to zero. Offsets and strides accept nonnegative 32-bit JSON integers
or hexadecimal strings such as `"0x1428"`.

```json
{
  "version": 2,
  "main_build_id": "fb08f1d20fd1204fe7070672777f869b00000000000000000000000000000000",
  "root": "Session",
  "types": {
    "Session": {
      "fields": [
        {"id": "quest", "offset": "0x01a8ad90", "type": {"pointer": "Quest"}},
        {"id": "monsters", "offset": "0x01a51fe0", "type": {
          "pointer": {"list": {"offset": "0x1c", "stride": 4, "count": 10,
                              "element": {"pointer": "Monster"}}}
        }, "view": {"label": "Monsters", "layout": "section"}}
      ]
    },
    "Quest": {
      "fields": [
        {"id": "number", "offset": "0xe0", "type": "u32", "view": {"label": "Quest number"}}
      ]
    },
    "Monster": {
      "view": {"label": "Monster {slot}", "layout": "section"},
      "fields": [
        {"id": "vtable", "type": "u32", "view": {"layout": "hidden"}},
        {"id": "work", "offset": "0x1428", "type": {"pointer": "MonsterWork"}}
      ],
      "when": {"all": [{"ref": "vtable", "ge": 2097152}, {"ref": "vtable", "lt": 37748736}]}
    },
    "MonsterWork": {
      "fields": [
        {"id": "hp", "offset": "0x370", "type": "u32", "view": {"label": "HP", "delta": true}}
      ]
    }
  }
}
```

| Type | Addressing and value |
| --- | --- |
| `"u8"`, `"i8"`, `"u16"`, `"i16"`, `"u32"`, `"i32"`, `"f32"` | Read an integer or IEEE-754 float at the storage address in little-endian order. An optional field `mask` on an unsigned type produces a boolean. |
| `"Name"` with a `fields` definition | Evaluate the named structure inline at the storage address. Each field requires `id` and `type`. |
| `"Name"` with a `scalar` definition | Read the specified primitive type and use the named type's optional `view` as its default presentation. |
| `{"pointer": T}` | Read a little-endian 32-bit pointer and evaluate `T` at the resulting guest address. A null or unaligned target is unavailable. |
| `{"list": {"element": T, "stride": n, "count": m}}` | Evaluate `T` at `base + offset + index * stride`. The list offset defaults to zero. Each input slot has a corresponding output slot, including null entries. |

A list can use a dynamic count such as
`"count": {"ref": "@CommandTable.count", "max": 48}`. The list is
unavailable if the count is missing, nonintegral, negative, or above the
maximum. A root list can declare `"track": "hunter"` or
`"track": "monster"` to use the runtime's actor lifetime tracking. Each
role can occur once and must be a fixed list of pointers to structures.
The lifetime uses the guest address, the `vtable` field, and an optional
additional `identity` reference such as `work.network_id`. The bundled
lists have four hunter slots and ten enemy slots.

## Rules

An optional `when` object on a structure runs in that structure's context.
A field's `when` runs in its containing structure. Use `eq`, `ne`, or `in`
with numeric or boolean operands and `lt`, `le`, `gt`, or `ge` with
numeric operands. Use `{"ref": "..."}` to compare two fields. Combine conditions with
`{"all": [...]}` or `{"any": [...]}`. Missing operands make a comparison
false. A field rule controls presentation while the value remains available
to other rules that read it.

- `field` and `field.child` start in the current structure.
- `$root.quest.control.local_slot` starts from the root.
- `@Hunter.command_flags.$index` finds the nearest `Hunter` ancestor and
  reads the flag at the current list index. A list path can also use a
  literal index, such as `command_flags.0`.
- `$address` reads the current structure's guest address.
  `$index` reads its nearest list index. `@Hunter.$index` reads the hunter's
  slot even when called from one of its command entries.

The bundled profile uses these rules to check melee ownership, gate combat
on the local hunter, mark latched command entries, and hide inactive effects.

## Presentation

Structures, named scalars, lists, and fields can supply a `view`. Field
values override the corresponding type defaults.

- `layout` is `stack` (default), `inline`, `section`, or `hidden`.
  A stack displays children on separate rows. An inline view joins them with
  `separator` (a space by default). A section is a dropdown and uses
  `open` as its initial state. Hidden values can still supply conditions
  or frontend calculations.
- `label`, `prefix`, `suffix`, and optional literal `text` set the
  display text. `label` and `text` can use `{index}` for a zero-based
  list index and `{slot}` for a one-based slot. `empty` supplies text for
  a present container with no visible children.
- `precision` sets 0–6 decimal places for floats. `format: "hex32"`
  prints an unsigned word as eight hexadecimal digits. Lists can set
  precision or format for their scalar elements.
- `delta: true` adds the change from the previous displayed checkpoint.
  For tracked actors, it requires the same slot and lifetime. A restore
  clears the previous frontend sample.

For example, the bundled `Part` structure displays Flinch, Cycles, and
Sever inline with ` · ` between them. The part list gives each part its
own row. The Sever field's rule hides zero or negative values.

RNG draw counts, applied input, and the keyboard prompt are runtime telemetry.
TAS Studio calculates XZ distance, movement, and action transitions from
the typed actor samples.

## Validation and compatibility

The runtime checks all 32 bytes of the main NSO build ID. Profile, type, and
field keys are validated on load. IDs consist of ASCII letters, digits, and
underscores, start with a letter, and have at most 31 characters. The parser
allows up to 64 KiB and 8,192 tokens. V2 permits up to 128 compiled types
and 512 fields, with at most 64 slots per list. It rejects cycles made solely
of inline types. A repeated type and address through a pointer chain is
unavailable, as are overflowing addresses, unmapped reads, and nonfinite
floats. Evaluation has depth, read, node, and output bounds per checkpoint.

The runtime still accepts V1 profiles that define `groups` scoped to
`hunter`, `monster`, or `large_monster`. In V1, the runtime supplies
`actor`, group `bases` follow named `pointer_at` steps from it, and
`fields` and `rows` describe scalar values and optional maxima. V2 is
supported by the updated frontends and is the bundled default. Replay
verification uses its fixed trace schema across both profile versions.
