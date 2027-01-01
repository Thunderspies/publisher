# Repository maintenance

The normal ingestion workflow stores explicit files beneath one asset root,
with SQL memoization by default. Release authoring uses a separate workspace.
The [README](../README.md) provides the basic workflow; the
[API contract](api.md) covers native ownership and failure rules.

## Import explicit asset files

For an existing i24 asset tree:

```sh
publisher tree init ../i24/data --repository ../i24-published/files
publisher --tree ../i24/data add bin/costume.bin \
  server/bin/monorails.bin
```

Use paths actually present in your checkout. Publisher derives canonical names
from their positions beneath `../i24/data`. It does not enumerate the tree,
choose generated outputs, or use an ignore file. Name compiled bins, geometry,
textures, or other intended runtime assets explicitly; authoring source data is
not included unless requested.

The output is an independent immutable file repository. Initial tree setup
writes `.publisher` settings but does not register or inspect every source.
Repeated additions consider only their named inputs. A source change does not
affect any stored version or release until explicitly added and selected.

For large imports, pass several files per command or use the array API below.
The CLI currently has no stdin-list or recursive mode. Windows command-line
limits therefore apply to each invocation. A future GUI can build explicit
request arrays without changing library semantics.

## Forced recomputation and capture options

```sh
publisher --tree ../i24/data add bin/costume.bin --no-cache
publisher --tree ../i24/data add bin/costume.bin --compression never
publisher --tree ../i24/data add bin/costume.bin --cached-header none
```

No-cache bypasses SQL memoization; it still uses configured output and the
same automatic defaults. Header/compression choices apply to this invocation,
without being remembered for the next one. Specify them again for a format
update that requires special handling. Default cache reuse checks source
identity, size, and timestamps, not fresh source hashes. Fully verify a stored
version independently when checking public output integrity.
Cache errors fail the command. Use an explicit `--no-cache` retry to bypass a
broken cache while retaining the same target and capture policies.

A multi-file failure returns no successful result array and rolls back cache
updates. Earlier immutable output and successful repository-catalog updates from
that command remain. Correct the input and retry; do not delete shared objects
to recover. Adding never modifies release selections, so failed ingestion cannot
partly edit a draft.
When capture has not started, diagnostics instead confirm that no public versions
were written. Private cache creation may still have occurred.

## Native file-array imports

The public C API accepts borrowed in-memory requests. A caller or GUI supplies
its own explicit list; Publisher does not require another input file or expose
its private SQL transaction:

```c
publisher_tree *tree = NULL;
publisher_ingestions *result = NULL;
publisher_error error = {0};
publisher_tree_request requests[] = {
	{"bin/costume.bin", NULL, PUBLISHER_COMPRESSION_DEFAULT},
	{"server/bin/monorails.bin", NULL, PUBLISHER_COMPRESSION_DEFAULT}
};
publisher_status status = publisher_tree_open("../i24/data", &tree, &error);
if (status == PUBLISHER_OK)
	status = publisher_tree_add(tree, requests, 2, 0, NULL, NULL,
		&result, &error);
/* On success, consume publisher_ingestions_data(result), with
 * publisher_ingestions_count(result) records. Copy values you retain. */
publisher_ingestions_free(&result);
publisher_tree_close(&tree);
/* Handle status/error through your application's normal error path. */
```

The fourth argument is `no_cache`: zero enables memoization; one forces
recomputation. A successful result owns its source, name, and exact version
strings independently of the tree. All requested cache updates share one
transaction automatically. Callers serialize operations on a tree handle;
independent trees may publish concurrently to one same-machine store.

Low-level `publisher_capture_version` accepts an explicit canonical name and
capture recipe and compression policy. The direct CLI addition below
calls this primitive without source bindings, memoization, or release side effects.
It records successful additions in the target repository's private catalog.

## Add files outside the asset tree

Executables, DLLs, configuration, and similar installation files can be stored
without initializing another tree:

```sh
publisher add ../i24/Game.exe --repository ../i24-published/files
publisher add ../i24/helper.dll --repository ../i24-published/files \
  --as plugins/helper.dll
```

A direct command accepts one source. The normalized filename supplies its
logical name, which `--as INSTALL_PATH` overrides. Relative source paths resolve
from the current directory. Capture writes a placement-neutral version with automatic compression and cached header detection.

