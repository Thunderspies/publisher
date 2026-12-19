# Publisher repository specification, version 1

This specification defines interoperable file repositories, release collections,
publishers, and launchers for City of Heroes client and server releases. It is
for implementers who understand files, HTTP, JSON, and cryptographic hashes.
The [wire format](repository-format.md) defines every document, byte encoding,
identifier, and size limit. Both documents are normative. Neither requires
reading a Publisher or launcher implementation.

The [design rationale](design.md) explains the choices. The
[example repository and test vectors](examples/README.md) provide concrete bytes
and expected identities. The native SDK is described separately in the
[API contract](api.md); its function names and private database layout are not
requirements on another implementation.

MUST and MUST NOT express requirements. SHOULD expresses a recommended default;
a different choice must preserve the required observable results. MAY identifies
an allowed implementation choice. The JSON, hash, compression, and HOGG standards
linked below supply their underlying byte formats.

## 1. Model and configuration

A **logical file name** identifies one game resource, such as
`bin/costume.bin`. A **file version** is the 128-character lowercase hexadecimal
concatenation of SHA256 of its canonical name and SHA256 of its exact canonical
file metadata. Metadata contains all version-defining content and handling
fields. An **object** is immutable payload or cached-header bytes addressed by
SHA256 of those raw bytes. Different names or metadata can share one object.

A **release** is a complete desired selection of file names and exact versions,
with archive placement and optional launch settings. A **channel** is a mutable
name selecting one release in its release collection. Releases have no parent,
overlay, implicit additions, or runtime inheritance. A launcher can explicitly
select additional independent releases as overlays under section 4.1.

A **workspace** holds a private exact release draft and a writable release
collection, with zero or more named native file repositories. A nonempty
connection list has exactly one active connection; an empty list has none.
An **asset tree** holds
source-relative ingestion settings and disposable memoization independently.
A **launcher installation** materializes one complete target derived from
the selected base release and any consumer-selected overlays.
Private state formats are implementation choices; public repository bytes are
specified here and in the wire format.

Each publisher or launcher is configured with:

- A release-collection root and either a release identifier or a channel name
  when a published snapshot is needed.
- An independent ordered list of file-repository roots for acquisition or
  explicit consumer verification. A publisher may configure none; publication
  and workspace output verification do not use this list.
- One native asset tree per publisher ingestion operation, or an installation
  root for a launcher.

Roots can be native directories or HTTP(S) directory URLs. They can be on
unrelated servers. A release contains no repository URLs. A client MUST NOT
infer a file provider from the release host or from the provider that supplied
some other file. Explicit consumer reads use the supplied file roots in order.
Workspace release inspection reads the manifest without resolving file metadata;
workspace output verification checks its connected native roots independently.
A launcher uses its configured subscriptions in order.

This separates a release's selection from where and how its files are hosted.
Hosting or serving arrangements can change without changing the release's file
identities. Repository-independent fingerprints and object identities also permit
future shared storage across independently maintained repositories; this version
requires no global catalog or cross-repository deduplication service.

The conventional workspace directories `files/` and `releases/` are independent
roots. An unpacked file root contains `versions/` and `objects/`; a packed
file root contains `catalog.bin` and `packs/`. A release root contains
`snapshots/` and `channels/`. A launcher index MAY supply consumer
configuration. No public database or HTTP directory listing is required.

```mermaid
flowchart LR
    C[Channel] -->|release name| R[Complete release]
    R -->|name and exact identifier| M[Canonical file metadata]
    M -->|stored SHA256| P[Payload object]
    M -->|header SHA256| H[Optional header object]
```

Each metadata or object lookup searches the configured subscriptions independently.
Neither the release nor metadata needs to share an object's host.

### 1.1 Federated distribution

The distribution model is **federated**: independently operated release
collections and file repositories interoperate through common formats and
repository-independent file and object identities. Consumers assemble their
subscriptions through configuration. Each snapshot comes from its selected
release collection. Ordered file repositories supply exact metadata, payloads and
cached headers using the lookup rules in section 2.

Release and channel names are scoped to their release collection. The same
name in another collection can select a different snapshot.
File-version fingerprints and object hashes retain their meaning across file
repositories, so content hosting can change through consumer configuration
without changing the selected release.

A mod can publish new file versions in its own repository and retain exact
references to unchanged i24 versions in a complete release manifest. Consumers
subscribe to the relevant file repositories. Importing a base copies its
selection once. Installation never follows that authoring relationship.

Federation defines no automatic provider discovery, server membership,
synchronization, replication, or cross-host publication transaction. It
requires no global catalog or availability service. Consumers configure trust
in their release collection and file subscriptions; the format defines no
publisher signatures. Content hashes validate the identities selected by the
release. Lookup and availability failures retain the behavior in section 2;
federation adds no failover that hides corruption or transport errors.

## 2. Transport and exact lookup

### 2.1 Addressing and absence

