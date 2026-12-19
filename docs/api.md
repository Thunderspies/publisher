# Publisher API contract

The public C11 header is `publisher/publisher.h`. C++17 callers can include
`publisher/publisher.hpp` and use the same procedural functions in namespace
`publisher`. The installed CMake target is `publisher::publisher`.
The [repository specification](repository-specification.md) and
[wire format](repository-format.md) define public bytes independently of this
SDK and its private state.

## Ownership, errors, and cancellation

Fallible operations return `publisher_status` and optionally fill caller-owned
`publisher_error`. Constructors clear output pointers on failure. Owned results
have matching free functions accepting pointer-to-pointer; freeing clears the
pointer. Accessor strings and arrays borrow their result's lifetime. Input strings
and arrays are borrowed through the call; retained configuration is copied.
Strings are UTF-8.

Serialize operations on each tree or workspace handle. Progress callbacks run on
the calling thread, must not reenter that handle, and request cancellation by
returning zero. Reentrant operations return BUSY. Independent trees may publish
concurrently to one same-machine native file store. Concurrent creation accepts
identical immutable output and rejects differing content. Network filesystem
sharing is outside this support contract.

Cache updates for one ingestion call are transactional. Failure or accepted
cancellation returns no result and rolls back those updates, although immutable
output can remain. Diagnostics distinguish failures before capture starts, when
no public versions were written, from failures that may leave immutable output.
Successful repository-catalog updates for earlier files also remain when the
tree cache transaction rolls back.
The private cache may have been created in either case. A retry safely reuses
valid output. The last cancellable
callback precedes saving the cache. No callback follows successful commit.
Release publication accepts cancellation before manifest visibility; after that
boundary, it finishes the private baseline update and preserves success. A late
database failure can leave a published release occupying its name; diagnostics
identify that outcome. These rules do not promise cross-resource crash recovery.

## Structured logging

The optional diagnostic callback exposes events from instrumented operations,
including expected repository lookup misses and the causes of failures.
Continue to use the returned `publisher_status` and optional `publisher_error`
as the operation result. Events can be emitted even when the error output is
NULL, and an operation may emit several events or none.

Register a `publisher_logger` with `publisher_set_thread_logger(logger)` on
the thread performing the operation. The logger contains a `publisher_log_fn`
callback and an opaque caller-owned `state` pointer. Registration returns the
previous logger, which can be restored after the operation. A logger with a
NULL callback disables delivery. The library does not open a log file itself.

The following C11 example writes a subset of each event to a stream.

```c
#include <publisher/publisher.h>
#include <stdio.h>

static void log_event(const publisher_diagnostic *event, void *state)
{
	FILE *stream = state;
	fprintf(stream, "%s %s %s %s\n", event->level,
		event->operation, event->reason, event->location);
}

void run_operations(void)
{
	publisher_logger previous = publisher_set_thread_logger(
		(publisher_logger){log_event, stderr});
	/* Invoke Publisher operations here. */
	publisher_set_thread_logger(previous);
}
```

Callbacks run on the calling thread. The launcher relays diagnostic events
from its download/staging workers to the thread running the operation.
Keep the callback state valid until the previous logger is restored.
Events are borrowed for the duration of the callback. Copy any data needed
after it returns. Callbacks must not reenter the operation or its context.
Their return type is void. Cancellation remains part of the progress callback
contract. Multiple independent calling threads may register separate loggers.

A `publisher_diagnostic` contains the following fields.

| Field | Meaning |
| --- | --- |
| `level` | `debug`, `info`, `warning`, or `error` |
| `operation` | Operation identifier, such as `http`, `filesystem`, or `read_version` |
| `reason` | Specific diagnostic identifier, such as `permission_denied` or `dns_failed` |
| `domain` | Origin of `native_code` (`errno`, `win32`, `curl`, `sqlite`, or `publisher`) |
| `status` | The associated `publisher_status` |
| `native_code` | Native subsystem code, when available |
| `http_status` | HTTP response code, or zero when unavailable |
| `location`, `resource` | Contextual display text, such as a repository URL, file path, logical name, or object digest |
| `version` | Exact file-version identity, when available |
| `repositories` | Number of configured repositories, when supplied by the operation |
| `required_bytes`, `available_bytes` | Byte counts supplied by the archive space check |