Direct additions always read and recompute the source; `--no-cache` is optional
and redundant. They do not consult tree settings, retain source bindings, or
change any release selection. They update the repository's private inventory
with the exact version and Last added time. An identical re-add refreshes its
date and recency; tree additions do the same, including cache hits.
For raw, header-free capture use `--compression never --cached-header none`. Sources must be regular stable files outside the
target repository; directories and links fail. Do not combine direct add with
`--tree`, `--workspace`, or `--archive`.

An asset target remains data/resource-relative, without a `data/` prefix:

```sh
publisher add ../build/costume.bin --repository ../i24-published/files \
  --as bin/costume.bin
```

Human output shows the canonical name and exact version; JSON uses the same add
result array with `cached:false`. Repeating identical content returns the same
version, while changed content retains prior versions. Failure can leave
immutable output; correct the input and retry without deleting shared objects.

Choose these versions in a release workspace with the same active
file repository. Replace the version placeholders with the printed identifiers:

```sh
publisher init executable-release --repository ../i24-published/files
publisher --workspace executable-release select game.exe GAME_VERSION --loose
publisher --workspace executable-release select plugins/helper.dll DLL_VERSION --loose
publisher --workspace executable-release entrypoint set game.exe --no-args
publisher --workspace executable-release commit executable001
```

Use `select NAME VERSION --archive piggs/assets.hogg` to place a version in a
HOGG. Reselecting the same fingerprint with a different destination changes the
draft's layout. Every version can be used in either placement.

## Change an asset tree's repository

`tree init` is one-time setup, not a command to repeat before adding files.
Normal cached and no-cache additions use the already configured repository.
To deliberately reconnect an existing asset tree:

1. Stop authoring through that tree.
2. Back up and rename only `ASSET_TREE/.publisher/tree.json`, for example to
   `tree.json.backup`, preserving it until the new connection is checked.
3. Run `publisher tree init ASSET_TREE --repository NEW_FILE_ROOT`.
4. Add the desired files explicitly, then inspect the resulting repository.

Cache entries include their target repository, so old-store results cannot
be reused for the new store. Optionally remove the disposable tree SQL cache
to rebuild it through additions. Old public stores, versions, objects, and
published releases remain untouched. Previously selected release versions
do not change or move automatically.

Apply this procedure only to the asset tree's connection settings. A release
workspace's `.publisher/state.sqlite3` holds an authoritative draft: do not
remove or rename it as though it were disposable ingestion configuration.

## Compose and publish exact releases

```sh
publisher init releases-work --repository ../i24-published/files
publisher --workspace releases-work select bin/costume.bin VERSION
publisher --workspace releases-work commit maintained001 --dry-run
publisher --workspace releases-work commit maintained001
publisher --workspace releases-work verify maintained001
```

Replace `VERSION` with a complete 128-character identifier from addition.
Archive placement belongs to selection: `select NAME VERSION --archive PATH`
uses a safe `.hogg` destination. Without an override, existing placement is
retained or defaults to `piggs/assets.hogg`. Select loose placement with
`--loose` regardless of where or how the version was captured.

Release commit uses exact references even if source files have changed or
vanished. It validates structure without requiring every dependency to be
available locally. Verification reports available versions checked separately
from references whose metadata is absent in every connected native repository.
Each present copy is checked with its objects within its own repository; a
healthy copy elsewhere cannot hide missing/corrupt objects or metadata.
Read the unchecked count before
claiming a complete verification.

For automation, `add --json` emits a result array containing `source`, `name`,
`version`, and `cached`. Feed selected name/version pairs to workspace selection
through your application's JSON parser; the CLI does not parse shell expressions
or infer a latest version. Chain dependent commands with your shell's normal
failure handling so a failed addition does not publish an unintended draft.

Advanced direct publication accepts an already assembled complete manifest:

```sh
publisher commit maintained001 --manifest snapshot.json \
  --repository ../i24-published/releases
publisher show maintained001 --repository ../i24-published/releases
publisher channel set live maintained001 \
  --repository ../i24-published/releases
```

The manifest's name must match the requested release. Publication writes
`snapshots/NAME.bin` and never replaces an occupied release name. Use
`publisher show NAME --json` to inspect the manifest as JSON. For an existing
JSON publication, pass that manifest to `commit --manifest` to publish the
binary snapshot before deploying it with the matching tools. Channel publication
validates the target manifest but does not check file availability.

## Connect multiple authoring repositories

Keep private and public file stores in the same workspace without combining
their catalogs:

```sh
publisher --workspace releases-work repository rename default public
publisher --workspace releases-work repository add private ../private-files
publisher --workspace releases-work repository use private
publisher --workspace releases-work repository list --json
```

