# Repository format, version 1

This is the normative byte-format reference for independent Publisher and
launcher implementations. It defines public repository paths, identities,
documents, and validation. Read it with the [repository specification](
repository-specification.md), which defines authoring, resolution, transport,
and installation workflows. An implementation does not need Publisher source
code to interpret this format.

A **must** states a conformance requirement. A **may** permits a choice that
does not alter the meaning of the repository. Sizes count octets, called bytes below.
Limits are inclusive. Enforce byte limits during receipt and expansion, and
validate counts before allocating their corresponding output collections.

## 1. Roots and exact addresses

There are two independent kinds of configured root:

- A **file repository** stores version descriptors and content objects.
- A **release collection** stores immutable named snapshots and mutable
  channels.

Their names need not be `files` and `releases`; those are the workspace's local
output directory names. A consumer receives root locations through its own
configuration, optionally through a launcher index (section 11). A release or
file-version document contains no provider location or parent root. An unpacked
file repository serves individual metadata and object files; a packed file
repository serves a catalog and immutable HOGG packs. No directory listing or
public history database is required.

Append these relative paths to the corresponding root:

| Root | Relative path | Meaning |
| --- | --- | --- |
| Unpacked file | `versions/KEY.json` | Deferred file-version metadata |
| Unpacked file | `objects/SHA256` | Exact stored payload or cached-header bytes |
| Packed file | `catalog.json` | Exact version and object locations |
| Packed file | `packs/SHA256.hogg` | Immutable HOGG bytes |
| Release | `snapshots/NAME.json` | Complete named release |
| Release | `channels/NAME.json` | Channel's current release name |

`KEY` is the complete 128-character file identifier from section 4. `SHA256`
is the checksum of the exact object bytes, written as 64 lowercase hexadecimal
ASCII digits. `NAME` follows the identifier grammar in section 3.
The complete file identifier is the metadata basename before `.json`; object
filenames are raw-byte digests. Lowercase spelling retains portable addressing
on case-insensitive filesystems.

A canonical name identifies a logical file. Its selected version is the pair of
SHA256 digests defined in section 4. Metadata binds the name, actual encoding,
stored payload, sizes, logical checksums, and optional cached header.
Equal payload or header bytes share one object path across names and versions.
Archive placement belongs to the release and does not enter version identity.

This is the initial public format. Reject incompatible development schemas,
including obsolete file-version descriptors, rather than migrating or guessing
their meaning. Packed and unpacked repositories use exactly the same canonical
version metadata and identities.

## 2. JSON and numeric conventions