Append the wire-format relative resource path to the configured root. For
example, root `https://example.org/base/files/` and complete file identifier `F`
select `https://example.org/base/files/versions/F.json`. The payload/header
address is `objects/` followed by SHA256 of its exact bytes. Use the root as a
directory prefix, regardless of whether its configuration ends in `/`.

For this transport profile an HTTP root is an absolute `http` or `https` URL
with an authority and directory path, without a query string or fragment.
Preserve the root path's existing URL escaping and append the generated ASCII
resource path within that path. Query-based signed root URLs are outside this
profile; do not guess where to append a resource to a query or fragment.

Resource names generated for lookup consist only of the ASCII path prefixes,
validated release/channel identifiers, and lowercase hexadecimal digests/identifiers defined
in the wire format. Logical Unicode file names are inside documents; they are
not interpolated into repository resource paths.

The launcher CLI searches explicit `--file-repository` arguments first,
in order of occurrence. When using indexes, it then searches the winning
channel entry's repository array, if present, followed by the shared arrays
in index input order. Each array is searched in its declared order. Retain
repeated roots. A snapshot selection uses the explicit and shared roots.
Repository selection comes from consumer configuration rather than release
or channel documents.

For one resource, try each configured file root in order:

1. Read and validate its `catalog.bin` (128 MiB decoded byte limit), or
   identify an unpacked root if the catalog is absent. A native managed
   packed root with no catalog is an integrity failure.
2. With a catalog, resolve the requested exact identifier through its version
   or object map. A retired version is absent. Do not try unpacked paths at
   a root with a catalog. Without a catalog, read its exact resource path.
3. On absence, try the next provider.
4. On success, validate the resource and return it.
5. On any other failure, stop and report that failure.

A consumer MAY reuse a loaded catalog during one operation. The catalog
routes retrieval; descriptor fingerprints and object digests authenticate
the returned bytes. An object listed by a catalog but whose pack is missing,
whose range cannot be served, or whose length contradicts the metadata is
not absent: report failure.

For native repositories, a missing file or missing parent is absence. Permission
errors, directories in place of files, symlinks/reparse traversal, and other
I/O errors are failures. Repository resources MUST be regular files.

For HTTP, final status 404 or 410 is absence. A final 2xx response supplies the
resource body, which still has to pass its format, size, and integrity checks.
All other final statuses, TLS failures, connection failures, invalid bodies,
and truncated transfers are failures. A corrupt earlier provider MUST NOT be
hidden by a later provider that happens to have valid bytes.

There is no substitution by latest version, same-name file, or upstream release.
If every provider reports absence, report the requested exact identity missing.
No retention coordination or preservation service is part of this protocol.

### 2.2 HTTP representation

Use ordinary HTTP GET. The transport profile supports up to five
HTTP(S) redirects. TLS certificate and hostname verification MUST remain enabled
for HTTPS. A deployment may impose a stricter transport policy, including
refusing plaintext HTTP or a downgrade redirect; report that refusal as an
error rather than treating it as an absent object.

