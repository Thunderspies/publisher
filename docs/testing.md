# Publisher verification

Publisher uses public-contract unit tests and Cucumber acceptance scenarios.
Write expectations before implementation and observe a behavioral failure
before making the same assertions pass. Tests use the actual library and
isolated temporary workspaces and installations.

## Prerequisites

Install CMake 3.24 or newer, Ninja, Git, and a C++17/C11 toolchain. Initial
dependency downloads need network access. Dependencies are pinned through
CPM and are private to the Publisher build.

On Windows, enable `git config --global core.longpaths true` before cloning.
The conformance repository contains complete identifier filenames, which can
exceed the legacy total-path limit under ordinary checkout directories.

Acceptance tests additionally require Ruby, Bundler, and `patch`. Install the
locked gems from the repository root:

```sh
gem install bundler -v 2.6.9
bundle install
```

Use GCC or Clang for Linux builds. Run the MSVC presets from an x64 Visual
Studio developer prompt. For native MinGW builds use an x64 MinGW-w64
environment with GCC, G++, and Ninja on PATH, such as MSYS2 UCRT64. For MinGW
cross-builds from Linux, install the x86-64 MinGW-w64 GCC and G++ cross
compilers with POSIX threads. Keep Ruby, Bundler, CMake, Git, and `patch` on
PATH when running acceptance tests. Install the SDL display backend
development packages listed in the [CI workflow](../.github/workflows/ci.yml)
on Linux.

## Required checks

Use the matching configure, build, and test presets. The Debug presets
include both product suites and the separate runner infrastructure tests.
On Linux:

```sh
cmake --preset linux-debug
cmake --build --preset linux-debug
ctest --preset linux-debug -L '^infrastructure$'
ctest --preset linux-debug -L '^(unit|acceptance)$'
git diff --check
```

Run the infrastructure suite first. It checks failure propagation, empty
suites, undefined steps, child-process interruption, and cleanup. These
fixtures are separate from product coverage. Enabled product suites must
contain real tests and scenarios.

After building the Debug preset, focus on the launcher suites with:

```sh
ctest --preset linux-debug -R '^launcher_'
```

Review maintained C and C++ sources for the style and interface restrictions
in [CONTRIBUTING.md](../CONTRIBUTING.md). Upstream dependency sources retain
their own formatting. Verify dependency additions use standard CPM packages
and that any patches change build integration only.

## Build configurations

| Platform | Debug with all suites | Release with statically linked executables |
| --- | --- | --- |
| Linux | `linux-debug` | `linux-release` |
| MinGW | `mingw-debug` (native Windows) | `mingw-release` (Windows or Linux cross-build) |
| MSVC | `msvc-debug` | `msvc-release` |

Release presets disable testing. Windows executables use Windows system DLLs.
Linux desktop executables can load host display libraries at runtime. When a
statically linked glibc executable loads a shared library, the host needs the
glibc version used to link the executable.
For changes to suite selection, exercise the `BUILD_TESTING`,
`BUILD_UNIT_TESTS`, and `BUILD_ACCEPTANCE_TESTS` switches in local presets.
Disabled suites must not pull in their test dependencies.

The public consumer tests compile the installed headers as C11 and C++17,
then install Publisher into an isolated prefix and build a consumer using
`find_package(publisher CONFIG REQUIRED)`. Installation must exclude test
tools and dependency development files.

The C11 root-maintainer import and verification examples are also built and
exercised both in-tree and against the installed package. Their fixtures cover
UTF-8 paths with spaces, BOM/CRLF lists, retained old releases and versions,
canonical-name duplicates, empty lists, and failure without partial release
publication. These example executables are not installed as core CLI tools.

## Product coverage

Public API unit tests belong in `tests/unit/` and must be registered explicitly
in its CMake target. CLI and private launcher contract tests belong in
`tests/cli/` and use the `unit` label. Test ownership, output states, errors,
and important interaction between functions. Acceptance scenarios belong in
`features/`, with native steps in `tests/acceptance/`. Keep scenarios isolated
and describe observable publishing and installation outcomes.

The launcher suites in `tests/cli/launcher_*.cpp` exercise acquisition,
Piggle archive handling, native filesystem operations, saved inventory,
installation recovery, and the real `publisher-launcher` process. Launcher
BDD scenarios live in [launcher.feature](../features/launcher.feature), backed
by [native steps](../tests/acceptance/launcher_steps.cpp). They cover local
snapshots, HTTP channels, renamed snapshots, corrupt objects, and repeated
installation using verified local content.

Exercise these workflows and safeguards:

- Empty workspaces and complete editable snapshots, including placements and
  launch settings.
- Explicit local additions, source rebinding, independent capture history,
  exact selection, removal, and channels.
- Direct file/release/channel publication with no workspace database,
  explicit capture policies, independent verification, retained public content
  after tracking removal, and import into the ordinary authoring workflow.
- Persistent repository inventory, dated direct/tree/cache-hit additions,
  re-add ordering without duplicate rows, missing catalogs without backfill, and
  earlier catalog updates surviving a failed tree batch.
- Named native workspace connections, isolated private/public capture catalogs,
  persistent active selection, rename/removal without draft changes,
  incompatible private schema rejection, and concurrent configuration changes
  without lost updates.
- Active-repository browsing/latest overlays, preserved GUI draft editors during
  switches, and stale Add reviews or picker callbacks rejected before capture.