The level, operation, reason, and domain identifiers are static ASCII strings.
Display fields are bounded UTF-8 strings. URL credentials, query strings, and
fragments are removed from logged URL locations and resources. Unused context
fields are empty or zero. Consumers should allow additional identifiers and
interpret the fields together. For example, an HTTP 404 may be a debug event
during an ordered repository search, while `version_not_found` reports an
exhausted version search. An authorization failure or corrupt metadata stops
resolution according to the existing provider contract.

## Root-bound asset ingestion

`publisher_tree_init(root, repository, out, error)` requires an existing native
asset directory and a separately chosen, nonoverlapping native file-repository
root. It creates private `.publisher` connection settings without enumerating
assets. Repository paths resolve against the invocation directory and persist
absolutely; the asset root is supplied when opening, so its relative file names
survive moving the tree. `publisher_tree_open` reads configuration, not the full
cache. `publisher_tree_repository` returns the configured repository borrowed
until `publisher_tree_close`.

`publisher_tree_add(tree, requests, count, no_cache, progress, state, out, error)`
accepts a nonempty array of borrowed `publisher_tree_request` records:

- `path`: one explicit regular file, relative to the tree or contained absolute.
- `header_recipe`: optional explicit capture policy; NULL means AUTO.
- `compression`: DEFAULT or AUTO means automatic; NEVER skips compression.

Each path determines the canonical name through root-relative normalization.
Reject directories, unsafe names, outside-root paths, links/reparse traversal,
private `.publisher` files, duplicate canonical names within one request, invalid
policies, and invalid array sizes. There is no alias, recursion, persistent
capture set, source binding, remembered per-file policy, or ignore filter.
Inputs are checked before publication where practical; files can still change
later, and capture must detect observable changes during processing.

All tree and direct capture entry points store placement-neutral file versions.
Addition never changes release selections or publishes releases. On success, the owned `publisher_ingestions`
collection has one result per request in request order. Each
`publisher_ingestion` supplies source, canonical name, exact version, and `cached`
indicating memoized reuse. Use `publisher_ingestions_count`,
`publisher_ingestions_data`, and `publisher_ingestions_free`. Its strings survive
later operations and tree closure. Failed calls clear the result pointer.

The default SQL cache memoizes source observations and results for requested
paths and capture policies in the configured repository. It is disposable;
connection settings are separate and authoritative. Opening a tree and adding
one file must not inspect unrelated cached files. Cache hits use source identity,
length, and time observations, validate referenced metadata, and check required
public object presence. They do not freshly hash source content or fully verify
stored objects. Missing output triggers recapture; explicit version verification
checks content integrity.
Cache errors fail the operation rather than changing its mode. Callers can retry
with caching explicitly disabled.

Set `no_cache` to one to bypass memo reads and writes and recompute requested
sources. Zero enables caching; other values are invalid. Cache-disabled calls
use identical naming and policy rules and do not create/open the SQL cache.
Source observations are an optimization, not a guarantee against edits preserving
all observed attributes. Use cache-disabled addition when a fresh source read
is required. Both modes use the same low-level capture implementation and update
the repository catalog. Cached reuse also refreshes the recorded addition.

## Native repository inventory

Successful `publisher_capture_version` calls and tree additions maintain a
private inventory at `FILE_ROOT/.publisher/repository.sqlite3` for unpacked
repositories or under the private staging root for managed packed repositories.
Each exact name/version pair has one record containing canonical `name`, full
`version`, and `last_added_unix_ms`, a UTC
Unix-millisecond timestamp. Re-adding the
same version updates its date and recency, including tree cache hits; it does
not create another row or alter immutable metadata, objects, or identities.
Catalog writes are independent of the disposable tree memo. A catalog failure
fails the addition; immutable output already published may remain.

