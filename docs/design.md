# Repository design rationale

Publisher serves modders and server operators curating City of Heroes releases.
The dominant case is a large, stable i24 snapshot with a few changed bin files
or new textures. A mod should publish its new bytes while retaining exact
references to the stable file repository. Releases remain complete editable
snapshots, and consumers choose the file repositories they subscribe to.

The [repository specification](repository-specification.md) and
[wire format](repository-format.md) define required behavior. This document
separates product intent from implementation choices and their costs. Hosting
independence, separate file and release lifecycles, meaningful version metadata,
archive-ready precompression, and preservation of unrelated installation files
are product requirements. Private indexing, header storage, and launcher
inventory are design choices serving those requirements. The
[launcher guide](launcher.md) covers command usage; the installation architecture
and its tradeoffs are described below.
The cited systems are technical precedents, not sources of product intent.
None of their protocols is implicitly part of Publisher's format.

## Immutable objects, exact file versions, and complete selections

Git separates addressed content objects, trees describing selections, and
references naming commits. Its object model demonstrates how identical bytes
can be stored once while many snapshots refer to them.
[Git's object documentation](https://git-scm.com/book/en/v2/Git-Internals-Git-Objects)
is the relevant precedent.

Publisher uses two SHA256 digests and human-selected immutable release names.
The first digest identifies a canonical logical name without fetching metadata.
The second authenticates the exact canonical JSON metadata defining one version.
Their lowercase hexadecimal concatenation has 128 characters and no prefix or
format byte. It fits one portable filename component and a static 64-byte value.

Metadata contains the canonical name, actual encoding, sizes, stored checksum,
logical MD5 and SHA256, and optional header checksum, size, and concrete
extraction recipe.
Changing any of those fields changes the version. Recipe changes deliberately
preserve distinct capture instructions even if they produce equal header bytes.
Payload and header objects are addressed by raw-byte SHA256, so equal bytes
share one path across different names, recipes, or other metadata changes.

Hosting locations, local source paths, capture dates, private capture policies,
and archive placement do not enter identity. Moving a source while retaining
its canonical name and capture result does not create another version. The
public format enables static hosting without a query service.

## Full editable snapshots for a stable base

OSTree commits describe a root filesystem through addressed tree and content
objects. Its repository model shows how complete versioned filesystem states
can share content. It also omits content timestamps from addressed metadata.
See [the OSTree repository model](https://ostreedev.github.io/ostree/repo/).

Publisher uses a complete selection of fingerprints and placement because
game-resource names and archive placement are the operations authors edit.
Starting from i24 copies that selection once. An author can replace or remove
any entry without following a continuing parent relationship. Each manifest
stands alone. Users can independently choose additional releases to overlay
on that selection at install time.

Published snapshots group raw 64-byte fingerprints by archive path or loose
placement. Fingerprints carry name checksums, and placement determines the
required handling. Metadata is needed
when materializing files, not when displaying or importing a release. Empty
archive arrays retain explicit empty destinations.

Complete manifests cost O(N) output for N selected files. Sorting and validation
can add O(N log N) work. This is a reasonable publication cost for an infrequent
release, while routine edits and status use indexed draft changes.
Releasing a small mod does not copy the base payload bytes. The format omits
mtime, filesystem ownership, and permission metadata because those do not select
City of Heroes resource content; platform launchability remains a local concern.

## Subscriptions belong to consumers

Publisher's content distribution is federated through consumer subscriptions.
Independent maintainers can operate release collections and file repositories
on unrelated hosts. A consumer chooses a collection for each release and
separately chooses file repositories for exact metadata and object lookup.
File-version fingerprints and object hashes are independent of repository
location; release and channel names remain scoped to their collection.

Nix exposes binary-cache metadata and compressed object data over ordinary HTTP,
and clients can configure multiple substituters. Those are useful precedents
for static repository serving and independently configured content sources.
See [Nix's binary-cache protocol](https://nix.dev/manual/nix/2.35/protocols/binary-cache/index.html)
and [configuring substituters](https://nix.dev/manual/nix/2.34/package-management/binary-cache-substituter.html).

The purpose of subscriptions is to decouple releases from where files are
hosted and how they are hosted. Publisher releases contain file/version
identities, never provider addresses. A consumer can subscribe to a mod
repository and the stable i24 file repository, change hosting locations or
serving arrangements, or use a local mirror without changing a release's
selection. Release collections and file repositories can have independent
maintainers and hosts. Repository-independent identities also leave room for
future deduplication across independently maintained file repositories.

The resulting configuration burden is explicit: the consumer needs the relevant
subscriptions. A release cannot prove that a subscribed server still has a
referenced file. Missing exact data produces a lookup error; Publisher adds no
retention registry, preservation copies, or provider-lifetime protocol.

This federation needs no server membership or discovery protocol. The format
defines no automatic synchronization or replication between repositories.
Trust in release collections and file providers remains part of consumer
configuration; the format supplies no publisher signatures. Hashes check the
exact identities selected by the chosen release.

## Explicit ingestion and separate release assembly

One existing asset tree supplies root-relative names. The caller names each
regular file to ingest, and addition immediately stores its exact version.
There is no arbitrary source mapping, recursive discovery, monitored set,
ignore policy, or automatic source check during publication. Explicit requests
are the inclusion policy. For the expected stable i24 base, a maintainer can
add a changed compiled asset without checking thousands of untouched sources.

A separate release workspace edits exact selections. Adding a file never
selects it; committing never captures it. This costs an explicit selection step
but prevents an unrelated source change from entering a release. Stored
versions exist independently of drafts, caches, and releases. Removing a
selection or deleting memoization does not delete immutable output.

Git worktrees and Lore's independent instances over a shared store illustrate
how private working state can remain separate from shared content. See
[Git worktrees](https://git-scm.com/docs/git-worktree) and
[Lore shared-store instances](https://epicgames.github.io/lore/how-to/run-parallel-instances-over-a-shared-store/).
Publisher can store individually addressed SHA256 objects and canonical
metadata or pack the same objects into HOGGs. These precedents do not require
adopting another project's chunking, packfiles, or protocols.

Tree memoization answers only whether a requested file needs another capture.
It does not decide which files to process or supply authoritative release state.
Omitted capture options mean automatic policy for that invocation. A GUI can
submit the same explicit array API; large CLI imports can use multiple commands.
Direct one-file additions cover executables, DLLs, and other files outside
that asset tree. Their normalized source filename serves
root installation files; an explicit installation-relative name supports nested
targets. Capture policies and release placement are independent. Direct additions
always recompute and retain no settings, source binding, or memo. The CLI calls
the native capture primitive, which records each successful addition in the
repository's private catalog independently of source memoization.

One repository can hold versions selected by many independent collections.
Channel reachability cannot establish that a version was never used. Publisher
therefore introduces no automatic pruning or retention registry. Packed
consolidation and retirement are explicit operations. See the [maintainer guide](maintainers.md) for explicit imports.

## Verify the requested representation

OCI descriptors bind content digests and sizes and describe verifying content
before consuming it. That provides a useful model for checking exact addressed
bytes and bounding their processing.
See the [OCI descriptor specification](https://github.com/opencontainers/image-spec/blob/main/descriptor.md).

Publisher first checks the stored object's size and SHA256, then checks decoded
logical length, MD5, and stream termination. A header has its own size and bound
checksum. Authenticated file metadata lets a client verify compressed bytes before
passing them to an archive writer and bounds decompression. The stored SHA256 already
selects the exact representation. A second SHA256 over decoded bytes would only
add a comparison across different compression representations, which ordinary
publishing does not need. Logical MD5 remains the game's archive checksum.

Nix similarly distinguishes downloaded-file size/hash from the unpacked archive's
size/hash in [.narinfo metadata](https://nix.dev/manual/nix/2.35/protocols/binary-cache/narinfo.html).
Publisher applies that separation to individual game resources rather than a
complete installation archive.

Ordered lookup continues on absence. Corruption, authentication failures, and
transport errors stop resolution. Otherwise, a bad earlier source could be
silently hidden by a later repository, making failures difficult to diagnose.
Payload and header lookup each restart at the first provider; the location of a
release entry imposes no object-location requirement.

## Exact references and offline authoring

Git partial clone delays objects a particular operation does not need. Its
[partial-clone design](https://git-scm.com/docs/partial-clone) is a precedent for
separating complete selection from possession of every object. Publisher copies
a base release's exact fingerprints and placement without fetching file
metadata or payloads. Name-digest uniqueness is checked locally; metadata
resolution later authenticates each logical name against that digest.
Even a previously unknown identifier can be selected and published offline.
No metadata cache or provider availability proof is a prerequisite.

File identity is independent of placement. Exact selection defaults retain the
current placement, or select the default archive when there is no selection.
Explicit loose and archive destinations require no recapture or provider read.
Ingestion computes header extraction, hashes, and encoding from explicitly
requested local bytes. Tree names derive from the source tree, so
moving a file within that tree creates a different name-bound version. Direct
additions use the normalized source filename or the requested installation path.
Neither naming rule retains a binding to the source.

Named native authoring connections let one workspace browse and capture separate
private and public stores while composing one exact release. A persistent active
connection keeps each browse/add/latest operation tied to one catalog, whose
addition sequence is meaningful within that repository. Switching preserves the
draft and baseline. Connection names label destinations; hosting permissions and
consumer subscriptions remain separate. No cross-repository latest ordering or
replication is implied.

Connection registration is configuration-only and does not create repository
files. The first connection becomes active; later additions preserve selection.
Renaming preserves the root; forgetting a connection deletes no content. Removing
the sole connection leaves no capture destination, while removing an active
connection among several still requires an explicit switch. GUI requests retain their
reviewed destination and reject a changed active root before work begins. A
repository switch invalidates browsing state while preserving draft edits.

GUI workspaces defer file repositories and drafts so their empty tabs can explain
each concept before setup. The repository wizard suggests an unused name, creates
managed storage inside the workspace, and optionally captures initial files.
Registration and activation change together; capture failures retain the new
repository and completed additions under the existing partial-capture contract.
The native initializer and CLI keep their existing defaults.

Draft presence needs its own private marker: an empty created draft and an unused
workspace otherwise have identical selections. The marker survives restart and
publication for compatible state. Read-only
inspection does not create a draft. This preserves offline release assembly
before any repository is connected.

Packed delivery reduces the number of tiny HTTP requests by coalescing nearby
object ranges, while unpacked delivery retains simple individually addressed
files. Catalog offsets are routes, not new identities; each returned object
still needs its own authenticated size and digest. Publishing immutable packs
before switching the catalog supports readers of both generations. Managed
packing, retirement, and physical expiry are distinct operations; expiration
requires assurance that older readers no longer need their pack files.

The GUI organizes an editable draft around installation destinations. Loose
files have a separate section, and each declared or used HOGG has its own
section, including when empty. A new draft without a base declares the familiar
`piggs/assets.hogg`; imported layouts retain their explicit choices. Declared
empty archives are persisted through the existing release model instead of
being temporary visual placeholders.

Destination pickers fix kind and archive before selecting exact versions. One
atomic selection operation keeps canonical names unique when files move between
HOGGs. Removing a HOGG compares the complete confirmed membership with current
state before removing the group and its selections. Filtering changes what is
visible, so it cannot determine that confirmation's membership or count.

Compact rows reserve fingerprints and metadata for a selected file's details.
Draft details search all connected native repositories independently of the
active capture destination. The request's scope and exact identity travel with
the asynchronous result, preventing a previous file or repository view from
supplying stale details. Regular and bold faces from an installed system
font distinguish file rows and destination headings when both are available.

## Canonical metadata and fixed identifiers

The canonical metadata writer has a small closed JSON schema and precise string,
integer, member-order, and final-LF rules. Hashing those exact bytes authenticates
all version-defining fields and avoids an additional binary schema or arbitrary
native struct layout. Its schema identifies how to interpret the metadata;
future incompatible fields need a deliberate schema change. Unknown fields are
rejected rather than silently omitted from identity.

The two digest halves separate a useful local selection operation from deferred
handling information. A publisher can add or replace one canonical name without
consulting remote repositories. A launcher explicitly resolves metadata to learn
payload and header addresses, checksums, lengths, and encoding. The first half
is redundant once authenticated metadata is present, but enables this offline
name-binding check before metadata exists locally.

The identifier does not address payload bytes directly. In unpacked repositories,
metadata lives at `versions/IDENTIFIER.json`; raw stored payloads and headers live
at `objects/SHA256`. A packed catalog contains the same descriptor bytes and
routes objects to byte ranges in immutable HOGG packs. This preserves byte
deduplication across names and versions. A header has no separate typed
fingerprint or companion field in the release.

CLI release inspection reads the complete manifest and launch settings without
resolving file metadata or contacting file providers. Workspace verification
checks every connected native repository independently and strictly verifies
every present metadata copy and its objects within that root. A reference absent
everywhere is reported as unverified; the private inventory catalog does not
declare ownership. Present corruption or missing objects cannot be hidden by
cache or another repository's healthy copy. Counts describe references rather
than copies. Bare
verification checks current draft references. Checked and unchecked counts
keep partial integrity checks from being mistaken for full availability proof.

Current workspace launch settings have a separate owned native snapshot and
read-only `entrypoint` / `entrypoint show` CLI views. The snapshot reads private
settings without inspecting sources or constructing a release, so unavailable
source files do not prevent inspection. Its strings survive
workspace edits and closure. Explicit `entrypoint set NAME` and `entrypoint clear`
actions separate mutation from inspection; setting requires literal arguments or
an explicit `--no-args` choice. Rejected legacy setters leave settings intact.

Explicit consumer metadata reads and repository verification can still use
HTTP(S). Ordinary show, select, import, replacement, status, diff, preview, commit,
and workspace verification do not need file-provider I/O. This is a workflow
guarantee, not a claim of remote availability or consumer downloadability.

The initial public format uses version-1 schemas. Development metadata schemas,
identifiers and incompatible private state are rejected without migration.

City of Heroes assets need archive-specific metadata as well as payload bytes.
The [HOGG version-10 specification][hogg] defines raw/compressed payload lengths,
file checksums, and opaque cached-header DataList values. It is the source for
the repository specification's explicit mapping to HOGG fields.

Publisher captures complete logical source bytes, including any prefix also
used as a cached header. The separate header object shares its raw SHA256 path whenever its bytes match.
Canonical file metadata authenticates the concrete recipe, resolved size, and
header checksum independently of object deduplication. Local automatic selection follows the actual
`pigGetHeaderData` extractor in CoX's
`libs/UtilitiesLib/src/utils/piglib.c`: length-prefixed resource formats, a
big-endian `.bgeo` variant, and the fixed `.lm2` prefix. The companion
`pigShouldCacheHeaderData` update heuristic lists `.wtex` and `.dcache`, but the
extractor has no rule for them. Publisher follows the extractor's supported
extensions, with exact extension matching and logical bytes inspected before
compression. It retains its own existing 16 MiB/source-length bounds.

Asset compression primarily prepares the representation already needed inside
a HOGG. The publisher performs that compression once so every client can insert
the original stored stream directly, saving client-side compression work.
Assets use [RFC1950 zlib](https://www.rfc-editor.org/rfc/rfc1950.html) when it
reduces size by default. An author can explicitly choose never to compress a
particular ingestion request. Subsequent requests use automatic defaults unless
explicitly overridden; the repository identifier records only actual encoding.
Raw storage therefore does not reveal whether compression was disabled or
simply did not reduce size. Equal resulting records retain equal identities
regardless of the private preference. Logical-content verification still decodes
and checks those bytes; it does not replace the stored stream or require
recompression.

Loose files stay raw as a format policy: there is no HOGG
compression step to prepare for their installation. Their representation and
HTTP content coding remain separate concerns. The logical MD5 supplies the
game's checksum metadata; SHA256 supplies stored-object and fingerprint
identities. A recipe is authoring guidance; the launcher uses the
exact declared opaque header bytes.

## Separate headers with reuse of already verified bytes

Separate header objects are a format choice serving the product
requirements. They keep file records bounded, permit independent header acquisition,
and share the existing content-addressed object model. They introduce no inline
encoding or size threshold. A header-only operation can fetch a small header
without reading a potentially large payload.

The [OCI embedded-content discussion](https://github.com/opencontainers/image-spec/blob/main/descriptor.md#embedded-content)
identifies the fixed round-trip cost of fetching small blobs. For a launcher
already decoding and verifying a payload, Publisher can avoid another header
request without embedding bytes in the release. Collect the first declared
header-size bytes during that pass, and reuse them only after the complete
payload and the candidate header's size and SHA256 have been validated.

The declared header object remains authoritative. If the prefix differs,
resolve that object normally instead of substituting bytes or rejecting an
otherwise valid opaque header. If only the header is needed, fetch it directly;
do not read or decode a whole payload merely to avoid the header request.

The CLI launcher implements prefix reuse during normal payload verification.
Reuse across changed metadata can perform an additional logical verification
pass to obtain the target version's header. Explicit repository verification
still checks referenced objects, including the separately stored header. These
operations serve different purposes: installation can reuse verified bytes,
while repository verification checks the referenced objects in its providers.
The optimization preserves the exact declared header selection.

## Channels and publication order

Git references name objects independently of immutable object contents.
[Git's reference model](https://git-scm.com/book/en/v2/Git-Internals-Git-References)
provides the relevant distinction for channels and immutable named releases.

Publisher commit creates a release without moving a channel. Operators can
inspect a new release before choosing it for a test or live channel. Reusing a
release name fails before publication, preventing an accidental overwrite or a
misleading rerun under the same identity.

Objects are transferred first, then releases, then channel
pointers. This ordering makes the common deployment straightforward with static
hosting and an ordinary transfer tool. It is not a cross-host transaction.
A stopped publication can require restoring or rebuilding from known good state.
No publication journal, rollback coordinator, or automatic resume is needed for
this operating model. Temporary writes and collision checks provide inexpensive
protection against ordinary publishing mistakes.

Channels may carry an optional display object independently of the selected
snapshot. Literal names and URL descriptors support presentation; icon
descriptors require a URL. Optional refresh_seconds sets the refresh interval,
with omission/zero disabling periodic refresh. Pointer updates preserve a
valid existing display object so publishing a new selection does not erase
presentation settings. The desktop launcher fetches names and PNG icons
separately from release acquisition.

## CLI launcher and verified installation

`publisher-launcher` materializes one complete target in a separately owned
installation directory. Its inputs include a base document, optional ordered
overlays, an installation root and file-repository subscriptions.
Keeping these inputs separate from authoring workspaces lets a client install
a release without opening an authoring database or inheriting a publisher's
repository connections. Indexes are optional consumer configuration that can
combine those inputs. The CLI installs content; the desktop launcher records
the selected channel only after successful verified completion, then offers
Play with launch arguments and entrypoint rechecking.

The private implementation under [launcher/](../launcher/) separates source
resolution, installation orchestration, saved inventory, native filesystem
operations, and archive handling. `launcher_core` composes a static build of
Publisher's existing codecs, transport, and verification with piggle's stored
archive writer. The installed C/C++ SDK keeps its existing public interface;
installer helpers remain private. Building a static core adds compilation and
executable size, while keeping private cross-module calls out of the shared
library's exported API. The launcher uses the existing pinned dependencies.

### Resolve one target and reuse verified content

Source resolution detects channel or snapshot schema from each native file or
HTTP(S) document. Conventional channel paths imply a release collection root;
relocated channels need an explicit root. A channel is read once, and its exact
resolved snapshot remains fixed through installation and retries. Resume a
pending installation before resolving a new channel selection. Source and
subscription options are supplied on each invocation. The transaction saves
the effective snapshot and local progress.

Consumer overlays use the existing release codec. The launcher orders
entries by name digest and layer, keeping the first placement and last
version. An author can supply a replacement without knowing the game's
HOGG layout. This also avoids requests for superseded metadata and objects.
The base alone controls launch settings. These rules are independent of
the publisher's operations for editing a draft.

Overlay indexes keep separate channel lists so two publishers can both
offer a channel named `live`. Shared file roots follow subscription order
even when a player changes the channel load order. The desktop saves the
ordered selection and checks source identities on update. A private Play
record binds that selection to a verified installation generation.

Composed snapshots are private installation targets. They never replace
a retained base channel snapshot. A new update with overlays requires live
sources. Recovery uses the journaled target, then compares the current
selection against the completed target before granting Play.

Retained canonical metadata permits exact-version reuse without another
metadata request. A completed inventory records verified destinations by
native identity, size, and modification and change timestamps. Routine updates
may reuse a verification result only for the same version in the same
location while those observations match. Archive membership and entry metadata
still determine whether edits are needed. A matching HOGG checksum alone does
not establish exact stored bytes. Repair reads every target payload and
replaces damaged content using exact published bytes.

The installer indexes previous records by fingerprint and by payload SHA256.
Payload reuse across different fingerprints additionally requires matching
stored length, encoding, logical size, and logical MD5. This allows a header or
recipe change, renamed resource, or archive move to reuse unchanged stored
bytes. The target header is verified or acquired separately. When network or
native provider reads are needed, the same ordered, absence-only fallback rules
apply independently to each resource.

Piggle receives accepted raw/zlib streams and explicit opaque cached headers.
Its stored writer avoids recompression and header inference, preserving the
[HOGG mapping](repository-specification.md#43-hogg-version-10-materialization-profile).
Backend size limits are checked before packing. Empty archive groups produce
valid empty HOGGs. New or relocated archive payloads are checked for stored
length and SHA256, decoding, logical size and MD5, and header identity.

### Stage replacements before changing the installation

The installation operation has four phases:

1. Open the locked identity-bound inventory and recover any pending update.
   For a new update, resolve the source, authenticate target metadata, and
   preflight physical destinations and backend limits.
2. Prepare changed destinations, retaining durable checkpoints while the old
   installation is still available.
3. Persist the activation decision before removing or replacing owned paths.
   Publish the prepared destinations using guarded archive operations and
   atomic file moves or replacements.
4. Verify changed contents, retained destination observations, archive
   membership, and obsolete-path removals. Publish the complete inventory and
   retire the transaction.

Every required source must remain available locally through preparation.
An old archive can contain bytes needed by another destination, including
swaps between archives. Keep such bytes in the old archive until all affected
destinations are prepared durably.

Routine in-place archive edits use changed bytes and archive metadata.
A tightly packed legacy HOGG may need growth that relocates retained data or
requires a replacement. An unreadable archive can also require a complete
rebuild. The launcher accounts for the space needed by each replacement.

Loose payloads are validated and decoded incrementally into the staged file.
The launcher combines small HTTP downloads into shared ranges and reads large
loose payloads through 8 MiB windows in memory. It checks the stored bytes and
decoded contents before activation. Raw downloads resume from a durable
prefix. An interrupted compressed download restarts at the beginning of that
file.

Activation is atomic per destination. An interruption after it begins can
leave a partial installation. A retry rolls the durable decision forward to
the same snapshot before choosing a new target. Before activation, a user may
discard pending work.

### Ownership and recovery are private installation state

Physical ownership covers loose paths and whole archive destinations. An asset
name inside a HOGG is never a loose filesystem path to remove. Existing
unmanaged files at required destinations are verified. Matching loose files and
whole HOGGs are adopted with their existing contents. Conflicting files and
archives are replaced with verified staged content. Removal of obsolete
destinations is limited to owned files and empty launcher-created directories.

The `<installation>/.launcher` directory holds a versioned JSON inventory,
accepted metadata and snapshot, transaction journal and staging, and an
exclusive OS process lock. Its identity is bound to the native installation
directory. The top-level `.launcher` path is reserved for this control state.
The installation and private state must share a filesystem for atomic
activation. Local Windows drive paths are supported. UNC installation roots
are outside the current implementation.

The pending transaction retains the prior inventory and the selected target.
Newly planned paths become owned upon successful installation. Before
activation, record the observed destination and staged file identities.
Recovery claims a newly published path only when the staged identity matches.
Unexpected changes to unmanaged destinations during staging cause a conflict.
Directory ownership records distinguish directories created by the launcher
from pre-existing directories.

Retained directory handles anchor native operations, reject link/reparse
traversal, and support identity checks. Parent handles remain live around
piggle's native-path calls and are validated before and after use. Cleanup of
private staging requires both the exclusive lock and validated installation
identity. Keep transaction-owned staging available until the update completes
or is safely discarded.

Inventory saves remove stale regular temporary names and create a new file
exclusively before flushing and atomically replacing the selected state file.
This avoids truncating an outside file through a hard link at a temporary name.
Failures after publication or a durability request can have partial effects;
the caller must retain recovery state rather than infer rollback from an error.
The complete inventory is selected only after installed-content verification.
Unlike tree memoization, this ownership state is required to safely manage an
existing installation.

## Disposable memoization and a narrow public protocol

[SQLite indexes](https://sqlite.org/queryplanner.html) support keyed memo
lookups without walking unrelated cached files. Tree configuration and cache
have separate lifetimes: deleting the cache costs recomputation on future
explicit requests, while losing release-workspace state loses an unpublished
draft. Opening a tree checks its configuration and schema without validating
every cached row.
Opening a release workspace similarly validates schemas and fixed settings
without walking the working selection or baseline. Each operation validates the
reference rows it reads. Preview and publication validate the complete working
selection; publication checks edited keys before making a manifest visible.
This keeps startup independent of the number of selected files while preserving
strict validation at the point the data matters. Fixed baseline settings remain
part of opening checks. An obsolete authoring provider table is ignored rather
than migrated; consumers choose providers independently.

The GUI presents publication as a primary draft action and one review footer
button, **Verify and publish**. Pending editor changes require explicit saving
before that action becomes available. A private read transaction freezes review
content, its comparison, and a canonical content hash. Publication acquires its
write transaction before reading the draft and native connections, checks that
hash, verifies every present native copy, and publishes the same frozen content.
A changed draft refreshes the review and requires another deliberate click.
Missing native metadata remains an external reference with a visible count;
invalid available copies fail. The public commit operation keeps its
metadata-only contract, with its snapshot also protected by a write transaction.
Both publication paths advance the baseline from the snapshot they publish.
After the final cancellable publication event, completion does not consult
cancellation again. A late private-state error preserves a separate indication
that the immutable public manifest already exists and its name is consumed.

One array call saves cache updates in one transaction automatically. This
avoids per-file tree-cache commits without a separate batch mode or
caller-managed transaction. Failure rolls back memo updates but may leave
immutable output.
Successful catalog updates from earlier files remain when memoization rolls back.
Cancellation ends at the final save boundary; a late signal cannot turn a
completed operation into reported failure. A no-cache override performs the
same ingestion without tree-memo reads or writes; repository-catalog updates
still occur.
Cache errors remain errors until the caller explicitly chooses that override.
Failures before capture starts report no public versions written; private cache
creation may still have occurred. Once capture starts, diagnostics conservatively
allow for immutable output remaining.

Memoized reuse checks source identity, size, and time and confirms public
metadata and object presence. It is not a source content hash or full object
verification. No-cache addition forces recomputation; explicit version
verification checks object integrity. These distinctions are visible in API
and CLI contracts rather than hidden freshness guarantees.

Independent same-machine writers can share immutable storage. A writer losing
a final-path creation race validates the winning resource and accepts identical
content; it never overwrites conflicting bytes. Separate trees retain their
own small cache indices. Network filesystem coordination is deferred.

Each native file repository maintains a private
`.publisher/repository.sqlite3` catalog of added exact versions and their Last
added dates. Direct captures, uncached tree additions, and cache hits all refresh
one row per canonical name/version. File names sort canonically; versions of
one file sort by an independently committed sequence, newest addition first.
The sequence preserves recency when additions share a timestamp. Dates are UTC
Unix milliseconds and remain outside immutable metadata and identities.
The catalog survives process and source changes, but it is not an ownership or
verification index. A missing catalog is empty; listing does not backfill it
from public metadata or filesystem dates. Back up the catalog to retain its
dates and recency independently of disposable tree memoization.

Public consumers need only static metadata, objects, and manifests. SQLite is
not a public query service. Complete manifests retain their 256 MiB document
budget, with checked allocation arithmetic and no separate entry-count cap.

## Guardrails proportional to the workflow

The design validates individual names, exact identities, lengths, canonical-name
uniqueness, source stability, and immutable release names. Publication does not
walk cross-entry ancestry relationships or reject overlaps between loose and
archive destinations. Assets sharing an archive destination are grouped there;
platform or backend layout problems can be reported by the launcher when it
materializes each target. Launchers keep ownership separate from logical archive
entry names,
so an absent archived resource never becomes a reason to delete an unrelated
loose file. Published arguments remain literal arrays.

These checks support explicit addition, ordinary removal, exact selection,
source-free status and preview, and a separate channel operation. Remote
retention coordination and cross-host publication recovery would impose
additional state and operational duties outside that publishing workflow.
The launcher's local ownership inventory serves the distinct requirement of
reconciling interrupted installations while preserving unrelated files.

[hogg]: https://github.com/Thunderspies/Piggle/blob/503e3cec60e7445e3d3a2218bd4e70da04cb6977/docs/hogg-v10-format.md