- GUI onboarding without repositories or a draft, managed repository creation
  with optional initial files, cancellation before creation, partial captures,
  and deliberate empty drafts surviving restart and publication.
- Centered explanations and version details at minimum window size, automatic
  metadata loading, and disabled empty Published navigation with hover guidance.
- Destination groups for loose files and HOGGs, explicit empty/default archives,
  imported layout preservation, fixed-destination pickers, unique moves, atomic
  batch failure, and complete unfiltered removal confirmations.
- Draft metadata from inactive repositories, placement-neutral selection, missing
  metadata with no connections, and stale scope/workspace/version completions;
  compact rows and bold group headings at both supported window sizes.
- Prominent draft publication, a fixed review footer at minimum window size,
  explicit saving of pending edits, frozen review content, and one verify/publish
  action with verified and external reference counts.
- Stale reviews, concurrent draft writers, corrupt-copy retry, early release-name
  rejection, cancellation before publication, and visible-manifest recovery after
  a private bookkeeping failure; public commit remains metadata-only.
- Complete releases above the former 100,000-entry/archive cap, canonical
  sorting and archive deduplication, checked allocation arithmetic, and the
  retained 256 MiB document budget.
- Exact two-hash hex identifiers, canonical JSON metadata and LF hashing,
  shared raw SHA256 objects, mandatory logical SHA256, automatic/explicit recipes,
  compression, and rejection of obsolete public schemas.
- Packed and unpacked roots with identical file-version identities, catalog
  parsing, retirement, consolidation, and exact HTTP byte-range acquisition.
- Release-name collisions, invalid individual paths, changing source files,
  corrupt objects, and cancellation.
- Ordered native/HTTP providers, exact missing-versus-corrupt behavior, and
  bounded reads and decompression in explicit consumer APIs.
- Launcher snapshot/channel resolution from local paths and HTTP URLs,
  explicit repository roots, canonical snapshot-name checks, complete request
  URLs, and progress output that omits URL credentials and query secrets.
- Loose-file and HOGG materialization, empty archives, unchanged precompressed
  payloads, opaque cached headers, content verification, and local object reuse
  across archive moves and header-only metadata changes.
- Complete installation updates, corruption repair, file/directory transitions,
  adoption and replacement of unmanaged destinations, preservation of unrelated
  files, installation locks, directory identity and link checks, interrupted-apply
  recovery, and final verification before readiness.
- Workspace verification of every connected native root independently, counting
  references once and rejecting corrupt copies or missing objects even when a
  healthy duplicate exists elsewhere.
- Workspace schema/settings checks on opening and strict reference validation
  when consumed, including baseline rows, edited keys, and launch selections.
- Sequential CLI additions, canonical-name collision warnings, retained work
  after partial failure, JSON Lines diagnostics, and absolute-source rebinding
  after moving a source root.
- Logical selection renames retaining policies and old history, destination
  conflicts, frozen-reference rejection, executable argument retention, and
  rollback of failed private rename updates.
- Actionable release/channel naming errors, full argument-replacement feedback,
  advisory versus full previews, and cached-header path/length diagnostics.
- Release manifest inspection without file metadata, retired release-details
  argument errors, and source-error context with moved-source recovery guidance.
- Indented human manifests, canonical JSON output, and binary snapshot bytes.
- Deterministic command-wide human progress throttling, terminal line clearing,
  readable forced logs, unchanged JSON events, and cancellation while progress
  is throttled or disabled.
- Successful output ordering and clear errors after interrupted operations;
  tests do not require rollback or resumable publication.

Use loopback HTTP fixtures for transport and launcher download behavior.
These fixtures and the Cucumber wire server need permission to bind and connect
local sockets. Treat sandbox restrictions on loopback sockets as environment
limitations rather than product failures.

For the stable-base workload, construct a large release and change only a
few local sources. Assert request and I/O counts: initialization reads the
release without downloading payloads; replacing and selecting files uses local
fingerprints and capture settings; ordinary commits carry unchanged references
through without remote revalidation. Workspace verification checks connected
native output independently and counts absent-everywhere references without
consulting consumer providers. Release
inspection reads only the manifest, including launch settings, without resolving
file metadata or contacting file providers. Prefer these deterministic checks to
machine-dependent wall-clock thresholds.

## Local customization

Put special compiler settings, dependency source overrides, sanitizers, or
local Ruby paths in the ignored `CMakeUserPresets.json`. Inherit the closest
shared preset and give each local configuration its own build directory.
Define matching build and test presets. Multi-configuration generators also
need matching `configuration` values.

For example, inherit `linux-debug` and set `BUILD_ACCEPTANCE_TESTS` to
`false` for a unit-only build, or select local paths with `RUBY_EXECUTABLE`
and `BUNDLER_EXECUTABLE`. To include a default desktop launcher index,
set `PUBLISHER_LAUNCHER_DEFAULT_INDEX_URL` to an HTTP(S) URL in a local
preset. The Windows release workflow uses the repository variable of the
same name. An empty value leaves index selection to the user. Keep
machine-specific choices out of shared presets and do not commit user presets.

The Windows x64 `launcher_update` test uses a disposable executable to check
rollback, replacement, restart, and backup cleanup without contacting GitHub.

Report the exact presets and suites executed, their results, and any checks
that could not run. A successful compile alone does not establish publishing
or installation behavior.