`publisher_list_versions(root, out, error)` reads this native catalog into an
owned `publisher_repository_versions` snapshot. It returns records sorted by
canonical name ascending and by an internal addition sequence descending within
each name, so equally timed additions retain their order. Use
`publisher_repository_versions_count`, `publisher_repository_versions_data`, and
`publisher_repository_versions_free`. Array entries and their strings borrow the
snapshot's lifetime; freeing clears its pointer. Failure clears the output.

Listing does not inspect sources, scan public metadata, verify file objects, or
fetch providers. A missing catalog returns an empty snapshot without creating
private state. Existing repositories are not migrated or backfilled from public
files or filesystem dates. Explicitly add files to record them. Back up the
catalog to retain dates and recency; verification does not use it to establish
ownership or decide whether a missing version was once local.

## Exact release workspaces

`publisher_workspace_init` creates a separate authoring directory with private
state and a `releases/` collection. `publisher_init_options.file_repository`
chooses its initial active native file root; NULL defaults to `WORKSPACE/files`.
An explicitly configured external root replaces that default, without creating an
unused local store. Consumer APIs receive their ordered file-repository roots
directly; workspaces do not configure them.

Workspaces retain zero or more named native authoring connections. Public and
CLI initialization create one named `default`; GUI creation starts without
repositories or a draft and creates no file-store directories. Names use the
portable release/channel identifier grammar. The active
connection controls GUI additions, browsing, and latest overlays. Connections do not set release audiences or replicate content. Exact
draft references may be selected from different repositories without retaining
repository locations in the draft or published release.

`publisher_workspace_repositories` reloads configuration and returns an owned
`publisher_repository_connections` snapshot in registration order. Its count,
data, and free accessors follow the existing snapshot conventions. Rows expose
`name`, absolute `path`, and boolean `active`; exactly one is active when the
list is nonempty. An empty owned snapshot is valid. Strings
borrow the snapshot and survive workspace edits and closure.

`publisher_workspace_repository_add` registers a name/path without creating
repository files. The first connection becomes active; subsequent additions
preserve the active selection. Relative paths resolve at the call; missing
directories are allowed, while URLs and existing nondirectories are invalid.
Duplicate names or normalized paths return CONFLICT. `repository_use` explicitly
selects a registered connection; `repository_rename` preserves position and
selection. Using the active name or renaming a name to itself succeeds.
`repository_remove` forgets a connection without deleting content. Removing the
sole connection leaves zero repositories. Removing an active connection among
several returns CONFLICT. Unknown names return NOT_FOUND.
Configuration changes are transactional, load current settings before mutation,
and preserve the draft, baseline, and public files. Failure preserves loaded
configuration as well as saved settings.

`publisher_workspace_repository` borrows the active absolute path until workspace
closure, even after switching or removing connections; a workspace with no
repositories, or NULL workspace, returns NULL. It
performs no allocation, I/O, or source inspection. It reads the handle's loaded
configuration; reopen, list, or successfully edit connections to observe another
handle's changes. Each operation pins its loaded configuration. Callers serialize
access with closure and copy paths retained beyond the workspace lifetime.

Opening a workspace validates its schema and fixed working/baseline settings
without scanning all reference rows. Operations validate reference rows they
consume: canonical TEXT names or imported name-digest keys, versions with no
embedded NUL, matching name hashes/digests, integer file kinds, and valid asset archives or NULL loose archives.
Status validates edited keys and their working/baseline rows; launch inspection
validates its selected executable. Preview and commit validate the complete
working selection, and commit validates edited keys before publishing a manifest.
Unrelated malformed references do not prevent opening or channel operations.
Malformed fixed baseline settings still prevent opening. Explicit removal can
delete a malformed reference without decoding its stored value.