The active connection persists and controls GUI capture, browsing, and latest
overlays. A latest overlay uses that store's catalog,
retaining base entries absent there. Switching does not alter the draft or its
baseline. CLI tree/direct additions retain their existing explicit destinations.
Connections only register native directories: adding does not create content,
copy files, or configure hosting permissions. The first connection becomes
active; later additions preserve the current selection.

Names use the portable release/channel grammar. Rename connections with
`repository rename OLD NEW`. Remove an inactive connection with
`repository remove NAME` after explicitly selecting another. Removal deletes no
content and leaves exact release references intact. Verification includes all
connected stores regardless of the active selection. Back up workspace state to
retain connection names, paths, and selection; repository paths are absolute.
The sole connection may also be removed, leaving none. Verification then counts
all exact references as external; offline selection and publication still work.

GUI workspaces begin without repositories or a draft. Use the File repository
tab's creation wizard for managed storage inside the workspace, with optional
initial files. Completing the release wizard establishes a draft even if it is
empty. Both that presence and the active repository survive restart. Publishing
keeps the draft available for later edits; it does not clear the selection.

## Maintain packed file repositories

CLI workspace initialization uses a managed packed repository for an empty
root. The GUI repository creation wizard and
`publisher --workspace WORKSPACE repository create NAME` create managed packed
stores inside the workspace. Version-1 unpacked stores remain supported.

Captures in a managed store update the private inventory and stage content
under `.publisher/staging/`. Consumers can acquire only versions in the
published `catalog.bin`. The first pack forms a pinned base HOGG. Later packs
write new objects to immutable patch HOGGs. The catalog maps each stored
object to its byte range in a HOGG.

### Pack frequent changes to one or two files

Suppose you've already packed the base game and `releases-work/files` is the
active managed repository. Each time you want to share a build, add the
changed files and pack them together. This example updates just `Game.exe`.

```sh
publisher add ../i24/Game.exe --repository releases-work/files
publisher --workspace releases-work repository pack --dry-run
publisher --workspace releases-work repository pack
```

Review the dry run before packing. Each `repository pack` includes **all
pending versions** in that repository. Publisher reuses objects it already
stores, so only new content needs a new HOGG.

- To store successive versions of the same file in separate patch HOGGs,
  add and pack each build before adding the next.
- To group several versions in one patch, add each build and pack once.
- To keep only the final build, wait until it's ready before running `add`.

After packing, select the exact `VERSION` printed by `add` and give each
snapshot a new name. Earlier releases keep their selected versions.

```sh
publisher --workspace releases-work select game.exe VERSION --loose
publisher --workspace releases-work commit test001
```

`--loose` controls where the launcher installs the executable. Its content
stays packed in the repository. Deploy the packs and catalog before sharing
the snapshot.

### Share a work-in-progress patch

After packing the base, use `--wip` for builds you want testers to try
before choosing a permanent version. Each pack puts pending WIP versions
in private storage, separate from permanent patches. Consolidation skips
them. Re-adding identical content preserves the version's current status.

The first WIP capture upgrades the private inventory. Use a WIP-aware
Publisher on every machine that maintains this repository. Existing
launchers can still install the exported builds.

For example, add a changed executable and use the full fingerprint printed
by `add` in place of `VERSION`. Run `repository wip` to list WIP versions
and their status.

```sh
publisher add ../i24/Game.exe --repository releases-work/files --wip
publisher --workspace releases-work repository pack
publisher --workspace releases-work repository wip
publisher --workspace releases-work select game.exe VERSION --loose
publisher --workspace releases-work commit test002
publisher --workspace releases-work repository export-wip test002 \
  --output deploy/wip/test002
```

Use a new output directory for each build. The selected repository must
contain every version in the snapshot. Upload the directory contents to
`wip/test002/` directly under the permanent repository root, with
`index.json` last. The index looks for temporary content in `./` and
permanent content in `../../`. Leave the existing `catalog.bin` and
`packs/` in place. Each build works independently of earlier test builds.

For hosted builds, we recommend an R2 or S3 lifecycle rule that expires
**only the repository's `wip/` prefix**, for example after 30 days.
Configure it with your storage provider. Expired builds may become
unavailable to testers. Local WIP versions remain available for promotion
or export to a fresh prefix.

When a version is ready, promote its exact fingerprint. Promotion makes
that version eligible for consolidation and leaves other WIP versions
alone. Deploy the new permanent packs before the updated root catalog.
For a lasting release, promote all its WIP dependencies and publish the
snapshot outside the expiring prefix.

