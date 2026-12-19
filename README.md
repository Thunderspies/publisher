This is a launcher, publisher, and game asset repository specification for City
of Heroes and possibly other games that use the Cryptic engine. The launcher is
designed to work out-of-the box with no dependencie and a small footprint. The
publisher is a tool and reference model for the asset repository schema. Assets
are stored in [PIGG][pigg] or [HOGG][hogg] format by the Cryptic engine, so
files are published as bundles in HOGG files, and the launcher can pack ranges
of files from a remotely hosted HOGG to the game client's runtime path. To use
HOGG files, the launcher and publisher use [Piggle][piggle], the very same
library that the public [City of Heroes code][coh] uses, so file access between
the publisher, launcher, game client, and server will always be lockstep.

The game asset repo is designed to catalog assets with content-addressable IDs
that are unique regardless of how they were produced or where they're hosted if
the content is the same. This allows City of Heroes content to be reproducible,
decentralized, and federated. The repo schema does not impose any specific
hosting or protocol requirements, so it can be tested locally, shared as a zip
file, stored in AWS S3 storage, or hosted directly off the machine it's
authored on with a simple HTTP service. The distribution design draws on Git's
content-addressed objects, OSTree's complete snapshots, and Nix's independently
configured caches. [Design rationale](docs/design.md)

The launcher can subscribe to multiple distributed file repos and release
channels at the same time, and make efficient range requests in each repo to
assemble a City of Heroes release to play. This is simplified for the user by
subscribing to repository and channel indexes that aggregate multiple sources
of assets and releases.

[pigg]: https://github.com/Thunderspies/Piggle/blob/948fc2bf661f6b200c801a20b3c21f123242b54e/docs/pigg-v2-format.md
[hogg]: https://github.com/Thunderspies/Piggle/blob/948fc2bf661f6b200c801a20b3c21f123242b54e/docs/hogg-v10-format.md
[piggle]: https://github.com/Thunderspies/Piggle
[coh]: https://github.com/Thunderspies/CityOfHeroes

# History

[Tequila][tequila], the City of Heroes launcher written by the Secret Cabal of
Reverse Engineers (SCoRE), was last released in 2016. Its version of SSL was
deprecated a year before its final release, making it vulnerable to
main-in-the-middle attacks. This is especially concerning for a launcher that
downloads and executes files. Additionally, Tequila didn't prevent a manifest
from pointing to an absolute file path, which made it posssible to delete,
modify, or create files anywhere on the system. These security concerns
inspired the development of a new launcher.

After SCoRE was coerced by the wider City of Heroes community to release the
game's source code, a new launcher called Cream Soda was promptly released as a
wholesale copy of Tequlia, but with the ability to launch manifests for other
private servers. A SCoRE dev known as Number Six accused Cream Soda of being a
trojan despite the code for it being public, but that's neither here nor there.
As a copy of Tequila, Cream Soda still had the same security vulnerabilities
from Tequila that Number Six would only later acknowledge years later after
SCoRE released a new launcher for the now rebranded Homecoming server.

For many years [Sweet Tea][sweattea], was the defacto launcher for
[Thunderspy][tspy], [Rebirth][rebirth], [Cake][cake], [Unity][unity], and more;
practically all but Homecoming. It addressed the previously mentioned
vulnerabilities in Tequila/Cream Soda, and brought all the servers together by
displaying them on one list that a player could browse and launch. Because
Homecoming was still the most established City of Heroes server at the time by
virtue of being a rebrand of the private SCoRE server that had already been
operating in secret for 6 years, Sweet Tea continued to use the Tequila-style
manifest to improve adoption by the greater City of Heroes community.

Since Thunderspy, Rebirth, and certainly Homecoming have now been individually
operating longer than retail City of Heroes was ever live, and have largely
stopped cooperating with each other, the value of supporing Tequila-style
manifests has been lost. The legacy Tequila format requires manifest
maintainers to pack assets into pigg files even if much of the content is
similar with other servers. Tequila launchers aren't designed to work
specifically with how the Cryptic engine packs assets and misses opportunities
for optimizations at the asset level since piggs must be downloaded and
validated wholesale.

Paired with the actively maintained [public City of Heroes repo][coh], this new
launcher, publisher, and repo schema was released to inspire new City of Heroes
modders and inspire collaboration by making content easier to share.

[tequila]: https://github.com/Thunderspies/Tequila
[sweattea]: https://github.com/Thunderspies/launcher
[tspy]: https://thunderspy.net
[rebirth]: https://play.cityofheroesrebirth.com
[cake]: https://evolution-newdawn.com
[unity]: https://cityofheroesunity.com

# Build and install