Documents use UTF-8 JSON as defined by [RFC 8259](
https://www.rfc-editor.org/rfc/rfc8259.html). The following restrictions remove
parser-dependent interpretations:

- The entire JSON text must be one object. Reject trailing non-whitespace data,
  a byte-order mark, comments, trailing commas, NaN, and infinities.
- Each object must contain exactly its schema's listed fields, once each.
  Missing, duplicate, and unknown members are errors, including duplicates
  expressed with different JSON escapes for the same decoded member name.
- Strings must decode to Unicode scalar values, encoded as valid UTF-8. Reject
  malformed/overlong UTF-8, unpaired surrogates, and embedded U+0000, including
  escaped `\u0000`. Apply field-specific restrictions after decoding.
- Do not coerce a JSON boolean, string, null, fraction, or exponent-form number
  to an integer. `uint64` means an integer from 0 through
  18,446,744,073,709,551,615.
  `int64` means -9,223,372,036,854,775,808 through 9,223,372,036,854,775,807.
  Implementations must preserve these integers exactly rather than route them
  through an IEEE-754 double.
- A schema string is an exact, case-sensitive identifier. Reject an unsupported
  schema rather than guessing its meaning or treating it as missing data.

File metadata additionally requires the exact JSON encoding in section 4.
Release and channel readers accept otherwise valid JSON whitespace, object
member order, and equivalent string escapes. Array interpretation is defined
per schema; object order never changes a release's meaning.

## 3. Names, identifiers, and ordering

### Canonical logical names and archive paths

A canonical name is a relative, slash-separated UTF-8 path. Authoring input
normalization replaces `\` with `/` and folds only ASCII `A` through `Z` to
`a` through `z`. No other Unicode case folding or normalization occurs. On the
wire, a name must already equal this normalized spelling; a reader must reject
an uppercase ASCII or backslash variant instead of silently renaming it.

After normalization, a name must satisfy all of these rules:

- It is nonempty and at most 1,024 UTF-8 bytes long.
- Every component is nonempty and at most 255 UTF-8 bytes long. Consequently,
  leading/trailing slashes and repeated separators are invalid.
- No component ends with an ASCII period or space. In particular, `.` and `..`
  components are invalid; they must not be resolved or collapsed.
- It contains none of U+0000 through U+001F, U+007F, or the ASCII characters
  `< > : " | ? *`.
- No component has a reserved device stem. Take the component before its first
  period, trim any ASCII spaces at the end of that stem, and reject `con`,
  `prn`, `aux`, `nul`, `com1` through `com9`, and `lpt1` through `lpt9`.

For example, `Textures\Fancy.texture` normalizes to
`textures/fancy.texture`. The following names are invalid:

```text
/absolute
../escape
textures//new.texture
textures/./new.texture
textures/new.
con.txt
con .txt
c:game.exe
```

An archive destination follows the same canonical-name rules and ends with the
literal suffix `.hogg`. It is relative to the installation root. An asset's
logical name is its entry name within its selected archive; do not prepend
or remove the archive destination from that name.

These are protocol rules, not a claim that every native filesystem has exactly
these restrictions. A launcher must also detect collisions or names that its
actual filesystem cannot represent before writing. It must not turn two
protocol names into the same native destination by Unicode normalization or
platform-specific case folding.

### Release and channel identifiers

Release names and channel names use this ASCII grammar:

```text
[a-z0-9][a-z0-9_-]{0,63}
```

Also reject the reserved device names listed above. No period, slash, leading
hyphen/underscore, uppercase letter, or Unicode character is allowed. Readers
must not normalize identifiers. A release document's `name` must equal the
identifier requested through `snapshots/NAME.json`.

### Sorting

Whenever this format requires sorting, compare the canonical UTF-8 byte strings
lexicographically as unsigned bytes, with a shorter prefix sorting first. Do
not use a locale-aware, case-insensitive, or natural-number comparator. Each
file-selection array sorts by complete fingerprint; archive keys sort by path.
Run arguments retain their original order and are never sorted.

## 4. File identifiers and canonical metadata

### Two SHA256 digests

A file identifier is exactly 128 lowercase hexadecimal ASCII characters:

```text
hex(SHA256(canonical_name_utf8)) || hex(SHA256(canonical_metadata_bytes))
```

`||` means concatenation, with no separator, prefix, terminator, or format byte.
The first digest hashes the canonical name's literal UTF-8 bytes, without a
length or terminator. The second hashes the complete canonical file-version
JSON document from section 5, including its final LF. The schema field supplies
format identification within those authenticated metadata bytes. A reader must
reject uppercase, nonhexadecimal characters, and any length other than 128.

The fixed 64-byte value consists only of the two raw digests in that order.
Serialize hexadecimal explicitly; native C struct padding is never hashed.
The identifier reveals a name checksum and a metadata checksum, but contains no
kind, encoding, size, payload address, or header recipe. A release can validate
the name binding without resolving metadata. It must defer metadata integrity,
object lookup, and content verification until those resources
are explicitly needed. Ordinary publication does not need a metadata cache or
proof that any remote resource exists.

There is no separate cached-header fingerprint. Header bytes are addressed by
SHA256 of their raw bytes; their checksum, size, and concrete capture recipe
are authenticated inside the file metadata. A recipe change distinguishes file
versions even when its extracted bytes are equal. Header-only changes therefore
also distinguish file versions without duplicating the stored payload object.

### Canonical JSON metadata

File metadata is the input to version identity. A metadata writer must:

1. Write exactly the fields and nested fields in section 5, in the listed order.
2. Write compact JSON without insignificant whitespace.
3. Emit null as `null` and integers in minimal decimal notation, with no leading
   zeros, plus signs, negative zero, fractions, or exponents.
4. Enclose strings in double quotes. Encode `"` as `\"` and `\` as `\\`.
   Encode backspace, tab, LF, form feed, and CR as `\b`, `\t`, `\n`, `\f`, and
   `\r`. Encode other U+0000 through U+001F as `\u00XX`, with uppercase
   hexadecimal digits. Field validation still applies.
5. Leave `/` and all other Unicode scalars literal in UTF-8. Do not apply Unicode
   normalization, optional Unicode escapes, or HTML escaping.
6. Append one LF byte after the closing `}`. Add no BOM, CR, NUL, or other bytes.

A reader must reject noncanonical metadata even when it parses to equivalent
values. This schema-specific JSON encoding is not the JSON Canonicalization
Scheme in [RFC 8785](https://www.rfc-editor.org/rfc/rfc8785.html).

The checksum domains are:

| Checksum | Exact bytes hashed |
| --- | --- |
| Identifier's first half | Canonical UTF-8 logical name |
| Identifier's second half | Complete canonical file metadata, including LF |
| Stored object address | Complete raw stored payload or header bytes |
| Logical MD5 | Complete decoded source payload, including header bytes |
| Logical SHA256 | Complete decoded source payload, including header bytes |

SHA256 means SHA-256 from [FIPS 180-4](
https://csrc.nist.gov/pubs/fips/180-4/upd1/final); MD5 means [RFC 1321](
https://www.rfc-editor.org/rfc/rfc1321.html). JSON digest fields use lowercase
hexadecimal pairs in ordinary digest order: 64 characters for SHA256 and 32 for
MD5. File identifiers concatenate two such SHA256 strings.

Canonical name, stored representation, byte counts, checksums, header bytes and
concrete recipe distinguish versions. Repository locations, install placement,
source bindings, capture
dates and private compression/AUTO policies are outside identity. Equal
canonical metadata always yields the same identifier.

## 5. File-version metadata

The root object has exactly the members in the canonical order below.

| Member | Type | Meaning |
| --- | --- | --- |
| `encoding` | string | `raw` or `zlib` |
| `header` | object or null | Opaque cached header and concrete capture recipe |
| `logical_md5` | digest | MD5 of complete logical bytes |
| `logical_sha256` | digest | SHA256 of complete logical bytes |
| `name` | string | Canonical logical file name |
| `schema` | string | Exactly `publisher.file-version/1` |
| `sha256` | digest | SHA256 of stored payload bytes |
| `size` | uint64 | Logical payload byte count |
| `stored_size` | uint64 | Stored payload byte count |

`header` is null only for recipe NONE. A non-null header has exactly these
members, in this order:

| Member | Type | Meaning |
| --- | --- | --- |
| `recipe` | object | Concrete extraction recipe below |
| `sha256` | digest | SHA256 of the complete raw header bytes |
| `size` | uint64 | Resolved cached-header byte count |

The recipe has exactly `{"mode":"full"}` or `{"mode":"prefix"}`, or the
fields `adjustment`, then `mode`, where mode is `u32le` or `u32be` and adjustment
is an int64. Prefix length is the containing header's resolved size; do not
repeat it. Neither NONE nor AUTO may appear in a non-null recipe.

Recompute both identifier halves and require equality with the requested ID.
A release consumer must also require the metadata name to match the entry.
These checks authenticate all handling metadata before payload acceptance.
No file identifier, metadata path, archive placement, timestamp, or provider
location is embedded in the metadata itself.

### Storage and logical-content invariants

Every metadata record must satisfy these conditions:

- For `raw`, `stored_size == size`; for `zlib`, `0 < stored_size < size`.
- For `raw`, `logical_sha256` must equal `sha256`.
- Header size is at most 16,777,216 bytes and at most logical `size`.
- A non-null zero-size header uses SHA256 of the empty byte string. This differs
  from NONE in version identity but requires no empty-header object transfer.
- A full recipe requires header size equal to logical size.
- Either length-word recipe requires at least four logical source bytes. Its
  adjustment may be any int64; metadata alone cannot establish the derived sum.

### Stored payload encoding

Asset precompression prepares an archive-ready representation so clients can
insert the stored stream into a HOGG without recompressing it. `raw` means the
object bytes are logical payload bytes. `zlib` means one complete [RFC 1950](
https://www.rfc-editor.org/rfc/rfc1950.html) stream using DEFLATE without a preset
dictionary. Full validation rejects truncation, invalid streams or checksums,
trailing bytes, and concatenated streams. It bounds decoded output by `size`
and checks the exact decoded size, logical MD5, and logical SHA256.

The stored object must contain exactly `stored_size` bytes and match `sha256`
before acceptance. These checks apply to the stored bytes after HTTP content
decoding. Ordinary HOGG installation and updates from a trusted release may use
these checks with the validated descriptor and header. See the
[workflow specification](repository-specification.md#24-resolving-a-file-version-and-its-objects)
for when full validation is required. Stored checksums and fingerprints can
differ when compressors choose different stored bytes for the same source.

### Cached headers and recipes

Cached headers are separate raw content objects. They are not bytes to prepend
to or strip from the payload. For HOGG materialization, supply the verified stored
payload, logical metadata, and opaque header separately as specified by the
[workflow specification](repository-specification.md).

Capture extracts from logical offset zero. Full copies all bytes; prefix copies
its declared count; u32le/u32be copies the leading decoded unsigned length plus
the signed adjustment. Require four source bytes for either length-word mode.
Compute the sum without overflow and reject a negative result, one exceeding
logical size, or one above 16,777,216. There is no implicit `+4`.

The recipe records capture handling. A launcher consumes the exact header object
identified by the authenticated metadata and need not reconstruct that recipe.
It may collect a candidate logical prefix during an already-required payload
verification pass or decode just the prefix when installing or updating a
trusted HOGG entry. Reuse the candidate only after the applicable payload
checks pass and its size and SHA256 match the header record. Otherwise
resolve the separate header object normally. Header-only operations and
explicit repository verification use that object directly.

## 6. Complete release manifest

A release has exactly these root members:

| Member | Type | Meaning |
| --- | --- | --- |
| `archives` | object of string arrays | Archive destinations and their complete fingerprint lists |
| `entrypoint` | string or null | Selected loose executable's logical name |
| `loose` | array of strings | Complete fingerprints of loose files |
| `name` | string | Immutable release identifier |
| `run_arguments` | array of strings | Literal ordered executable arguments |
| `schema` | string | Exactly `publisher.release/1` |

Each key in `archives` is a canonical relative `.hogg` destination. Its value
is a list of complete printable file fingerprints. An empty list explicitly
requests an empty archive. `loose` contains fingerprints installed directly
relative to the installation root. No selection repeats a logical name, kind,
archive field, or version object: each file is represented by one string.
Authenticated file metadata supplies logical names when files are materialized.
Placement determines how the launcher installs a version. A loose file contains
the decoded logical payload. A HOGG entry uses the stored payload and its
optional cached header within the destination archive's limits. Every file
version can be placed loose or in an archive.

The release contains the whole desired selection, not changes to an earlier
release. Omission is therefore meaningful. There is no parent, inheritance,
overlay ordering, provider URL, embedded descriptor, or fallback-by-name field.
Changing a channel does not change an existing release manifest.

### Selection rules

Validate the complete manifest without resolving file metadata:

1. All fingerprints and archive keys must meet their individual rules.
2. The name-checksum halves of fingerprints must be unique across all archive
   lists and `loose`, including different versions of the same logical name.
3. `entrypoint` must be null or a canonical logical name whose SHA256 matches
   the name-checksum half of one fingerprint in `loose`. A null entrypoint
   requires an empty `run_arguments` array.
4. Each argument must be valid UTF-8 without U+0000 and at most 65,535 bytes.
   Preserve empty arguments and literal spaces.

Importing, inspecting, comparing, and publishing selections need no file names
or metadata downloads. Fingerprints identify entries; their name-checksum
halves associate versions of the same logical file.

Publication does not check ancestry relationships among logical names or physical
destinations, or overlap between loose-file and archive destinations. A launcher
may discover that a destination cannot be materialized while acquiring or writing
it.

### Writer form and reader tolerance

Writers must emit compact JSON plus one final LF, in the root field order above,
using section 4's string and integer encoding rules. Sort archive keys and sort
each fingerprint list lexicographically. Preserve empty archives and argument
order. The canonical release remains subject to the decoded-document byte limit.

Readers must accept valid releases regardless of insignificant JSON whitespace,
member order, fingerprint order, archive-key order, or equivalent string escapes.
These variations do not alter file-version IDs because release bytes are not used
to calculate those IDs. Reject missing/duplicate/unknown root members, duplicate
archive keys, non-array groups, non-string fingerprints, and violations of the
selection rules even when a permissive JSON parser would otherwise accept them.

There is no separate element-count cap for received fingerprints or archives.
The JSON byte budget still applies, including insignificant whitespace.
Implementers must check count addition and allocation multiplication before using
them and report allocation failures without truncating the selection.

## 7. Channel document

A channel has two required string fields and an optional `display` object:

| Member | Meaning |
| --- | --- |
| `release` | Release identifier in this release collection |
| `schema` | Exactly `publisher.channel/1` |
| `display` | Optional presentation metadata, described below |

The channel identifier comes from `channels/NAME.json`; `display.name` is an
independent presentation label. Writer form is compact JSON with optional
`display` before `release` and `schema`, followed by one LF. Readers accept
JSON whitespace, member-order
variations, and equivalent string escapes while enforcing the field set and
identifier rules. Two-field channels are valid.
A channel may move to any completed named release in its collection, including
an older one. Resolving it yields one exact release name for that operation.

`display` may contain `name`, `description`, and `icon`; each is optional.
`name` and `description` accept literal text strings or remote descriptors.
`icon` accepts only a remote descriptor. A descriptor has a required absolute
HTTP(S) `url` string and an optional `refresh_seconds` unsigned 64-bit integer.
A missing rate or zero means fetch once without periodic refresh; positive
values specify the interval in seconds. A literal text value has no refresh
interval. Empty literal text is valid, but URLs must contain a host. Duplicate
or unknown members, embedded NULs, null values, negative/fractional rates, and
string icons are invalid at every relevant level. An empty `display` is valid.

```json
{
  "display": {
    "name": "Example channel",
    "description": {"url": "https://example.org/about.txt", "refresh_seconds": 60},
    "icon": {"url": "https://example.org/icon.png"}
  },
  "release": "example001",
  "schema": "publisher.channel/1"
}
```

Display metadata is optional; clients may consume name and icon declarations
and schedule refreshes according to their rates. A presentation failure need
not invalidate a usable channel. Author display metadata in channel JSON.
Channel pointer updates through the library, CLI, or Publisher GUI preserve
a valid existing `display` object.
Listing and release resolution continue returning channel names and release
identifiers, without consuming display data. Display metadata remains subject
to the channel JSON byte limit and is independent of snapshot identity.

## 8. Limits and validation sequence

| Item | Inclusive limit |
| --- | --- |
| File metadata or channel JSON | 16,777,216 decoded bytes |
| Release JSON | 268,435,456 decoded bytes |
| Pack catalog JSON | 134,217,728 decoded bytes |
| Launcher index JSON | 16,777,216 decoded bytes |
| Header object | 16,777,216 bytes and no more than logical size |
| Logical name or archive path | 1,024 UTF-8 bytes |
| Path component | 255 UTF-8 bytes |
| Release/channel identifier | 64 ASCII bytes |
| Release entry/archive counts | No separate count cap; bounded by JSON bytes |
| Run arguments | 4,096 elements |
| Individual run argument | 65,535 UTF-8 bytes |
| Logical/stored byte counts | uint64 |
| Recipe adjustment | int64 |
| File identifier raw digests / hexadecimal text | 64 bytes / 128 ASCII characters |

The JSON byte limits count the actual JSON text, including whitespace and final
LF, after HTTP content decoding. They do not permit an oversized gzip expansion.
An empty JSON response is invalid. Payload limits come from the metadata's
exact stored/logical sizes rather than a metadata limit. A native implementation
may report that it cannot handle a valid size exceeding its platform's file
limits; it must not truncate, wrap, or silently substitute another version.

The validation boundary is deliberate:

- Reading a release validates structure, individual names and archive paths,
  unique canonical selections, fingerprint bindings, and launch settings. It
  does not resolve metadata or probe availability, and provides no complete
  destination-layout assurance.
- Reading metadata validates its schema, fields, canonical JSON, requested
  identifier, and agreement with the consuming name, if supplied.
- Reading an object validates exact length and SHA256. Payload decoding further
  validates logical length, MD5, logical SHA256, and stream termination.
- A header object is validated by its size and the checksum in authenticated file metadata.

Reject malformed authoritative data rather than classifying it as absence.
Provider search and the consequences of a genuinely missing dependency are
specified in the [workflow specification](repository-specification.md).

## 9. Exact interoperability vector

This vector is an empty raw asset named `textures/test.texture`, with no header.
Its canonical metadata is 334 bytes, including one final LF:

```json
{"encoding":"raw","header":null,"logical_md5":"d41d8cd98f00b204e9800998ecf8427e","logical_sha256":"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855","name":"textures/test.texture","schema":"publisher.file-version/1","sha256":"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855","size":0,"stored_size":0}
```

The canonical-name SHA256 is `1b459e0f06ddb62ca7c8c093ce83aa06d771baadccb8e8e4370dabc2ee190b74`.
The metadata SHA256 is `dc1d0fe7ad25780e7d053cb4de954958ae909789624c806154a0b23693273efb`.
Their direct concatenation is the 128-character version identifier.
Serve the exact metadata at `versions/1b459e0f06ddb62ca7c8c093ce83aa06d771baadccb8e8e4370dabc2ee190b74dc1d0fe7ad25780e7d053cb4de954958ae909789624c806154a0b23693273efb.json`
and an empty payload at `objects/e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855`.
No header object is required. Select it with this release:

```json
{"archives":{"piggs/assets.hogg":["1b459e0f06ddb62ca7c8c093ce83aa06d771baadccb8e8e4370dabc2ee190b74dc1d0fe7ad25780e7d053cb4de954958ae909789624c806154a0b23693273efb"]},"entrypoint":null,"loose":[],"name":"example001","run_arguments":[],"schema":"publisher.release/1"}
```

Serve the manifest at `snapshots/example001.json`. The body below, followed by
one LF, selects it at `channels/test.json`:

```json
{"release":"example001","schema":"publisher.channel/1"}
```

Reject identifiers of the wrong length or case, altered name bindings,
noncanonical metadata, mismatched metadata digests, and corrupt objects.
A release's formatting alone is not a rejection case. The [example repository](
examples/README.md) supplies raw, compressed, cached-header, and Unicode vectors.

## 10. Packed file repository catalog

A packed repository stores the same exact descriptor bytes and raw object
identities as an unpacked repository, but routes objects to byte ranges in
immutable HOGG version-10 archives. Its root serves `catalog.json` and a
`packs/` directory. Consumers do not need to parse HOGG tables for acquisition.

The catalog is one JSON object with exactly these root members:

| Member | Type | Meaning |
| --- | --- | --- |
| `schema` | string | Exactly `publisher.pack-catalog/1` |
| `packs` | object | Pack SHA256 keys and pack records |
| `objects` | object | Object SHA256 keys and byte-range records |
| `versions` | object | Full file fingerprints mapped to canonical metadata strings |
| `retired` | array of strings | Unavailable exact file fingerprints |

A pack record has exactly `size` (a positive integer no greater than
9223372036854775807) and `base` (a boolean marking the pinned base layer).
The key is the SHA256 of the complete pack file, addressed as
`packs/SHA256.hogg`. Each HOGG stores immutable raw object bytes as uncompressed
entries named by their object digest. The pack's index and object layout are
not part of a file version's identity.

An object record has exactly `pack` (a key in `packs`), `offset` and `size`
(unsigned byte counts). Offset counts from the start of the pack. Validate
`offset <= packs[pack].size` and
`size <= packs[pack].size - offset` before acquiring bytes. The range contains
exactly the object's raw stored bytes, whether they represent a compressed
file payload, a raw file payload, or a cached header. An empty object has a
zero-size range and needs no byte-range transfer.

Every version value is a JSON **string** containing its complete exact
canonical file-version JSON, including its final LF. After decoding the
outer string, apply all metadata and fingerprint checks in sections 4 and 5
to those bytes. The catalog itself does not enter version identity. Validate
all keys, records, field sets, and duplicate restrictions; retired fingerprints
must be unique and must not also appear in `versions`. A catalog entry for a
version or object is authoritative at that root; absence of the entry permits
the next provider, not lookup in that root's unpacked paths.

A writer publishes complete new immutable packs before replacing the mutable
catalog that refers to them. Retaining superseded packs enables readers of a
previous catalog to finish. Expire old packs only after those readers can no
longer need them. Retirement withholds an exact descriptor from this provider;
it does not revoke the identity at another provider or rewrite release snapshots.
Consumers verify each requested object's authenticated size and SHA256 rather
than requiring the complete pack download or hash. See the
[packed HTTP transport](repository-specification.md#22-http-representation)
for range response rules.

## 11. Launcher index

An optional index supplies consumer configuration without embedding file
providers in a release. It is a JSON object with a required `schema` string,
exactly `publisher.launcher-index/1`, and these optional collections: an
ordered `file_repositories` array of location strings, a `channels` object
mapping identifier aliases to channel-document locations and a `snapshots`
object mapping identifier aliases to snapshot-document locations. Omitted
collections are empty. Reject duplicate or unknown members, invalid aliases,
empty locations, and non-string location values.

Locations in a native index may be relative to the index's directory, native
absolute paths or HTTP(S) URLs. In a remote index, resolve HTTP(S) references
against the final index URL after redirects; native paths and other schemes
are invalid. HTTP(S) file-root locations are directory URLs with no query
or fragment. All indexes are read before selecting an entry. Concatenate
their repository arrays in input order, retaining repetitions; within each
entry collection the first definition of an alias wins. Channel and snapshot
aliases have independent namespaces. Fetch a selected channel or snapshot
according to its declared type. See the [launcher guide](launcher.md#list-and-install-from-indexes).