Support an omitted or `identity` Content-Encoding, and a single `gzip`
Content-Encoding, matched without case sensitivity. Decode HTTP gzip as one
complete [RFC1952](https://www.rfc-editor.org/rfc/rfc1952.html) member, rejecting
truncation, trailing bytes, or additional members. Unsupported encodings fail.
Content-Type is not used to decide the repository document schema.

All repository hashes and lengths apply **after HTTP content decoding**. An
HTTP-gzipped object can itself contain an RFC1950 zlib payload. HTTP gzip and
file-version `encoding` are separate layers. Native files contain the
repository bytes directly. Snapshots and packed catalogs are binary documents
whose header flags select raw, zlib or (for catalogs only) indexed storage.
Decode each document or indexed block after HTTP content decoding.

Enforce expanded-size bounds while receiving/decoding, without allocating from
untrusted length fields. File metadata and channel bodies are limited to 16 MiB;
release bodies to 256 MiB and packed catalogs to 128 MiB. Object bodies are
bounded by their exact authenticated metadata size, and success requires that
exact length. A compressed HTTP Content-Length
is not a repository object length. This profile sets no separate compressed-wire
byte maximum; implementations may add transport resource limits and report
when they are exceeded.

HTTP framing, status, and content-coding terminology follows
[RFC9110](https://www.rfc-editor.org/rfc/rfc9110.html). Server authentication and
subscription trust are configuration concerns; this format defines no signatures.
Hashes check the identities supplied by the selected release.

Consumers MAY read selected blocks of an indexed catalog over HTTP. Request
identity encoding and validate the initial 206 range from byte zero through
the requested end or the final byte of a shorter file. A complete 200
response permits full decoding. Validate the directory against the total
length and pin both for the operation. For subsequent ranges require 206,
identity encoding and the exact requested Content-Range, length and total.
Verify each selected block against its pinned digest and decoded size before
using its records. Treat a missing or mismatched block as an integrity
failure. Unrequested blocks need no transfer or validation of their bodies.
See [indexed catalogs](repository-format.md#indexed-catalogs).

For a packed object's nonempty range with offset O, size S and declared
pack size P, use GET `packs/PACK_ID.hogg` with
`Range: bytes=O-(O+S-1)` and `Accept-Encoding: identity`. Check range
arithmetic before sending. The final response MUST be 206 Partial Content,
with one matching `Content-Range: bytes O-(O+S-1)/P`, identity or absent
Content-Encoding, and exactly S body bytes. A full 200 response, encoded
response, malformed or duplicate Content-Range, or mismatch is a failure,
not permission to download the complete pack or fall back to another provider.
Native packed readers likewise require the pack's exact declared length,
seek to the offset and read exactly S bytes. For zero-size packed objects,
validate the catalog route and empty-object digest without a range transfer.
The client MAY merge ranges, but MUST authenticate the exact bytes of each
requested object independently before acceptance.

### 2.3 Resolving a release or channel

For a configured release `R`, fetch `snapshots/R.bin` from the release root.
Validate the release document and require its `name` to equal `R` exactly.

For a configured channel `C`:

1. Fetch `channels/C.json` from that release root.
2. Validate it and retain its `release` identifier `R`.
3. Fetch and validate `snapshots/R.bin` from the same release root.
4. Use that one resolved snapshot for the entire operation.

A channel moving during the operation does not change its chosen target. Another
operation resolves the channel again. A client MUST NOT silently use a saved
channel value as the current channel when the required lookup fails. Validated
immutable release documents can be cached by collection and release identifier;
a channel needs a fresh lookup or normal HTTP revalidation for a new operation.

### 2.4 Resolving a file version and its objects

For a fingerprint in an archive list or `loose`:

1. Validate the identifier's exact 128-character lowercase hex spelling.
2. Find the descriptor through the ordered file providers. Require
   canonical metadata and both identifier hashes, including SHA256 of the
   metadata's canonical logical name. Use the release's archive or loose group
   to determine placement.
3. Independently find the payload object by its SHA256, starting from the first
   provider again. Check exact `stored_size` and stored SHA256.
4. Validate the payload as described below.
5. For HOGG installation or explicit version verification, obtain any nonempty
   header and check its size and SHA256. Reuse validated bytes as below or
   resolve its object independently.

Metadata, payload, and header can come from three different repositories.
Finding metadata does not establish object availability there. A metadata-only
lookup stops after step 2 and MUST NOT probe payloads or headers. Explicit
non-NONE recipes producing zero bytes remain metadata-defined versions, but
require no empty-header object transfer.

For an ordinary install or update of a HOGG entry from a trusted release, a
launcher MAY use the decoded size and checksums in the validated descriptor
after checking the exact stored length and SHA256 of the entire object. It
MUST also check the declared size and SHA256 of any nonempty cached header.
Loose installation, repair, and explicit repository or version verification
MUST fully validate the logical payload. Full validation decodes `encoding`
and checks exact logical `size`, `logical_md5`, and `logical_sha256`.

Ordinary publisher authoring, including unknown exact selection, snapshot
import, replacement, preview, status, and release publication MUST NOT resolve
file providers, download file metadata or objects, or require a previous cache
entry or availability proof. Release validation checks fingerprint spelling,
name-digest uniqueness, placement, and manifest structure. Metadata identity and
remote availability are deferred. Explicit consumer repository verification and
launcher acquisition perform the deferred checks above. Workspace output
verification checks locally held resources as described in section 3.5. A missing
external dependency does not invalidate an otherwise structurally valid release.

Raw payload bytes are the logical file bytes. Zlib payloads contain one complete
[RFC1950](https://www.rfc-editor.org/rfc/rfc1950.html) stream with no preset
dictionary, trailing bytes, or concatenated streams. Full validation rejects
malformed or unfinished streams and stops as soon as decoded output would exceed
`size`.

A launcher uses the declared header object as opaque cached-header bytes.
Its recipe records how a publisher derives a header on capture. Installation
MUST NOT remove those bytes from the logical file or substitute a candidate
without checking the declared header size and SHA256.

When a launcher is already decoding and verifying a payload, it SHOULD collect
the first `header.size` logical bytes as a candidate header. For a trusted
HOGG install or update, it MAY decode just this prefix while checking the
entire stored payload. Reuse a candidate only after the applicable payload
checks pass and the candidate matches the declared header size and SHA256.
An exact validated header from a cache can also satisfy the object reference.

If the candidate does not match, resolve the declared header object normally.
A prefix mismatch alone MUST NOT reject an otherwise valid opaque header or
override its declared identity. Header reuse does not require re-evaluating
the source recipe. If only a header is needed, a launcher SHOULD fetch or reuse
that header directly, without reading a whole payload solely to save a request.

Explicit consumer repository verification checks referenced resources through
supplied providers, including the separate header object. Prefix reuse for
installation does not replace that repository check. Workspace output
verification also checks required local header objects; neither verification
operation is required to implement the launcher optimization.

Implementations MAY reuse validated immutable metadata and objects and avoid
repeated verification of the same object within an operation. Cache lookup
requires the requested identity; cache membership never answers a question
about current remote availability. A cache is optional.

## 3. Publisher semantics

### 3.1 Explicit ingestion and exact selections

An asset tree has one existing native root and a separately configured native
file repository. Ingestion accepts explicit regular files beneath that root.
Derive canonical names from root-relative paths using ordinary normalization;
there are no arbitrary source bindings or separate naming aliases in this
workflow. Reject directories, outside-root paths, links/reparse traversal,
private state files, and duplicate derived canonical names within one request.
No tree discovery, ignore filter, watcher, or persistent monitored set is needed.
A future caller may supply an explicit array of files without changing these
semantics.

Adding stores independent placement-neutral file versions. It MUST NOT change a
release draft, choose a latest version for a release, or publish a release.
A source is considered again only when explicitly requested. Header and
compression choices belong to that request; omitted options mean AUTO and do
not inherit old choices from disposable memoization.

The default private SQL cache records observations and capture results for
requested files and policies in their target repository. Opening a tree MUST
NOT inspect unrelated cached sources. Reuse compares source identity, size,
and time observations and confirms required public output remains present.
These observations are an optimization, not a fresh content hash. Missing
output triggers capture/repair. A no-cache override recomputes the same
requested files with identical naming/policy semantics, without reading or
writing the SQL cache. Connection settings remain separate from that cache.
Cache errors fail the requested operation; implementations MUST NOT silently
switch to uncached ingestion.

Multiple files automatically share one private-cache transaction. Failure or
accepted cancellation rolls back that command's memo updates and returns no
successful result. Immutable output already written may remain; retrying must
safely reuse valid output. The final cache-save callback is the cancellation
cutoff. Successful completion cannot be changed by a later interrupt.
Diagnostics MUST distinguish failures before any capture attempt, when no public
versions were written, from failures that may leave immutable output. Private
cache creation alone does not imply public publication.

Direct CLI addition accepts one explicit native source and a target file
repository without requiring an asset tree. It captures a placement-neutral
descriptor using the normalized filename portion of SOURCE. `--as INSTALL_PATH`
chooses another canonical name. Relative sources resolve against the invocation
directory. This operation
always recomputes the source and MUST
NOT read/write SQL memoization, retain a binding, create tree settings, or
change release selections. A redundant `--no-cache` is accepted. Explicit tree
or workspace contexts, archive placement, and multiple sources are rejected.
Sources must be regular stable files outside the target repository, with no
links/reparse traversal. Capture and partial-output rules below apply equally.

The native SDK records successful direct captures and tree additions in a private
file-repository inventory independently of the tree memo. In an unpacked
repository it is at `.publisher/repository.sqlite3`; managed packed repositories
retain their inventory under the private staging root. One row per canonical
name/version retains its Last added UTC Unix-millisecond timestamp. Re-adding an existing version, including a tree
cache hit, updates that row's date and recency. A separate same-machine sequence
orders versions within each name by newest addition even when timestamps tie.
Earlier successful catalog updates survive a later tree-batch failure and its
memo rollback, as earlier immutable output does. Catalog failure fails the
addition without promising removal of public output already written.

The catalog is local authoring history, outside immutable identities and public
wire bytes. Native listing reads it without creating state, scanning metadata,
or reconstructing dates. An absent catalog lists no versions; existing stores
have no migration or filesystem fallback. Back up the catalog if its dates and
recency must be retained. It does not change verification's treatment of absent
metadata.

A separate release workspace owns a complete exact working selection,
comparison baseline, archive layout, launch settings, and configuration.
Every entry selects one exact fingerprint and its placement; entries do not
follow sources. Public snapshots group fingerprint strings under archive paths
or `loose`, without repeating file names or kinds. Imported draft references
use the fingerprint's name digest as their key; inspection needs no metadata.
Initialize empty or copy a selected complete release,
resolving a channel once. Copy every exact reference and launch setting into
the draft and initial baseline without downloading file metadata/payloads or
creating a local publication of the imported release. There is no persistent
parent relationship or inherited-entry removal rule.

The workspace configures named native authoring repositories and, when any
exist, one persistent active connection. Browsing, GUI additions, and explicit
latest-version overlays use that active root. Switching connections MUST NOT
change draft references, the comparison baseline, archive placement, or launch
settings. A draft MAY select exact references from multiple repositories.
Connection names such as private/public do not impose access controls or release
audiences. Consumer operations receive independent ordered providers; authoring
connections do not configure consumer subscriptions or replicate content.

Adding a named connection registers a native directory without creating
repository content. The first connection becomes active; later additions
preserve the active connection. Removing a connection only forgets its
configuration; it MUST NOT delete stored versions, objects, or release entries.
Removing the sole connection leaves none. Removing an active connection among
several requires explicitly selecting another first.
Names are unique portable identifiers; normalized root paths are unique.
Rename preserves the connected root and active selection. Configuration changes
MUST preserve the draft and baseline on both success and failure.

A GUI workspace MAY defer both repository and draft creation. Draft presence is
separate from its file count: an explicitly created empty draft remains a draft
after reopening or publication. Creating a repository MUST NOT create or modify
a release draft. Without repositories, source-free release assembly remains
available and verification reports references as unchecked. Latest-version
overlays require an active repository and MUST fail before changing draft state
when none exists. The ordinary initializer may create an initial root and draft.

Opening validates required schemas and fixed working/baseline configuration
without scanning all references. Reference reads MUST reject incorrectly typed
fields, embedded NUL bytes, noncanonical names, mismatched name/version hashes
(or imported digest keys that differ from the fingerprint's name digest),
invalid file kinds, and invalid archive placement. Validate rows when consumed,
including baseline rows used by status and the executable read by launch
inspection. Preview/publication MUST validate the entire working selection;
publication MUST also validate edited name keys before manifest visibility.
An unrelated malformed reference need not block opening or channel operations.
Malformed fixed baseline configuration still blocks opening. Explicit removal
may delete a malformed reference without decoding its value.

Selecting an exact identifier validates its spelling and canonical-name half
locally, accepting unfamiliar versions without provider I/O. An explicit
destination wins. Otherwise retain the current selection's destination. For a
new selection use `piggs/assets.hogg`.
Moving an entry into a HOGG clears launch settings if the entry was the selected
executable. Selection can reuse the same fingerprint when the destination changes.

Removing an entry omits it from future releases without deleting any source,
version, object, or published release. Repository membership is independent
of any cache row or selection. Removing the selected executable clears its
launch arguments. Stored versions have no implicit latest-selection behavior.

Setting an entrypoint replaces the complete literal argument array. The CLI
requires `entrypoint set NAME` with literal `--arg` values or `--no-args`;
`--arg=` is one empty argument. Clearing removes executable and arguments.
`entrypoint` and `entrypoint show` inspect current settings without changing
state, reading sources, or creating a release. Historical release inspection
instead shows the settings saved in that release.

### 3.2 Capturing one version

Capture from an idle source build. A capture MUST detect observable source
identity, length, or timestamp changes during its read and fail that capture.
Use bounded streaming and derive all content hashes and header bytes from the
same source bytes. Logical content is the **entire source**, including the
prefix also used as a cached header.

Let `L` be the logical byte sequence and `S = length(L)`. An explicit request
recipe takes precedence; an omitted recipe means AUTO. Resolve AUTO from the
current source whenever capture is required, without retaining per-file policy
for subsequent requests.

AUTO uses the canonical logical name's exact extension, after normal name
canonicalization. Unrecognized extensions use NONE. Recognized
extensions require `S >= 4` and a nonzero leading four-byte word; otherwise use
NONE. Inspect logical bytes before compression.

Inference is not validation that the source is a usable game resource. When a
cached-header check fails, diagnostics identify bounded logical/source context
and the recipe, claimed length, source size, or limit when available.

| Extension | AUTO recipe |
| --- | --- |
| `.anm`, `.geo`, `.geolm`, `.lgeo` | `u32le` with adjustment 4 |
| `.bgeo` | `u32be` with adjustment 4 |
| `.texture`, `.anim` | `u32le` with adjustment 0 |
| `.lm2` | `prefix` with prefix size 29 |
| All others, including `.wtex` and `.dcache` | `none` |

Derive header length `H` from the resolved recipe:

| Recipe | Header length |
| --- | --- |
| `none` | `0` |
| `full` | `S` |
| `prefix` | `prefix_size` |
| `u32le` | unsigned little-endian integer in `L[0:4]` + `adjustment` |
| `u32be` | unsigned big-endian integer in `L[0:4]` + `adjustment` |

Either length-word recipe requires four source bytes. Add the signed adjustment
with checked arithmetic; there is no implicit `+4`. Require `0 <= H <= S` and
`H <= 16 MiB`. The cached header is exactly `L[0:H]`. A zero-length header has no
object transfer, but non-NONE still records its concrete recipe and the
empty-payload checksum in metadata. AUTO never appears in published metadata.

The never-compress policy stores `L` raw.
Otherwise, produce an RFC1950 compression
candidate using deflate level 6, window bits 15, memory level 8, and default
strategy. Store the compressed candidate only if its length is strictly less
than `S`; otherwise store `L` raw. No particular compressor library or identical
compressed output across libraries is required. Once chosen, the stored bytes
and their identity are exact; changing representation can create a different
version for the same logical content.

The fingerprint records only actual `raw` or `zlib` encoding, never the private
compression policy or the reason raw storage was chosen. Changing policy alone
does not change version identity when the resulting fingerprint remains equal.

The publisher compresses once. Launchers can insert the original stored stream
into a HOGG or decode it for a loose destination.

Compute SHA256 over the chosen stored bytes, and both MD5 and SHA256 over
`L`. For a non-NONE
recipe, record SHA256 of `L[0:H]`, resolved size, and concrete recipe in header
metadata; NONE becomes null. Serialize the exact canonical file metadata and
hash all its bytes, including LF. Concatenate canonical-name SHA256 and that
metadata SHA256 in lowercase hex to obtain the file identifier.

Name, stored representation, sizes, checksums, header bytes, and recipe
intentionally distinguish versions. Install placement, repository locations,
source bindings, capture dates, and private capture policies are outside identity.
Equal bytes share object paths even when their named file versions differ.

In an unpacked repository, publish payload and nonempty header objects at their
raw SHA256 paths, then canonical metadata at `versions/IDENTIFIER.json`. In a
managed packed repository, stage new captures privately and publish them with
new immutable packs and an updated catalog when a pack operation succeeds.
If reusing an existing resource,
check expected bytes, length, and hash; existence alone is insufficient. Never
overwrite differing bytes under an immutable identity. This capture uses local
sources and the target repository, without querying remote providers.

The capture operation writes these immutable file resources
without creating or changing workspace state. Its native capture primitive
requires an explicit canonical name and capture policy; the direct CLI derives
and normalizes the requested target before calling it. There are no remembered
source bindings or settings.
Sources must be regular files outside the target file-repository root. Native
write roots may be absent and are created as needed; remote writes are not part
of this operation. Independent same-machine writers may share a root: if another
writer creates an immutable target first, validate that winning resource and
accept identical content. Source stability and partial-output rules remain
the same. Network filesystem concurrency is outside this workflow.

File ingestion and release assembly have separate lifecycles. A version or
object can exist independently of any cache or selection. Cache deletion and
selection removal imply no public-file deletion or automatic pruning. Interrupted
publication may leave objects without completed metadata. This specification
does not prescribe retention coordination between independent publishers. Absence from current
channels does not establish that a version has never been used, and one file
repository does not know every independent release collection.

Stateless release publication accepts a complete explicit manifest, validates its
structure and identities, and writes a binary snapshot to a new immutable
release name. It requires no file availability, provider metadata, workspace,
local history, or channel update. Stateless channel publication validates the
named target manifest in that same local release collection before replacing
the pointer. It performs no file-version or payload lookup.

The decoded release document remains bounded to 256 MiB. Entries and archives
have no separate element-count cap; checked count/size arithmetic and reported
allocation failures are required.

### 3.3 Status, commit, and channels

Status compares exact draft entries, archives, and launch settings against the
comparison baseline. Preview additionally checks release-name availability and
complete manifest structure, without publishing. Neither reads asset sources,
checks their observations, or invokes capture.

For `commit(R)`:

1. Validate `R` and reject an already occupied release name.
2. Validate complete manifest structure, name-digest uniqueness, fingerprints,
   archives, and launch settings. Do not check ancestry or overlap among
   destinations.
3. Carry every selected exact reference directly into the complete manifest,
   including unfamiliar identifiers. Do not resolve file metadata, probe
   objects, query providers, or require prior metadata acceptance.
4. Write the named manifest without replacing an existing release.
5. On success, advance the private comparison baseline to that snapshot.

Workspace commit MUST acquire its private write transaction before reading the
snapshot to publish, so another authoring writer cannot change the baseline
between snapshot creation and publication. A GUI MAY compose explicit native
verification with publication under that transaction. Such an operation MUST
verify and publish the same snapshot, reject stale review content before
verification, and distinguish a visible manifest from a later private-state
failure. This composition does not change the metadata-only commit contract.

Commit never moves a channel. A separate channel update validates an existing
release in its own collection, then writes the channel's release identifier.
It need not verify that release's dependencies; it can also choose an older
release. Complete manifest output remains proportional to the full selection.
Routine edits and status SHOULD use indexed draft changes without revisiting
all stored files. Private indexing is an implementation choice.

### 3.4 Deployment and interruption

Transfer immutable unpacked objects and version metadata or immutable packs
first, then the packed catalog if used, release manifests next, and channel
pointers last. Retain superseded packs until all readers of old catalogs have
finished. Serialize external transfer with authoring. Transfer tools
and web hosting are outside the publisher protocol; uploads need not be built
into a publisher.

Successful releases and exact file identities are immutable. Interrupted work
may leave partial objects, an occupied release name, or private state
that needs restoration. Stop and report failure rather than reporting successful
publication. Restoring or rebuilding from a known good state is sufficient.
No use-case transaction, rollback, cross-host atomicity, resumable publication,
or crash-durability guarantee is required. Temporary-file writes are a useful
basic guardrail rather than a distributed publication protocol.

### 3.5 Local output verification

Workspace verification MUST check all connected native file repositories
independently. It MUST NOT consult configured external
providers or substitute private memoization for public output. A named operation
validates one locally published release; without a name it checks current draft
references.

For each reference, verify every present metadata copy and all its required
payload/header objects strictly within that same repository. Missing or corrupt
required objects and corrupt present metadata fail. Healthy
copies in another repository cannot hide those failures or supply missing
objects. Count each reference once as checked after all present copies pass.
If metadata is absent from every connected root, report that reference once as
unverified. The private inventory catalog MUST NOT classify absent metadata
differently or declare verification ownership.

Report checked versions and unchecked references separately, including zero
counts. A successful operation with unchecked references MUST NOT claim complete
verification or establish consumer downloadability. Explicit stored-version
verification requires its metadata and objects and fails when they are absent.
Independent consumer APIs retain ordered-provider verification from section 2.4.

## 4. Launcher semantics

### 4.1 Planning and verification

Resolve the base release and each explicitly enabled overlay as in section 2.
For each snapshot independently, validate manifest structure,
individual names and archive paths, unique canonical selections, fingerprint
bindings, and arguments before modifying the installation.

Without overlays the full base snapshot is the target. A launcher supporting
overlays MUST apply these rules when constructing the target.

1. Process the base first, then overlays in the user's load order. Group
   selections across snapshots by the name SHA256 half of each fingerprint.
   Keep the first placement and the last complete fingerprint for each name.
   Omission from an overlay leaves earlier selections intact.
2. Include every archive used by a resulting placement and every explicitly
   empty archive from any input. A nonempty group supplying only replacement
   versions creates no additional destination. An empty group cannot clear
   an existing archive.
3. Keep the base release name, entrypoint and literal arguments. Ignore
   validated overlay launch settings. Reject any overlay selecting the base
   entrypoint with a different fingerprint or archive placement, even if
   a later selection would undo that change.
4. Validate the resulting complete selection under the release format limits.
   Only the winning versions require metadata and object acquisition. Apply
   all installation, repair, removal and launch rules to that single target.

Overlay indexes have independent alias namespaces. A qualified alias selects
one subscription. An unqualified overlay alias must resolve uniquely for
its kind. An enabled overlay that fails resolution MUST fail the operation.
For live updates, read all subscribed indexes. Search explicit file roots,
then selected channel roots, then shared roots. Within each group use base
indexes first, then all overlay indexes in subscription order, preserving
repeated roots. Within one overlay index, use selected channel roots in
load order. Provider order never decides which version wins.

Resolve the target's metadata and objects using the exact identity checks
above. If a winning version is unavailable, fail acquisition. Never substitute
an earlier layer's version or a newer version with the same logical name.

A cold installation needs file metadata and the required uncached objects. A warm
installation can retain accepted metadata and verified installed
state and update only changed entries. Fetch scheduling and parallelism are
implementation choices; preserve ordered-provider results and errors for each
exact resource.

A launcher MUST distinguish its owned physical destinations from unmanaged
files. Physical destinations are loose file names and whole archive paths.
An asset name inside an archive is not a loose physical path to delete.
An existing regular file at a required destination may be adopted after
verification against the selected release, or replaced with verified target
content. Installation may proceed with this behavior automatically. Record
ownership of adopted and replaced destinations after successful installation.
Preserve unrelated unmanaged files.

Resolve the installation root from the local path selected by the user. Resolve
every manifest destination beneath that directory. A symlink or reparse point
may be used when its resolved target stays within that directory. Reject any
link that redirects a destination outside it. Use resolved physical paths for
ownership, collision checks, and recovery. Detect additional native filesystem
collisions, such as names a particular filesystem treats as equivalent. A
launcher may discover destination ancestry or overlap problems during
acquisition or materialization. If a target cannot be represented safely on that
platform or by the archive backend, report the failure before modifying that
target. Publication does not guarantee representability of the whole layout.

### 4.2 Loose files, archives, and removals

Install a loose entry at `installation-root/name` as its verified logical bytes.
Decode zlib payloads for loose placement; cached headers remain bytes in the
logical payload and are not written separately. Parent directories are created
as needed without taking ownership of unrelated contents.

For assets, each entry's `archive` is a physical archive path relative to the
installation root. Its `name` is the entry name **inside that archive**. Create
all effective archives, including declared empty archives. A managed archive's
user-entry membership MUST match the target entries assigned to it exactly.
Do not preserve absent user entries as an implicit base or overlay. Internal
archive bookkeeping records are not game resources.

Remove obsolete, previously owned loose files and whole archive destinations
that are absent from the target's physical destination set. Do not recursively
remove unowned files or directories. File/directory transitions may remove
obsolete owned files and empty launcher-created directories. An unmanaged
file blocking a required parent directory or an unmanaged directory blocking
a required file is an error. Launcher inventory serialization and its storage
location are implementation choices. Keep control files outside target
destinations, or reject a collision during preflight. A valid loose name must never cause
an implementation to overwrite its own control state.

Incremental archive editing and rebuilding an archive are both allowed when
the final contents satisfy this contract. A few changed bin files must not
require downloading unchanged base payloads merely because the archive is
being updated. Rebuilding can reuse verified installed bytes.

### 4.3 HOGG version-10 materialization profile

This profile uses the [HOGG version-10 format specification][hogg]. Implementers
need that byte-format standard as they need the JSON and zlib standards; no
particular archive library is required. The following mapping is normative:

| Repository value | HOGG meaning |
| --- | --- |
| entry `archive` | Physical HOGG destination under the installation root |
| entry `name` | Canonical UTF-8 user-entry name, without recoding |
| payload object bytes | Exact stored user payload |
| `stored_size` | User payload stored length |
| `encoding = raw` | Unpacked-size field `0`; payload is logical bytes |
| `encoding = zlib` | Unpacked-size field `size`; payload is RFC1950 bytes |
| `logical_md5` | First four hex-decoded bytes become the file checksum |
| nonempty header object | Opaque cached-header DataList value |
| empty header | No cached-header DataList value |

For example, MD5 text starting `90015098` gives checksum bytes
`90 01 50 98`, in that order. Do not reverse an integer representation.
Cached-header bytes are separate archive metadata. Never prepend them to or
strip them from the payload. Preserve the verified stored representation to
avoid recompression and to preserve the identifier's stored-length mapping.

HOGG version 10 limits stored user payloads to `0xfffffffe` bytes. A raw asset's
logical size equals that stored size. A compressed asset's logical size must fit
unsigned 32 bits, at most `0xffffffff`. Validate these archive-backend limits
before installation; the repository's unsigned 64-bit size fields also describe
loose files and do not imply that every value fits HOGG.

No timestamps, permissions, file-table slot order, DataList slot numbers,
fragmentation, or whole-archive digest are published. Timestamp zero is the
recommended value for newly created user entries; preserving existing timestamps
is allowed. Different valid archive layouts can materialize the same release.
An empty archive is a valid HOGG with zero user entries, not a zero-byte file.

### 4.4 Completion and launching

Report a target installed only after its required files, archive contents,
removals, and launch settings have been applied successfully. An error or
interruption may leave a partial installation. A launcher MUST NOT launch an
installation it knows is incomplete; require a successful install, repair, or
verification before treating it as ready. Such verification concerns the entire
owned target installation: loose bytes, exact archive membership and contents,
headers, removal of obsolete owned physical destinations, and selected launch
settings. A routine update may reuse a prior completed payload verification
when the version, placement, native file identity, size, and modification and
change timestamps match. When these checks cannot establish continuity,
verify the destination before trusting its contents. Repair performs full
logical payload verification. Verifying repository objects over the network
alone does not establish installation readiness. Restoring a known good
installation or starting over is acceptable. No rollback or automatic resume
is required by the distribution protocol.

After a change to the enabled overlays or their order, require a successful
update or repair matching that selection before launching. Restoring the
installed selection also restores eligibility for offline play.

If `entrypoint` is null, this release supplies no game launch command. Otherwise
it names one selected loose file. Launch that physical file with the installation
root as working directory and `run_arguments` as the ordered literal argument
array. Preserve empty arguments, spaces, and leading dashes. Do not concatenate
arguments into a shell command or perform shell/environment expansion.

Host executable permissions and an explicitly configured compatibility runner
are local platform concerns. They are not version metadata. Local UI, process
supervision, installation-state representation, and recovery mechanisms can
vary while preserving these observable outcomes.

## 5. Conformance checklist

A producer/consumer pair must agree on:

- Every field and scalar range in the wire format, including optional nulls.
- Exact lowercase hex identifiers and canonical metadata hashing, including LF.
- Raw/zlib payloads, logical MD5 and SHA256, opaque headers, and authenticated
  recipes.
- Name normalization at input and rejection of noncanonical wire names.
- Complete release semantics, effective archive union, and literal launch args.
- Provider order, absence-only fallback, and independent object resolution.
- HTTP gzip decoding before object size/hash interpretation; exact identity
  ranges and pack sizes for packed objects.
- Local AUTO header selection, offline authoring, and explicit verification.
- Immutable release names and channel updates separate from commit.
- Exact installation membership and removal of owned destinations only.

Use the [conformance vectors](examples/README.md) to check hashes, payload
interpretation, Unicode spelling, prefix headers, compressed assets, and complete
release/channel lookup. Negative cases and byte-boundary rules are specified in
the wire format. Test interruptions for honest failure reporting rather than
requiring rollback or preserved remote dependencies.

[hogg]: https://github.com/Thunderspies/Piggle/blob/503e3cec60e7445e3d3a2218bd4e70da04cb6977/docs/hogg-v10-format.md