On Linux or Windows, install CMake 3.24+, Ninja, Git, `patch`, and a C11/C++17
toolchain (GCC or Clang on Linux, MinGW or MSVC on Windows). On Windows, run
`git config --global core.longpaths true` before cloning. The first build needs
network access for pinned dependencies fetched through CPM, including Piggle,
libcurl, zlib-ng, and SQLite. For desktop builds on Linux, install the SDL
display backend development packages for X11 or Wayland.
[Build prerequisites](docs/testing.md#prerequisites) · [CI package list](.github/workflows/ci.yml)

From the repository root, these commands build the desktop and command-line
tools and library on Linux, then install them into `./install`.

```sh
cmake --preset linux-release
cmake --build --preset linux-release
cmake --install build/linux-release --config Release --prefix ./install
```

Use `mingw-release` or `msvc-release` for Windows executables and install
from the matching build directory. Release executables link the project
libraries and compiler runtimes statically. Add `install/bin` to your PATH.
The desktop tools need a display and a supported system font such as DejaVu
Sans on Linux or Segoe UI on Windows.
To play a Windows client on Linux, configure Wine in the desktop launcher.

Each platform's Debug preset enables the full test suite, which also needs
Ruby and Bundler.
[Required checks](docs/testing.md#required-checks)

# What the tools do

- **Publisher** (`publisher`, or `publisher --gui` with a desktop build) captures
  explicitly chosen files as exact versions. Use a workspace to select those
  versions, choose loose or HOGG placement, verify the draft, publish a
  snapshot, and point a channel at it. The output can be served over static HTTP.
- **Launcher** (`publisher-launcher`) materializes a snapshot or channel into
  a game directory. Repeat `install` to update, or use `repair` to verify
  installed payloads and replace damaged data. Run `publisher-launcher`
  with no arguments to open the desktop launcher. On Windows, download
  `launcher.exe` to a writable folder and run it directly or add it to Steam
  as a non-Steam game. In **Options**, choose the game folder and add an
  index if needed, then use **Update** and **Play**. Choose **Help > View Log**
  to open the [current launcher log](docs/launcher.md#launcher-log).
- **Library** is for embedders building importers, verification tools, or
  release automation. Its C11 API and C++17 aliases cover capture, repository
  reads, verification, and release authoring. In CMake, use
  `find_package(publisher CONFIG REQUIRED)` and link `publisher::publisher`.
  [API contract](docs/api.md) · [C examples](examples/maintainer)

# Repositories, snapshots, and channels

- **File repositories** store exact file-version metadata and payloads. A version
  identifies a canonical file name and its exact metadata. Payloads and cached
  headers are addressed by SHA-256, so identical bytes can be shared. Repositories
  can serve individual objects or packed HOGGs with HTTP byte-range support.
- **Snapshots** specify the complete install, including exact versions, loose
  paths, HOGG placement, and optional launch settings.
- **Channels** are named pointers such as `live` or `test` that maintainers can
  move between snapshots.

The release collection holds snapshots and channels. The launcher gets file
repositories from its own configuration, usually an index. This lets a mod
author publish one complete snapshot while players fetch unchanged assets from
an independent i24 repository and new assets from the mod's own host.
[Repository specification](docs/repository-specification.md#11-federated-distribution)
· [Wire format](docs/repository-format.md)

# Quick examples

**Try an install.** From the source checkout, use the bundled fixture and an
unused install directory. The fixture installs four test files, including an
empty executable.

```sh
publisher-launcher install docs/examples/repository/releases/channels/test.json --install ./example-game --file-repository docs/examples/repository/files
```

**Publish one asset locally.** Start in a directory containing
`mod-data/bin/costume.bin` and use two new paths, `mymod` and `published-files`.
Replace `VERSION` with the identifier printed by `add`. The snapshot and channel
are written to `mymod/releases`.

```sh
publisher tree init mod-data --repository published-files
publisher --tree mod-data add bin/costume.bin
publisher init mymod --repository published-files
publisher --workspace mymod select bin/costume.bin VERSION
publisher --workspace mymod commit mymod001
publisher --workspace mymod channel set test mymod001
publisher-launcher install mymod/releases/channels/test.json --install ./game --file-repository published-files
```

For a mod based on an existing client release, initialize the workspace with
`publisher init mymod --repository published-files --from BASE_RELEASES --channel live`,
where `BASE_RELEASES` is the base release collection. [Base snapshot design](docs/design.md#full-editable-snapshots-for-a-stable-base)

## Further reading

**Before contributing, read [CONTRIBUTING.md](CONTRIBUTING.md)** for coding
style, dependency rules, and the required checks.

- [Launcher guide](docs/launcher.md) for indexes, updates, repair, and recovery.
- [Maintainer guide](docs/maintainers.md) for capture, packed repositories, and publishing.
- [Testing guide](docs/testing.md) and [repository examples](docs/examples/README.md).
