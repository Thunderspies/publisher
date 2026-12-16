# Repository conformance examples

These fixtures supply exact bytes for independent Publisher and launcher
implementations. Read the [repository specification](../repository-specification.md),
[wire format](../repository-format.md), and [design rationale](../design.md).
The empty executable is test data, not a playable game.

Use `repository/files` and `repository/releases` as their corresponding roots.
Metadata lives at `versions/IDENTIFIER.json`. Payload/header objects live at
`objects/SHA256`, independently of names or metadata. Objects have no added LF;
canonical metadata and channels have one final LF. The snapshot is binary.
[vectors.json](vectors.json) is test data, not a public repository index. Its
`kind` and `archive` fields describe fixture release placement, not metadata.

Every ID has exactly 128 lowercase hex characters: name SHA256, then metadata
SHA256. No prefix, base32/base64, format byte, or separate header ID is used.
`metadata_json` includes the exact final LF used in hashing. The vectors were
calculated independently with SHA256/MD5 and the specified canonical JSON rules.

## `game.exe`

Release placement `loose`; encoding `raw`; logical size 0 bytes;
stored size 0 bytes.

Name SHA256: `34df7c50d648a2c997a656842aa10237a54870b47cf4a621cf58221d8f696e28`.
Metadata SHA256: `cdc437a222a356c52eafbce099ab85c01f8ad31e4d585b672e8871e83676f055`.

Complete identifier:

```text
34df7c50d648a2c997a656842aa10237a54870b47cf4a621cf58221d8f696e28cdc437a222a356c52eafbce099ab85c01f8ad31e4d585b672e8871e83676f055
```

Canonical metadata, followed by one LF:

```json
{"encoding":"raw","header":null,"logical_md5":"d41d8cd98f00b204e9800998ecf8427e","logical_sha256":"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855","name":"game.exe","schema":"publisher.file-version/1","sha256":"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855","size":0,"stored_size":0}
```

The payload SHA256 is `e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855`; logical MD5 is
`d41d8cd98f00b204e9800998ecf8427e`.
It has no cached-header object.

## `bin/header.bin`

Release placement `asset`; encoding `raw`; logical size 11 bytes;
stored size 11 bytes.

Name SHA256: `d98e81cd4e8c30749baa37a8a99bbf8de893e6d7bf46511517004088cca74c31`.
Metadata SHA256: `39ef3bd229b55e2909f0041e88fe67e890053f1c9c89e6706c2071af58e09b2d`.

Complete identifier:

```text
d98e81cd4e8c30749baa37a8a99bbf8de893e6d7bf46511517004088cca74c3139ef3bd229b55e2909f0041e88fe67e890053f1c9c89e6706c2071af58e09b2d
```

Canonical metadata, followed by one LF:

```json
{"encoding":"raw","header":{"recipe":{"mode":"prefix"},"sha256":"b5180223165af3583fd0724209986caf2a62692654b74c525027dda592404330","size":4},"logical_md5":"0dbe7c9ff20e3994482a9093fd237021","logical_sha256":"3da7019a9c6cc08cec34d12aa2ba7d4af23906c208d77fced0dc237dc805be6e","name":"bin/header.bin","schema":"publisher.file-version/1","sha256":"3da7019a9c6cc08cec34d12aa2ba7d4af23906c208d77fced0dc237dc805be6e","size":11,"stored_size":11}
```

The payload SHA256 is `3da7019a9c6cc08cec34d12aa2ba7d4af23906c208d77fced0dc237dc805be6e`; logical MD5 is
`0dbe7c9ff20e3994482a9093fd237021`.
Its separate raw header is 4 bytes, SHA256
`b5180223165af3583fd0724209986caf2a62692654b74c525027dda592404330`, with recipe `prefix`.
Header bytes remain in logical payload content.

## `bin/repeated.bin`

Release placement `asset`; encoding `zlib`; logical size 256 bytes;
stored size 12 bytes.