The private connection list and active-root setting change together.
Malformed names, paths, duplicates, or an active root absent from that list
return INTEGRITY. Any obsolete `providers` table is ignored; new workspaces do
not create it. These native authoring connections are independent of consumer
provider APIs and do not restore removed initialization fields.

Draft presence is distinct from an empty selection. GUI creation defers the
draft until the release wizard is completed; an intentionally empty draft
remains editable after reopening. Import, successful selection, and publication
also establish presence. Publication retains the draft and advances its
baseline; removing its final selection does not remove the draft. Compatible workspaces retain their draft presence, including empty drafts. Read-only operations do not create one.

AUTO selection keeps its destination/default rules without repository I/O; verification counts references as external.
Latest overlays require an active repository and fail before draft changes
otherwise. The GUI disables that option while still allowing empty drafts and
base imports.

Initialize empty or import a release collection plus exactly one release/channel.
Resolve a channel once, copying the complete exact selection, archive layout,
and literal launch arguments as the initial working state and baseline. Import
fetches no file metadata/objects and creates no local publication of that release.

`publisher_workspace_select` validates the canonical name and exact version
locally, accepting unfamiliar versions without provider I/O. An explicit archive
with AUTO means HOGG placement. With AUTO and no archive, preserve a current
selection's placement, then use `piggs/assets.hogg` for a new selection. Use
LOOSE to choose the install root and a NULL archive. Moving the
entrypoint to an archive clears the launch settings in the same transaction.
A selection stores the name, exact version, placement kind, and archive.

Removing a selection changes future releases without deleting any source,
version, object, or historical release. Removing the selected executable also
clears launch arguments. Stored file versions are independent of all selections.
There is no implicit latest-version selection.

### GUI destination groups

GUI draft snapshots return an owned `archives` string list alongside selections.
It is the effective union of declared archives and asset destinations, including
empty HOGGs. The GUI lists Loose files first and then those HOGG groups. Creating
a draft without a base declares `piggs/assets.hogg` in working state while the
comparison baseline stays empty. Imported layouts are retained without adding
that default. Removing the empty default does not recreate it during reads or
reopening. These GUI conventions do not change public initialization or the
wire format's representation of explicit empty archives.

The private `GUI_ARCHIVE_ADD` operation declares an empty HOGG. Its removal
counterpart receives the complete confirmed membership, including canonical
names, exact versions and placement. A changed or incomplete membership returns
CONFLICT before mutation. Successful removal forgets the archive and its draft
selections together; it deletes no public files. Empty HOGGs need no membership
confirmation.

`GUI_SELECT_DESTINATION` applies one fixed kind and destination to a complete
selection batch atomically. An asset target must already exist; a loose target
has no archive. Exact names remain unique across destinations, so selecting an
existing name replaces or moves its one selection. Moving a selected loose
entrypoint into a HOGG clears its launch settings. Invalid input, cancellation,
or a failed selection rolls back the entire batch.

Version inspection identifies its scope in the request and completion. Active
scope reads only the selected repository. Workspace scope searches connected
native roots in registration order for draft details, continuing only on
absence. Draft detail placement comes from the current selection. Reads do not
capture, select, or switch repositories. No metadata in an empty connection list returns
NOT_FOUND. Scope, workspace, canonical name and full version identify a result
so a stale load cannot enter another detail view. Missing or corrupt metadata
does not prevent removing an exact draft reference.

Status compares the current draft with its baseline. Preview also validates the
requested release name and complete manifest without publication. Commit publishes
exact selections and advances the baseline; these operations never check source
files or invoke capture. They do not fetch metadata or require unfamiliar exact
references to be locally available. Commit never moves a channel. Release names
and channel names use the portable identifier grammar in the wire format.

