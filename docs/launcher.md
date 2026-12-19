# Install and play releases with the launcher

`publisher-launcher` downloads and verifies a complete channel or snapshot,
packs its assets into HOGG10 archives through piggle, and writes its loose files.
This guide is for people installing content from a maintainer's publication.
On Windows, you can download the standalone `launcher.exe` and
[open the desktop launcher](#use-the-desktop-launcher). To build from source,
see [build and install Publisher](../README.md#build-and-install). The examples
use the Linux command name `publisher-launcher`. On Windows use `launcher.exe`.
The CLI installs content without starting the game; the desktop
interface can update and play a selected channel.

Channels can include optional [display metadata](repository-format.md#7-channel-document).
The desktop launcher displays literal or fetched channel names and PNG icons,
and refreshes remote name/icon content according to its declared interval.
The CLI does not fetch presentation URLs.

## Install a release

Run the command from the parent of your existing or new `game` directory.
Use your maintainer's URLs in place of the example URLs below:

```sh
publisher-launcher install \
  https://example.org/mod/releases/channels/live.json \
  --install ./game \
  --file-repository https://example.org/mod/files \
  --file-repository https://example.org/i24/files
```

The command creates the installation directory as needed and keeps its private
state in `game/.launcher`. Success reports the selected release name, file
count, and archive count. A channel is resolved once for the entire operation.
The selected snapshot and any [enabled overlays](#apply-overlays) supply
the complete layout. Loose names are relative to `game`. Assets go inside
declared archives beneath `game`. Declared empty archives are created too.

Unpacked file repositories contain `versions/` and `objects/`; packed ones
contain `catalog.bin` and `packs/`. Both use the same version identities.
HTTP packed repositories must support exact identity-encoded byte-range requests
and 206 responses with matching Content-Range. The release collection contains
`channels/` and `snapshots/`. Releases contain exact identities without
provider URLs. Supply file roots in lookup order in an index or through
`--file-repository`.
When a resource must be fetched, metadata, payloads, and headers use independent
lookups starting at the first root. Only absence permits fallback; corrupt
content, authorization errors, and transport failures stop the operation. See the
[federation contract](repository-specification.md#11-federated-distribution).

## Choose a URL or local document

`SOURCE` is a binary snapshot, a JSON channel, or an explicit JSON release
manifest at an HTTP(S) URL or native file path. Relative paths resolve from
the command's working directory. The launcher identifies binary snapshots by
their signature and JSON documents by their schema.

To install the publication from the [README](../README.md), run from the parent
of `mymod` and `published-files`:

```sh
publisher-launcher install mymod/releases/channels/test.json \
  --install ./game --file-repository published-files
```

For a fixed snapshot instead of the channel's current selection:

```sh
publisher-launcher install mymod/releases/snapshots/mymod001.bin \
  --install ./game --file-repository published-files
```

A conventional `snapshots/NAME.bin` source must contain release name `NAME`.
A downloaded snapshot elsewhere can have any filename, such as
`downloaded-release.json`.

For `channels/NAME.json`, the launcher infers the release collection root and
reads `snapshots/RELEASE.bin` there. A copied channel outside that layout needs
an explicit root containing `snapshots/`:

```sh
publisher-launcher install downloaded-channel.json \
  --release-root https://example.org/mod/releases \
  --install ./game \
  --file-repository https://example.org/mod/files \
  --file-repository https://example.org/i24/files
```

`--release-root` can also override an inferred channel root. It does not select
file repositories. Local documents can use remote file roots, and remote
documents can use local file roots.

## List and install from indexes

An index is launcher configuration you can write by hand as JSON. To try one
with the bundled fixture, save the following as `launcher-index.json` in the
repository root.

```json
{
  "schema": "publisher.launcher-index/2",
  "file_repositories": ["docs/examples/repository/files"],
  "channels": {
    "test": "docs/examples/repository/releases/channels/test.json"
  },
  "snapshots": {
    "bundled": "docs/examples/repository/releases/snapshots/example.bin"
  }
}
```

From the repository root, list the available entries and install the `test`
channel into a game directory.

```sh
publisher-launcher list launcher-index.json
publisher-launcher install --index launcher-index.json --channel test \
  --install ./example-game
```

To select the fixed snapshot, use `--snapshot bundled` in place of
`--channel test`. For a channel outside the conventional `channels/NAME.json`
layout, add `--release-root ROOT` as in a direct channel install.

Use `publisher.launcher-index/2` as the `schema` value.
The top-level `file_repositories` lists shared roots. `channels` and
`snapshots` map names to document locations. The names follow the
[release and channel identifier
rules](repository-format.md#release-and-channel-identifiers) and can differ
from the document names. An omitted collection is empty. Use unique JSON keys
and the fields defined in the
[index format](repository-format.md#11-launcher-index).

A channel entry can supply its source and its own repositories. Put the
channel's content first and the common base in the shared list.

```json
{
  "schema": "publisher.launcher-index/2",
  "file_repositories": ["i24"],
  "channels": {
    "tspy": {
      "source": "releases/channels/tspy.json",
      "file_repositories": ["files/tspy"]
    },
    "rebirth": {
      "source": "releases/channels/rebirth.json",
      "file_repositories": ["files/rebirth"]
    }
  }
}
```

The index argument accepts an HTTP(S) URL or a native file path. A relative
index path is relative to the command's working directory. Entries in a local
index can be relative to its directory, absolute native paths, or HTTP(S) URLs.
Entries in an HTTP(S) index are HTTP(S) URLs or references resolved against the
final index URL after redirects. HTTP(S) file-repository roots are directory
URLs without query strings or fragments.

`list` shows resolved entry locations without fetching those destinations. Add
`--json` for an object with `ok`, `file_repositories`, `channels`, and
`snapshots` fields. A channel with its own roots appears as an object with
`source` and
`file_repositories` in JSON output. Other entries appear as location strings.
Both output modes omit URL credentials, query strings, and fragments.
Installation requests use the full resolved locations.

### Combine multiple indexes

If you have a second index, supply both locations in order.

```sh
publisher-launcher list launcher-index.json extra-index.json
publisher-launcher install \
  --index launcher-index.json --index extra-index.json \
  --channel test --install ./example-game
```

For `list`, supply each location as a positional argument or with `--index`.
The order on the command line applies to both forms. The launcher loads every
index before listing or installing and resolves each index's entries from its
own location.

For install and repair, the launcher searches these lists in order.

1. Any explicit `--file-repository` roots, in the order the flags occur.
2. The selected channel's roots, in their declared order.
3. Shared roots, in index input order and then in each index's array order.

Repeated roots retain their positions. The first definition of each channel
or snapshot name wins, including its repository list. A channel and a
snapshot can share a name. A direct install without overlay indexes uses
only the explicit roots.

## Apply overlays

An overlay is an ordinary release selected in addition to the base game.
Authors can publish a snapshot with just the files they want to add or
replace. Only subscribe to sources you trust. Overlays can supply programs,
DLLs and scripts even though the base entrypoint is protected.

**The first occurrence of a file determines its placement. The last one
determines its contents.** If the game puts `bin/costume.bin` in `data.hogg`
and two overlays supply it in `patch.hogg`, the last overlay's version goes
into `data.hogg`. The launcher skips `patch.hogg` if it has no new files.
An explicitly empty archive is still created. New files get the placement
chosen by the first overlay that supplies them.

Overlays cannot remove files by leaving them out. The base supplies the
entrypoint and literal arguments. The launcher ignores overlay launch
settings and rejects any overlay that changes the base entrypoint file or
puts it in an archive. A base without a launch command stays unplayable.

### Desktop subscriptions and load order

1. Open **Options > Overlays > Subscriptions**. Add index URLs or local
   paths. Use the up and down arrows to change repository search order.
2. Choose **Load order**. Select a channel from the dropdown and press
   **Add**. The dropdown lists channels that are not enabled. Both lists
   use the channel display name when available and its alias otherwise.
   Matching names within one index include the aliases in brackets.
   Matching names across indexes show the host and enough of the path
   to distinguish the sources.
   Local indexes show the filename and any needed parent folders. Hover
   over an enabled channel to see its source. If the visible sources are
   identical, the subscription number distinguishes them.
3. Move enabled channels up or down. The bottom channel wins conflicts.
   The cross button drops a channel from the order. Removing an index also
   drops its channels. **Cancel** abandons the edits.
4. Choose **Save**. This order applies to every game channel. Run **Update**
   or **Repair installation** to apply it. Play requires the installed order
   to match the saved selection, even after restarting the launcher.

If an index reassigns an enabled alias to a different source, review the
change and remove and add that channel again. Moving a channel to a new
release at the same URL works normally.

### Command line

Both `install` and `repair` accept repeated overlay options. To search the
textures index first and give its channel the last word on file versions, run

```sh
publisher-launcher install --index game.json --channel live \
  --overlay-index textures.json --overlay-index costumes.json \
  --overlay-channel 2:live --overlay-channel 1:live \
  --install ./game
```

Number only the `--overlay-index` arguments, starting at 1. Omit the number
and colon for a unique alias. Use `--overlay-snapshot [N:]NAME` for a fixed
snapshot. Use `list INDEX` to inspect an individual index. The desktop
picker lists channels only.

Mix these selections with `--overlay SOURCE` for a direct snapshot,
release JSON or channel. For a relocated channel, follow its selection
with `--overlay-release-root ROOT`. The usual `--release-root` applies to
the base. Repeat the selections in the desired order on each invocation.

```sh
publisher-launcher repair game/releases/channels/live.json \
  --overlay mods/releases/channels/night.json \
  --overlay patches/releases/snapshots/fix.bin \
  --file-repository game/files --file-repository mods/files \
  --file-repository patches/files --install ./game
```

Each exact lookup searches explicit `--file-repository` roots first, then
the selected channels' own roots, then all shared roots. Within each group
the base comes first, followed by overlay indexes in subscription order.
Selected channels from the same overlay index contribute their own roots
in load order. Every subscribed index contributes its shared roots, even
if none of its channels are enabled. Repeated roots keep their positions.

All supplied indexes must load for a live update. With enabled overlays,
new installations, updates, repairs and switches require live resolution of
the base and every overlay. Cached switching and `--offline` are unavailable.
Play still works offline for a completed, matching desktop installation.
Removing overlays and updating restores underlying files and removes
obsolete owned destinations. The result reports the base release name and
the combined file and archive counts.

An overlay install never replaces a cached base channel with a combined
snapshot. To switch back to a previously cached base offline, remove all
enabled overlays first.

## Use the desktop launcher

Save `launcher.exe` in a writable folder on Windows. Open it directly or add
it to Steam as a non-Steam game with no launch options. On Linux, run
`publisher-launcher` with no arguments. Commands such as `list`, `install`
and `--help` run in the terminal without opening a window. A build without
desktop support prints help when invoked without arguments.

Open **Options**, choose the game installation path, and save. If the build
includes a default index, it appears on first launch and whenever you save
or load an empty index list. To use only your own indexes, remove the default
and add your locations before saving. If the build has no default, add an
index URL or local path supplied by your maintainer. The CLI always uses
the sources you specify on the command line.

You can select an existing game folder. The launcher verifies and adopts
matching files and automatically replaces conflicting loose files and HOGGs
required by the selected release. When the launcher offers to migrate an
existing Sweet Tea folder, choose **Install normally** to proceed with the
standard installation workflow, or **Migrate** to reuse legacy PIGG data and
back up retired archives and replaced game files.

On Windows x64, the desktop launcher checks GitHub for a newer stable
release. Choose **Update launcher** to download `launcher.exe`, verify its
size and SHA-256 digest, and restart at the same path, even if you renamed
the file. Choose **Later** to keep using the current version. If replacement
or restart fails, the launcher attempts to restore the previous executable.

On Linux, set a Wine executable if the release entrypoint is a
Windows executable. Extra run arguments are appended to the release's literal
arguments. Select a channel and press **Update** to install its exact release.
When that update has completed and the installation has a verified entrypoint,
**Play** starts it using the installation directory as the working directory.
An installation known to be incomplete cannot be played. A previously completed
channel can be played offline, with its entrypoint rechecked; a fresh channel
lookup is necessary for an update. If an interrupted update resumes a pinned
release and the selected channel has moved, press **Update** again to install
and associate that channel's current release before using **Play**.

To inspect diagnostics for the current session, choose **Help > View Log**.
See [Launcher log](#launcher-log) for its location and how to preserve a copy
for troubleshooting.

## Update or retry an installation

Repeat `install` with the desired source and repository options, or the ordered
index locations and entry name, along with the installation directory. An
interrupted update resumes the exact combined target, including its
overlay versions, before reading channels again. Run the command again after
it completes to select any newer release or changed overlays.

The launcher saves verification records for installed destinations. Routine
updates reuse verification for a retained version in the same location while
the file identity, size, and change timestamps still match. A destination
modified outside the launcher is verified before its bytes are trusted.
Changed archives can reuse verified stored payloads, including entries moved
between archives.
Piggle preserves the published raw or zlib representation and opaque cached
headers. The launcher removes obsolete owned loose files and whole archives,
and each managed archive has exactly its target membership.

The launcher keeps completed staging and checkpoints when an update stops.
Retry with the same installation directory to continue. Before activation, a
retry may need repository access for remaining downloads. Once the activation
decision is durable, retry can finish the pinned release offline with a direct
source invocation. An indexed invocation still loads all supplied indexes and
resolves the alias before opening the installation state. If those indexes are
unavailable, supply the equivalent direct source and file-repository options
to resume instead. Wait for success before launching the game because an
interruption during activation can leave part of the new release installed.

Checkpointable Piggle batches resume HOGG payload writes from the last
durable checkpoint.

To abandon a pending update before activation starts, run
`publisher-launcher discard-pending --install ./game`. After the activation
decision, resume the update to completion.

The `game/.launcher` directory holds accepted metadata, ownership,
incomplete-operation records, and an exclusive process lock. Retain it for
future updates. Its state is bound to the native installation directory, so
copying the game directory with its state results in an identity mismatch.
Removing the state leaves existing game files unmanaged. A subsequent install
can verify and adopt matching files and replace conflicting files required by
the release. Previously owned files absent from the new release may remain
because their ownership records have been lost.

## Repair installed content

Use `repair` if the game reports damaged content or if you want to verify all
installed bytes. It accepts the same source and repository options as
`install`.

```sh
publisher-launcher repair mymod/releases/channels/test.json \
  --install ./game --file-repository published-files
```

Repair reads every target payload, including retained entries. It keeps healthy
local entries and fetches the exact objects needed to replace missing or
incorrect data. Keep the launcher state and the installed archives in place
while repairing so the launcher can reuse healthy content.

## Destinations and disk space

Use local filesystem storage. Windows installation roots must use a local drive
path; UNC installation roots are unsupported. The selected path may use a drive
mapping or directory link. Choose a named directory within the volume. The
launcher keeps its state in `.launcher` inside the resolved installation
directory on the same filesystem.

Links inside the installation can redirect a release destination to another
location within the installation. The launcher refuses links that escape it
and conflicting physical layouts.

Existing regular files at required destinations are eligible for adoption.
The launcher verifies matching files and HOGGs and records their ownership
without downloading their payloads again. Conflicting files and archives are
replaced automatically when the update is ready to activate. Unrelated files
are preserved, including screenshots and configuration files outside the
selected release's destinations. Future updates can remove adopted files that
become obsolete.

File/directory transitions can remove obsolete owned files and empty
launcher-created directories. An unmanaged file blocking a required parent
directory, or an unmanaged directory blocking a required file, causes an error.

The combined target determines which HOGGs the launcher installs. A
maintainer can group frequently changed assets into small HOGGs. Routine
HOGG updates edit the existing archive in place. A legacy archive that
outgrows its file tables can require moving existing data or writing a
replacement. Repair of an unreadable archive can also require a complete
replacement.

The launcher decodes and verifies loose downloads while writing the staged
output. Small files can share a temporary download range and large files
stream through 8 MiB memory buffers. Raw downloads can resume from a saved
prefix.
An interrupted compressed download restarts at the beginning of that file.
Allow space for staged files, temporary ranges, changed archive data, and
transaction metadata until activation finishes.

## Progress and scripting

`--progress auto` is the default and displays progress when stderr is a terminal.
Use `--progress always` for logs or `--progress never` to suppress progress.
Ctrl-C requests cancellation; an accepted cancellation exits with status 130.

Use `--jobs N` with install or repair to choose 1–16 download/staging workers
(default 4). Use 1 for serial operation.

Use `--json` for machine-readable results on stdout and diagnostic records on
stderr. Enabled progress also uses JSON records on stderr. URL credentials,
query strings, and fragments are omitted from displayed progress locations and
endpoint diagnostics; requests retain their original URLs.

| Exit status | Meaning |
| --- | --- |
| `0` | The command succeeded |
| `1` | Operational failure, such as a missing object or destination conflict |
| `2` | Invalid command syntax |
| `130` | Accepted cancellation |

`publisher-launcher --help` lists the available options. Successful installs
and repairs return `ok`, `release`, `files`, and `archives` in JSON mode.
Successful `discard-pending` returns `ok`. See [index listing](#list-and-install-from-indexes)
for the JSON fields returned by `list`.

## Launcher log

The desktop and command-line launchers automatically create a local
`launcher.log` in the user's Publisher application data directory. No
environment variable or logging option is needed.

| Platform | Default log file |
| --- | --- |
| Windows | `%APPDATA%\Publisher\launcher.log` (usually under `AppData\Roaming` in your user profile) |
| Linux | `~/.local/share/Publisher/launcher.log` |
| Linux with an absolute `XDG_DATA_HOME` | `$XDG_DATA_HOME/Publisher/launcher.log` |

The default log is reset each time the launcher executable starts, including
command-line invocations. It is shared by operations during that session.
It is stored in the user data directory independently of the selected
game installation and its `.launcher` state. Save a copy before restarting
the launcher if you need to preserve diagnostics from an earlier session.

To open the log in the desktop launcher, choose **Help > View Log**. The
launcher asks the operating system to open the current file with its
associated application. The same menu action opens a configured custom log
file. To locate the default file manually, choose **File > Open launcher
settings folder**, enter the path above in File Explorer on Windows, or open
the data directory with your Linux file manager. You can read the file with
a text editor. If the launcher cannot locate the file or initiate opening it,
it displays an error dialog.

For automation or troubleshooting, set the optional `PUBLISHER_LOG`
environment variable to a writable file path before starting the launcher.
A custom destination is opened in append mode and retains existing records
across launches. Its parent directory must already exist. Both default and
custom logs stop adding records when the next record would exceed 8 MiB.
There is no automatic rotation. Error-level diagnostic events also go to
stderr as JSON records in both desktop and command-line modes, even if the
log file cannot be written. The operation still reports its normal result
and errors.

The file contains newline-delimited JSON. Each line is a diagnostic record
with `timestamp` (Unix seconds), `level`, `operation`, `reason`, `domain`,
`status` (the name of the associated Publisher status), `native_code`,
`http_status`, and available location, resource, version, and repository
context. Archive capacity failures also include `required_bytes` and
`available_bytes`. See [structured logging](api.md#structured-logging)
for the individual fields.

These are representative reasons you may see in the log.

| Reason | Meaning |
| --- | --- |
| `permission_denied`, `sharing_violation` | Access to a local file or directory was denied, or another process prevents access. |
| `disk_full`, `quota_exceeded`, `insufficient_space` | A write failed for lack of space or a quota, or the archive update needs more space than is available. |
| `dns_failed`, `connection_failed`, `timeout`, `tls_failed` | A repository request encountered a name-resolution, connection, timeout, or TLS problem. |
| `http_status` | The server returned an unsuccessful HTTP response. Read `http_status` for the exact code, such as 403, 404, or 501. |
| `provider_miss`, `version_not_found` | A provider lacks the exact version, or the search across all configured file repositories was exhausted. |
| `object_not_found` | A required stored object could not be located. A debug-level event may be followed by a successful fallback or reuse of local data. |
| `invalid_metadata`, `invalid_response`, `checksum_mismatch`, `sha256_mismatch`, `md5_mismatch`, `validation_failed` | Metadata, transport validation, or file verification encountered a problem. |
| `selection_failed` | An overlay alias could not be resolved uniquely or its source changed. |
| `protected_entrypoint` | An overlay attempted to replace or move the base executable. |

Debug-level misses, including HTTP 404 responses from one repository, can
occur during a successful installation. Check the final installation result
and the surrounding log entries to distinguish these from an unsuccessful
lookup. A `version_not_found` event includes the exact version and number of
configured repositories. Where available, earlier records identify the
individual repositories searched.

Logs contain local paths and repository locations. URL credentials, query
strings, and fragments are omitted from endpoint records. Review the log
before sharing it with a maintainer, and include the error shown by the
launcher when reporting an issue. The log is local to your machine.

## Troubleshooting

| Reported problem | Next step |
| --- | --- |
| Channel needs `--release-root` | Supply the collection root containing its `snapshots/` directory. |
| Missing version or object | Check every required file-repository subscription and its root URL or path. |
| Integrity failure | Correct the corrupt provider copy; fallback does not skip corruption. Retry after correction. |
| Permission denied or sharing violation | Check that the launcher can read its inputs and write to the installation directory. Close programs holding the affected files. |
| Insufficient disk space or disk full | Free space on the affected volume. Check the log for required and available bytes when the archive space check fails. |
| DNS, connection, or timeout failure | Check your connection, repository URL, and whether the repository host is reachable. |
| HTTP 403 or another unsuccessful HTTP response | Check repository access and ask the maintainer to investigate the exact response code if needed. |
| File or directory blocks a required directory or file | Move the conflicting contents aside or choose another installation directory. |
| Installation is busy | Wait for the other installer to finish, then retry. |
| Invalid state or directory identity mismatch | Preserve the state and use its original installation directory, or start in a fresh directory. |

## Try the bundled fixture

From the repository root, with the installed executable on `PATH`, choose an
unused destination and run:

```sh
publisher-launcher install \
  docs/examples/repository/releases/channels/test.json \
  --install ./example-game \
  --file-repository docs/examples/repository/files --json
```

Expected stdout:

```json
{"ok":true,"release":"example","files":4,"archives":1}
```

The [conformance fixture](examples/README.md) installs three assets in
`example-game/piggs/assets.hogg` and an empty loose `example-game/game.exe`.
It is test data. After inspecting it, remove the disposable `example-game`
directory if you no longer need it.