Name SHA256: `34c2f99875a7cf436c9a47d4d86050017943ab9e07039b5e7fb7aaecfd83b6bb`.
Metadata SHA256: `3e24a71aa80a7a28bb729b572d9fe892cca5b6c0cbabe2be7d50c69d33270cbf`.

Complete identifier:

```text
34c2f99875a7cf436c9a47d4d86050017943ab9e07039b5e7fb7aaecfd83b6bb3e24a71aa80a7a28bb729b572d9fe892cca5b6c0cbabe2be7d50c69d33270cbf
```

Canonical metadata, followed by one LF:

```json
{"encoding":"zlib","header":null,"logical_md5":"b3efb0eba6fbc059abb5a59e8e78e4fe","logical_sha256":"e075f2f51cad23d0537186cfcd50f911ea954f9c2e32a437f45327f1b7899bbb","name":"bin/repeated.bin","schema":"publisher.file-version/1","sha256":"523e08b298f54069521a9bb27211ca5110958bae80a465327c1dd9c28f21554a","size":256,"stored_size":12}
```

The payload SHA256 is `523e08b298f54069521a9bb27211ca5110958bae80a465327c1dd9c28f21554a`; logical MD5 is
`b3efb0eba6fbc059abb5a59e8e78e4fe`.
It has no cached-header object.

## `textures/雪.texture`

Release placement `asset`; encoding `raw`; logical size 3 bytes;
stored size 3 bytes.

Name SHA256: `e279c64aec59200dcf9758e28ea5c31c9ae591c2f48537339808526c1160775b`.
Metadata SHA256: `5997b3d9a5e8d447a2d650a70f621269ae80c6e1acc4cf3f4c7e397d1d3886ca`.

Complete identifier:

```text
e279c64aec59200dcf9758e28ea5c31c9ae591c2f48537339808526c1160775b5997b3d9a5e8d447a2d650a70f621269ae80c6e1acc4cf3f4c7e397d1d3886ca
```

Canonical metadata, followed by one LF:

```json
{"encoding":"raw","header":null,"logical_md5":"900150983cd24fb0d6963f7d28e17f72","logical_sha256":"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad","name":"textures/雪.texture","schema":"publisher.file-version/1","sha256":"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad","size":3,"stored_size":3}
```

The payload SHA256 is `ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad`; logical MD5 is
`900150983cd24fb0d6963f7d28e17f72`.
It has no cached-header object.

## Complete release and validation

[snapshots/example.bin](repository/releases/snapshots/example.bin) selects all
four versions. Three assets use `piggs/assets.hogg`; empty `game.exe` is the
loose entrypoint. Its arguments include spaces and an empty string; preserve
those literally. [channels/test.json](repository/releases/channels/test.json)
selects `example`.

1. Check ID length and lowercase hex spelling, and hash the literal canonical
   UTF-8 name for its first half.
2. Read `metadata_path`, require canonical JSON bytes, hash them including LF,
   and compare the second half. Require metadata name agreement.
3. Read `stored_path` and check exact bytes, length, and SHA256. Zlib is one
   complete RFC1950 stream without trailing bytes; verify decoded size, MD5,
   and SHA256.
4. Read a nonempty header's `header_path` independently and check size/SHA256.
   Never prepend header bytes or strip them from logical payload content.
5. Resolve channel and complete release. Publication of its exact references
   requires neither file metadata requests nor prior metadata cache entries.

Reject uppercase/wrong-length IDs, old prefixed tokens, altered name bindings,
noncanonical metadata, mismatched logical or metadata hashes, and corrupt objects.
Provider fallback applies only to absence. The compressed fixture fixes one
valid twelve-byte RFC1950 representation of 256 `A` bytes; another compressor
may create a different valid metadata/version ID. The Unicode fixture hashes
literal UTF-8 without normalization. Publication does not guarantee that every
combination of destinations can be materialized on every platform.