The GUI composes verification and publication in its **Verify and publish**
action; the public commit API and CLI remain metadata-only. Its private review
captures a coherent draft and comparison with a content token independent of the
chosen release name. Publication holds a workspace write transaction from the
fresh snapshot through verification and baseline updates, and rejects a changed
token before verification. It checks every available native copy and reports
verified and unverified external reference counts. Missing metadata is allowed;
corrupt present metadata or missing required objects fail. Cancellation ends
after the final `publish` progress event, before manifest creation. Once the
manifest is visible, a later private-state failure reports that publication
completed and the name is consumed, so the GUI offers inspection and recovery
instead of a blind retry.

Entrypoint setting replaces the complete literal argument array. A native call
with zero arguments explicitly chooses none; clearing the entrypoint clears all
arguments. `publisher_workspace_launch_settings` returns an independent owned
snapshot, including when unset. Its strings survive later edits and closure.

## CLI results and diagnostics

Workspace `repository list`, `add NAME PATH`, `use NAME`, `rename OLD NEW`, and
`remove NAME` manage native authoring connections. List returns names, absolute
paths, and active status; JSON is an array of `name`, `path`, and boolean `active`
records. Existing direct `--repository PATH` commands retain their meaning.
CLI tree additions still use the tree's configured root; direct additions use
their explicit root independently of the workspace's active connection.

The normal commands use `--tree TREE` for ingestion or `--workspace PATH` for
release authoring; these options are mutually exclusive. Their default context
is the current directory. `tree init TREE --repository FILE_ROOT` configures a
source tree. `init WORKSPACE --repository FILE_ROOT` configures a separate release
workspace. `add FILE...` stores immediately, and `select NAME VERSION` chooses
an exact release entry separately.

For tree ingestion, SQL memoization is the default. `add --no-cache` bypasses it
without changing command shape, naming, capture defaults, or configured output
repository.
Options apply only to the explicitly named files in that invocation. File
arguments only are supported; the native array API supports large GUI imports.
`--` ends option parsing for literal operands beginning with `-`.

`add SOURCE --repository FILE_ROOT` directly stores one file without opening or
initializing a tree/workspace. SOURCE is relative to the invocation directory
or absolute. It writes a placement-neutral descriptor with the canonical-
normalized filename portion of SOURCE as its logical name. `--as INSTALL_PATH`
overrides that name. Capture options apply to this invocation without retaining
a source binding or policy. Use `--asset` or `--loose` only on release selection.
The direct command always recomputes, creates no tree memo or settings, updates
the repository catalog, and accepts `--no-cache` as redundant. It rejects
multiple sources, explicit tree/workspace contexts, and archive placement. It
shares existing native capture safety,
header/compression, cancellation, and immutable-output rules.

Human add output displays each canonical name and complete version. JSON add
output is an array of `source`, `name`, `version`, and boolean `cached` results.
Tree results use physical tree-relative source paths; direct results retain the
supplied SOURCE argument and always set `cached` false. Direct additions do not
select a release or change its launch settings. No success results are printed
after a failed multi-file addition. Human show prints the complete release
manifest with two-space indentation; JSON show preserves canonical bytes.
Current launch inspection reports its entire literal argument array without
modifying it.

`--json` results go to stdout; diagnostics are newline-delimited JSON records on
stderr, with `error`, `message`, `native_code`, and `http_status`. JSON selection
and change results are arrays. Verification reports `versions_checked` and
`external_references`; a successful response does not imply skipped references
were checked. Syntax errors exit 2, operational errors 1, accepted cancellation
130, and success 0. Successful irreversible publication is not reclassified by
a later signal.

Both the publisher and launcher CLI and GUI modes write error-level diagnostic
events to stderr as newline-delimited JSON, even without a log file. These
records carry the diagnostic fields above, a Unix timestamp, and a status
name. They supplement the existing operation-result errors. Consumers of
`--json` stderr must read records line by line and distinguish structured
events by their `level` field, progress by `progress`, and terminal errors
by `error`. Human mode also emits structured error events.

Set `PUBLISHER_LOG` to a writable file path to enable persistent event logging
in the publisher CLI and GUI or to select a custom launcher log destination.
See the [launcher guide](launcher.md) for launcher log locations and retention.
File logging includes all event levels and is independent of the `--json`
and `--progress` options.