```sh
publisher --workspace releases-work repository promote VERSION
```

In the GUI, check **Work in progress** when adding files. Use **Export WIP
build** on **Published releases** to prepare a test build. On **File
repository**, filter by **WIP only**, expand the file, and choose
**Promote version** on the revision you want to keep.

### Consolidate small patches when you're done

You decide when to consolidate. Start with the defaults and review which
patches Publisher proposes to combine across the repository. The first
command only previews the plan. Replace `REVISION` with the revision it
prints to apply the reviewed plan.

```sh
publisher --workspace releases-work repository consolidate
publisher --workspace releases-work repository consolidate \
  --expected-revision REVISION --apply
```

Consolidation combines eligible patches into new HOGGs and updates the
catalog. It preserves the pinned base and all versions in the catalog.
Existing snapshots still work without republishing them. The launcher can
request the selected version's byte range even when the same HOGG contains
several versions of the file.

In the GUI, use **Pack pending versions** and **Consolidate** on the
**File repository** tab to review each operation before applying it.

For more control, `--small-layer-bytes` limits the live content of each
patch eligible for merging (default 64 MiB). `--target-layer-bytes` sets the
target size of each merged HOGG (default 256 MiB). These options apply only
to the current operation. Use the same values for preview and apply.

Publisher retains superseded packs for readers of earlier catalogs. Preview
which packs would expire before removing them.

```sh
publisher --workspace releases-work repository expire
publisher --workspace releases-work repository expire --apply
```

Only apply expiry after all readers of prior catalogs can finish and the new
catalog and its packs are fully deployed. Expiry is destructive; preserve
backups and ensure no needed content is lost.

### Retire or restore an exact version

Retirement is a separate decision from consolidation. Use the complete
fingerprint of the version you want to retire or restore.

```sh
publisher --workspace releases-work repository retire VERSION
publisher --workspace releases-work repository retired
publisher --workspace releases-work repository restore VERSION
```

Retirement makes that version absent from this catalog. It does not change
release manifests or affect other repositories that serve the same version.
Restoration is possible while the required objects remain available; if the
result reports staged restoration, pack the staged content to make it public.
Do not retire a version needed by a release unless consumers have another
source for it.

### Export an unpacked repository

A separate packed export can be made from an unpacked authoring repository
with its private inventory, without changing its file identities:

```sh
publisher pack seal --repository ../i24-published/files --output packed-files
publisher pack compact --output packed-files
publisher pack expire --output packed-files
```

A public-only unpacked mirror without its private inventory is not an export
source: listing and packing do not reconstruct inventory by scanning metadata.
The last two commands preview unless explicitly passed `--apply`. Exported
packs store raw object bytes under HOGG entries named by SHA256; catalog
routing and verified range acquisition are specified in the
[repository format](repository-format.md#10-packed-file-repository-catalog).
Use the packed root rather than its `packs/` directory in consumer config.

## Sharing, recovery, and backups

Configure multiple asset trees against the same external native store. Each
retains separate private settings/cache and can produce different exact versions
under the same canonical name. Reusing an immutable target validates identical
content; conflicting bytes fail. Sharing across network filesystems is deferred.

Transfer unpacked file objects/metadata or immutable pack files first,
then their catalog if packed, release manifests next, channel pointers last.
Retain old packs while old catalogs may still be in use. Hosting and transfer
tools remain external. Do not publish `.publisher`.
Back up source data, tree connection settings, release-workspace state, and
public output. Back up the repository's private inventory as well to preserve
Last added dates and recency. For managed packed stores, preserve the whole
private `.publisher/` directory, including staging and any local WIP packs
under `.publisher/wip/`. The inventory is independent of the disposable tree
memo and does not declare ownership for verification. Missing inventories list
no versions and are not reconstructed by scanning public files.
Explicit re-additions record new dates without changing immutable identities.
Stop authoring while making a consistent backup. A release draft is
authoritative state and cannot be discarded like the tree SQL memo.

Obsolete development schemas and tracking state are not migrated. Preserve
old repositories and unpublished drafts separately. Rebuild compatible version-1
publications by explicitly recapturing the sources, selecting the newly returned
fingerprints, then publishing snapshots and channels. A new compatible workspace
may import a compatible published snapshot; an obsolete snapshot is not a
migration source. Do not discard an authoritative old database as if it were
a disposable ingestion cache.