`--progress auto|always|never` controls stderr progress. Auto detects a terminal.
Human frames use readable activity names and byte units without exposing internal
storage paths. A command-wide rate limit survives file and phase changes. JSON
progress preserves phase, path, completed, and total in a `progress` object.

Direct `show NAME VERSION --repository FILE_ROOT` and
`verify NAME VERSION --repository FILE_ROOT` inspect/verify stored versions.
`commit NAME --manifest FILE --repository RELEASE_ROOT` publishes an explicit
manifest without private workspace state. Direct release show and channel
set/list also accept `--repository RELEASE_ROOT`. These direct operations use
public repositories without retaining source bindings or workspace state.

## Metadata and capture

File names normalize separators and ASCII capitals while preserving non-ASCII
spelling. Unsafe individual names, duplicate canonical release entries, and
mismatched fingerprint bindings are errors. Publication does not check ancestry
or overlap among destinations; assets sharing an archive are grouped there.
Stored objects use SHA256; logical SHA256 and MD5 identify the decoded bytes,
with logical MD5 supplying the game archive checksum.

Concrete header recipes are NONE, FULL, PREFIX, U32LE, and U32BE. Header bytes
start at byte zero and remain in logical content. Length-word recipes use the
leading unsigned word plus signed adjustment as the complete header length.
Headers are bounded to 16 MiB and source length. AUTO is a local request policy,
resolved from canonical extension and current source bytes, never published.
NULL recipes mean AUTO; no previous request policy is inherited.

All captures use RFC1950 zlib when smaller under AUTO. NEVER skips compression. DEFAULT tree
requests resolve to AUTO. Actual representation enters identity. The capture
policy stays private.
Capture reads stable source bytes with bounded memory, computes hashes, and
stores objects followed by canonical metadata. For unpacked roots these are
public resources; managed packed stores stage them privately until packed.
Invalid header lengths report bounded source/name context. Automatic inference is not validation that a source
is a semantically valid game resource.

The low-level `publisher_capture_version` retains explicit source, canonical
name, recipe, and compression parameters for advanced native callers.
It stores immutable output without creating tracking or release state. Sources
must be outside the target native file repository. Direct CLI addition calls
this primitive. Tree ingestion shares the same capture implementation.

## Identifier and metadata codecs

`publisher_fingerprint_info` is caller-owned, statically allocated plain data:
`name_sha256[32]` and `metadata_sha256[32]`. Its native size is 64 bytes. The
identifier is their direct lowercase hexadecimal concatenation: exactly 128
characters, without a prefix or format byte. It encodes no handling metadata.

`publisher_fingerprint_encode_into` borrows its input and writes caller storage
without allocation or I/O. `required` includes the NUL terminator: 129 bytes.
A NULL buffer with zero capacity is a sizing request. Short capacity returns
CAPACITY, reports required, and leaves the buffer untouched. Other failures
set required to zero and leave the buffer untouched. Inputs and outputs must
not overlap. The allocating `publisher_fingerprint_encode` returns an owned
buffer whose byte count excludes its NUL; free it with `publisher_buffer_free`.
Both allocating output constructors clear their output pointer on failure.

`publisher_fingerprint_decode` borrows terminated text and fills caller-owned
storage, clearing it on failure. Invalid length, uppercase, nonhex characters,
and old prefixed encodings return INVALID. `publisher_fingerprint_validate_name`
checks a canonical name against the first digest without I/O; a mismatched
binding returns INTEGRITY. These helpers are reentrant and retain no input.

`publisher_file_info` supplies the common version fields, including the
canonical name, encoding, sizes, stored SHA256, logical MD5, logical SHA256,
and any cached-header checksum, size, and recipe. Placement is not a metadata
field. NONE has
a NULL header checksum and zero size. A non-NONE empty header has
SHA256(empty), zero size, and its
concrete recipe. PREFIX uses `prefix_size == header_size`; FULL and either
length-word recipe require zero prefix_size. AUTO is never valid in published
metadata.

`publisher_version_encode` emits exact canonical `publisher.file-version/1`
JSON, including its final LF. The logical SHA256 field is required and must
equal the stored SHA256 for a raw object. The encoder ignores the input
`version` field and clears the output on failure. The owned buffer
uses `publisher_buffer_free`; its byte count excludes an uncounted NUL.
`publisher_version_decode` requires exact canonical bytes, validates the schema
and fields, and derives both identifier halves. A non-NULL `expected_version`
must match or the operation returns INTEGRITY. Unsupported schemas return
UNSUPPORTED; malformed/noncanonical repository metadata returns INTEGRITY.
Invalid API arguments or identifier spelling return INVALID. Neither codec
performs I/O. The decoder returns an owned `publisher_version`; strings from
`publisher_version_info` borrow its lifetime and remain valid until
`publisher_version_free`, which clears the pointer. Failed constructors return
no result. The C++ header exposes the same procedural functions.

Header and compression policies are independent of future placement.
`PUBLISHER_ASSET`, `PUBLISHER_LOOSE`, and `PUBLISHER_AUTO` belong to release
selection rather than metadata or capture.

The publisher stores release snapshots under `snapshots/NAME.bin`. Binary
snapshots group raw fingerprints by archive and loose placement. The JSON
inspection form uses printable fingerprints in `archives` and `loose`.
The native release-entry view retains optional authoring hints: encode accepts
NULL names and AUTO kinds, while decode exposes the fingerprint name digest as
`name` and infers `kind` from placement. Imported drafts retain those digest
keys without fetching file metadata. Release comparisons match name digests.
`publisher_read_version` accepts NULL `name` for fingerprint-only lookup and
still authenticates the full metadata identity.

## Verification and compatibility

Workspace verification checks all connected native repositories independently.
A named operation validates one locally published release; a NULL release
checks current draft references. Every present metadata copy and all its objects
are verified strictly within the same root. Corrupt metadata or missing/corrupt
required objects fail even if another root has a healthy copy.
Each reference counts once as checked after all present copies pass, or once as
unverified if metadata is absent everywhere. The repository inventory does not
establish ownership; objects are never borrowed from another root to complete a
broken copy. Diagnostics identify the failing repository.
Aggregate `verify-local` and `verify-external` progress events start at zero,
with cumulative checked/unchecked counts in `completed` and unknown total.
A successful partial check does not establish consumer downloadability.

`publisher_read_version` resolves metadata through explicit ordered native or
HTTP(S) roots, validating identifier and canonical name without probing objects.
`publisher_verify_version` explicitly checks stored hashes, logical length,
logical checksums, zlib termination, and separate header objects. Only absence permits provider
fallback; corruption, permissions, transport errors, and cancellation stop.
These consumer APIs retain independent provider semantics.

Unpacked file roots contain `versions/IDENTIFIER.json` and `objects/SHA256`.
Packed file roots contain `catalog.bin` and `packs/SHA256.hogg`. Consumers
select the packed layout when a valid catalog is present and unpacked layout
when a catalog is absent, with no fallback to unpacked paths inside a packed
root. Catalog and range response failures are authoritative failures. A missing
native managed catalog also fails. Both layouts use identical canonical metadata
and object identities.

The sole file-version schema is `publisher.file-version/1`. Binary snapshots
and packed catalogs carry version-1 signatures. JSON release manifests and
channels use `publisher.release/1` and `publisher.channel/1`. Launcher indexes
use `publisher.launcher-index/2`, which supports roots for individual
channels. Obsolete development schemas are unsupported. Private tree,
repository inventory, release-workspace, and launcher state have distinct
identities. The publisher rejects incompatible development state. Preserve
old authoritative state and create a compatible workspace to keep old drafts.
See
[Maintainers](maintainers.md).
