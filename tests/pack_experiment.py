#!/usr/bin/env python3
"""Compare loose and packed Publisher repositories over a local HTTP server."""

import argparse
from collections import Counter, defaultdict
from contextlib import contextmanager
from dataclasses import asdict, dataclass
import gzip
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path, PurePosixPath
import random
import re
import struct
import subprocess
import threading
import time
from urllib.parse import unquote, urlsplit
import zlib


MIB = 1024 * 1024
RANGE = re.compile(r"bytes=(\d+)-(\d+)\Z")
RESOURCE_NAMES = {"catalog.bin", "snapshots", "channels", "versions",
                  "objects", "packs"}


@dataclass
class Request:
    path: str
    kind: str
    status: int
    offset: int
    body_bytes: int = 0


def json_document(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, sort_keys=True, separators=(",", ":"))
                    + "\n", encoding="utf-8")


def read_json(path):
    return json.loads(path.read_bytes())


def read_catalog(path):
    data = memoryview(path.read_bytes())
    if data[:8] != b"\x89PCAT\r\n\x01":
        raise ValueError(f"Invalid catalog signature in {path}")
    pack_count, object_count, version_count, retired_count = struct.unpack_from(
        "<4I", data, 8)
    inline_routes = data[24] == 3
    if data[24] in (2, 3):
        offset = 25 + 514 * 44
        decoded = bytearray()
        for slot in range(514):
            count, size, stored, digest = struct.unpack_from(
                "<III32s", data, 25 + slot * 44)
            if not count:
                continue
            block = data[offset:offset + stored]
            if hashlib.sha256(block).digest() != digest or block[0] > 1:
                raise ValueError(f"Invalid catalog block in {path}")
            raw = zlib.decompress(block[1:]) if block[0] else block[1:]
            if len(raw) != size:
                raise ValueError(f"Invalid catalog block size in {path}")
            decoded.extend(raw)
            offset += stored
        if offset != len(data):
            raise ValueError(f"Invalid catalog length in {path}")
        data = memoryview(decoded)
        offset = 0
    elif data[24] == 1:
        data = memoryview(zlib.decompress(data[25:]))
        offset = 0
    elif data[24] == 0:
        offset = 25
    else:
        raise ValueError(f"Invalid catalog compression flags in {path}")

    def take(size):
        nonlocal offset
        value = data[offset:offset + size]
        if len(value) != size:
            raise ValueError(f"Truncated catalog in {path}")
        offset += size
        return value

    def number():
        value = 0
        for shift in range(0, 64, 7):
            byte = take(1)[0]
            value |= (byte & 127) << shift
            if byte < 128:
                return value
        raise ValueError(f"Invalid integer in {path}")

    packs = {}
    for _ in range(pack_count):
        pack = take(32).hex()
        packs[pack] = {"size": number(), "base": bool(number())}
    pack_ids = list(packs)
    objects = {}
    for _ in range(object_count):
        digest = take(32).hex()
        objects[digest] = {"pack": pack_ids[number()], "offset": number(),
                           "size": number()}
    versions = {}
    for _ in range(version_count):
        fingerprint = take(64).hex()
        versions[fingerprint] = bytes(take(number())).decode("utf-8")
        if inline_routes:
            for _ in range(2):
                if number():
                    number()
    retired = [take(64).hex() for _ in range(retired_count)]
    if offset != len(data):
        raise ValueError(f"Trailing catalog bytes in {path}")
    return {"packs": packs, "objects": objects, "versions": versions,
            "retired": retired}


def allocated_bytes(paths):
    total = 0
    for path in paths:
        for directory, _, names in os.walk(path):
            for name in names:
                try:
                    total += (Path(directory) / name).stat().st_blocks * 512
                except FileNotFoundError:
                    pass
    return total


def payload_paths(directory, pattern):
    for path in directory.rglob(pattern):
        if path.relative_to(directory).parts[0] != ".launcher":
            yield path


def hoggs(directory):
    return {str(p.relative_to(directory)): (s.st_ino, s.st_mtime_ns, s.st_size)
            for p in payload_paths(directory, "*.hogg")
            if (s := p.stat()).st_size}


def merged_ranges(ranges):
    merged = []
    for start, end in sorted(ranges):
        if merged and start <= merged[-1][1]:
            merged[-1] = (merged[-1][0], max(merged[-1][1], end))
        else:
            merged.append((start, end))
    return merged


def intersect_bytes(left, right):
    """Count unique bytes in the intersection of two sorted span lists."""
    i = j = size = 0
    while i < len(left) and j < len(right):
        a, b = left[i]
        c, d = right[j]
        size += max(0, min(b, d) - max(a, c))
        if b <= d:
            i += 1
        else:
            j += 1
    return size


class Server(ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, routes, delay, fault, frozen_catalog, before_pack):
        super().__init__(("127.0.0.1", 0), Handler)
        self.routes = routes
        self.delay = delay
        self.fault = fault
        self.before_pack = before_pack
        self.before_pack_error = None
        self.before_pack_lock = threading.Lock()
        self.catalogs = {}
        self.requests = []
        self.pending = 0
        self.condition = threading.Condition()
        for prefix, root in routes.items():
            catalog = (frozen_catalog if prefix == "files" and frozen_catalog
                       else root / "catalog.bin")
            if catalog.is_file():
                self.catalogs[prefix] = gzip.compress(catalog.read_bytes(),
                                                       compresslevel=3,
                                                       mtime=0)

    def open_pack(self):
        with self.before_pack_lock:
            if self.before_pack is not None:
                try:
                    self.before_pack()
                except Exception as error:
                    self.before_pack_error = error
                finally:
                    self.before_pack = None
            return self.before_pack_error is None

    def events(self):
        with self.condition:
            if not self.condition.wait_for(lambda: self.pending == 0, 10):
                raise RuntimeError("Timed out waiting for HTTP responses")
            if self.before_pack_error is not None:
                raise RuntimeError("Pack publication failed in flight") from self.before_pack_error
            return list(self.requests)


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_GET(self):
        with self.server.condition:
            self.server.pending += 1
        try:
            self.respond()
        finally:
            with self.server.condition:
                self.server.pending -= 1
                self.server.condition.notify_all()

    def header(self, status, size, content_range=None, encoding=None):
        self.send_response(status)
        self.send_header("Content-Length", str(size))
        self.send_header("Connection", "close")
        if content_range is not None:
            self.send_header("Content-Range", content_range)
        if encoding:
            self.send_header("Content-Encoding", encoding)
        self.end_headers()

    def respond(self):
        time.sleep(self.server.delay)
        path = unquote(urlsplit(self.path).path)
        parts = PurePosixPath(path).parts
        if (len(parts) < 3 or parts[1] not in self.server.routes
                or parts[2] not in RESOURCE_NAMES or ".." in parts):
            self.header(404, 0)
            return

        prefix, kind = parts[1:3]
        event = Request(path, kind, 404, 0)
        root = self.server.routes[prefix]
        target = root.joinpath(*parts[2:])
        fault = self.server.fault if prefix == "files" and kind == "packs" else None
        try:
            if kind == "catalog.bin" and prefix in self.server.catalogs:
                body = self.server.catalogs[prefix]
                event.status = 200
                self.header(200, len(body), encoding="gzip")
                self.wfile.write(body)
                event.body_bytes = len(body)
                return
            if kind == "packs" and not self.server.open_pack():
                event.status = 500
                self.header(500, 0)
                return
            if not target.is_file() or fault == "missing":
                self.header(404, 0)
                return
            total = target.stat().st_size
            start, end = 0, total - 1
            requested = self.headers.get("Range")
            content_range = None
            if requested and fault != "ignore":
                match = RANGE.fullmatch(requested)
                if match:
                    start, end = map(int, match.groups())
                    end = min(end, total - 1)
                if not match or not 0 <= start <= end < total:
                    event.status = 416
                    self.header(416, 0, f"bytes */{total}")
                    return
                event.status = 206
                event.offset = start
                reported_start = start + 1 if fault == "wrong-range" else start
                content_range = f"bytes {reported_start}-{end}/{total}"
            else:
                event.status = 200
            size = end - start + 1
            self.header(event.status, size, content_range)
            left = max(0, size - 1) if fault == "truncate" else size
            with target.open("rb") as source:
                source.seek(start)
                while left:
                    block = source.read(min(left, MIB))
                    if not block:
                        raise RuntimeError(f"Unexpected EOF reading {target}")
                    if fault == "corrupt" and not event.body_bytes:
                        block = bytes([block[0] ^ 1]) + block[1:]
                    self.wfile.write(block)
                    event.body_bytes += len(block)
                    left -= len(block)
        except (BrokenPipeError, ConnectionResetError):
            pass
        finally:
            with self.server.condition:
                self.server.requests.append(event)


@contextmanager
def serve(routes, delay=0, fault=None, frozen_catalog=None, before_pack=None):
    with Server(routes, delay, fault, frozen_catalog, before_pack) as server:
        worker = threading.Thread(target=server.serve_forever, kwargs={
            "poll_interval": 0.05,
        }, daemon=True)
        worker.start()
        try:
            yield server, f"http://127.0.0.1:{server.server_port}"
        finally:
            server.shutdown()
            worker.join()


def selection(snapshot):
    return set(snapshot["loose"]).union(*snapshot["archives"].values())


def required_objects(descriptors, versions):
    objects = {}
    for version in versions:
        info = descriptors[version]
        objects[info["sha256"]] = info["stored_size"]
        header = info["header"]
        if header and header["size"]:
            objects[header["sha256"]] = header["size"]
    return objects


def span_plan(catalog, objects, gap, maximum=64 * MIB):
    by_pack = defaultdict(list)
    for digest, size in objects.items():
        if size:
            locator = catalog["objects"][digest]
            offset = locator["offset"]
            by_pack[locator["pack"]].append((offset, offset + size))
    count = transferred = 0
    for ranges in by_pack.values():
        start = end = None
        for low, high in sorted(ranges):
            if start is not None and low - end <= gap and high - start <= maximum:
                end = max(end, high)
                continue
            if start is not None:
                count += 1
                transferred += end - start
            start, end = low, high
        if start is not None:
            count += 1
            transferred += end - start
    useful = sum(objects.values())
    return {"spans": count, "bytes": transferred, "overfetch": transferred - useful}


def transfer_metrics(events, wanted, catalog):
    kinds = Counter(e.kind for e in events)
    statuses = Counter(e.status for e in events)
    body = Counter()
    ranges = defaultdict(list)
    loose_objects = {}
    for event in events:
        body[event.kind] += event.body_bytes
        if event.kind == "packs" and event.status in (200, 206):
            pack = Path(event.path).stem
            ranges[pack].append((event.offset, event.offset + event.body_bytes))
        if event.kind == "objects" and event.status == 200:
            digest = Path(event.path).name
            if digest in wanted:
                loose_objects[digest] = min(wanted[digest], event.body_bytes)

    packed_useful = 0
    if catalog:
        expected = defaultdict(list)
        for digest, size in wanted.items():
            locator = catalog["objects"].get(digest)
            if locator and size:
                start = locator["offset"]
                expected[locator["pack"]].append((start, start + size))
        for pack, coverage in ranges.items():
            packed_useful += intersect_bytes(merged_ranges(coverage),
                                            merged_ranges(expected[pack]))
    return {
        "gets": sum(kinds.values()),
        "gets_by_type": dict(kinds),
        "http_statuses": dict(statuses),
        "body_bytes": sum(body.values()),
        "body_bytes_by_type": dict(body),
        "new_selected_stored_bytes": sum(wanted.values()),
        "new_selected_bytes_transferred": packed_useful + sum(loose_objects.values()),
        "pack_overfetch_bytes": body["packs"] - packed_useful,
    }


class Experiment:
    def __init__(self, args):
        self.args = args
        self.root = args.work_dir
        self.root.mkdir(parents=True, exist_ok=False)
        self.tmp = self.root / "tmp"
        self.tmp.mkdir()
        self.log = self.root / "commands.jsonl"
        self.log_requests = self.root / "requests.jsonl"
        self.env = dict(os.environ, TMPDIR=str(self.tmp), TMP=str(self.tmp),
                        TEMP=str(self.tmp))
        self.results = {"runs": [], "pack_operations": [], "checks": []}

    def save(self):
        json_document(self.root / "results.json", self.results)

    def run(self, cmd, expect=True, watch=()):
        argv = [str(arg) for arg in cmd]
        initial = allocated_bytes(watch) if watch else 0
        peak = initial
        start = time.perf_counter()
        with subprocess.Popen(argv, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, text=True,
                              env=self.env) as proc:
            while True:
                try:
                    stdout, stderr = proc.communicate(timeout=0.25 if watch else None)
                    break
                except subprocess.TimeoutExpired:
                    peak = max(peak, allocated_bytes(watch))
            elapsed = time.perf_counter() - start
            if watch:
                peak = max(peak, allocated_bytes(watch))
        with self.log.open("a", encoding="utf-8") as stream:
            stream.write(json.dumps({
                "argv": argv, "returncode": proc.returncode,
                "elapsed_s": elapsed, "stderr": stderr[-4096:],
                "stdout": stdout[:4096],
            }) + "\n")
        if (proc.returncode == 0) != expect:
            raise RuntimeError(f"Unexpected status {proc.returncode} from {argv}\n"
                               f"{stderr[-4096:]}\n{stdout[-4096:]}")
        return stdout, stderr, round(elapsed, 3), peak - initial

    def capture(self, source, author, name, size, revision=0, *,
                asset=True, texture=False, seed=None):
        seed = seed if seed is not None else f"{name}:{revision}"
        if texture:
            source.write_bytes((b"TESTHEAD" + b"patterns" * (size // 8))[:size])
        else:
            source.write_bytes(random.Random(seed).randbytes(size))
        cmd = [self.args.publisher, "add", source, "--repository", author,
               "--as", name, "--json"]
        if asset:
            cmd.extend(["--compression", "auto" if texture else "never"])
            if texture:
                cmd.extend(["--cached-header", "prefix", "--header-prefix-size", "8"])
        else:
            cmd.extend(["--compression", "never", "--cached-header", "none"])
        return json.loads(self.run(cmd)[0])[0]["version"]

    def pack(self, label, command, author, packed, extra=()):
        packed.mkdir(parents=True, exist_ok=True)
        argv = [self.args.publisher, "pack", command, "--output", packed]
        if author is not None:
            argv += ["--repository", author]
        argv += list(extra)
        before = hoggs(packed)
        print(f"{label} ({command})", flush=True)
        _, _, elapsed, peak = self.run(argv, watch=(packed, self.tmp))
        after = hoggs(packed)
        current = read_catalog(packed / "catalog.bin")
        disk = sum(record[2] for record in after.values())
        active = sum(pack["size"] for pack in current["packs"].values())
        self.results["pack_operations"].append({
            "label": label, "elapsed_s": elapsed,
            "additional_peak_disk_bytes": peak,
            "hoggs_written_bytes": sum(v[2] for k, v in after.items()
                                       if before.get(k) != v),
            "total_hogg_bytes": disk, "indexed_hogg_bytes": active,
            "catalog_bytes": (packed / "catalog.bin").stat().st_size,
            "indexed_packs": len(current["packs"]),
            "versions": len(current["versions"]),
        })
        self.save()
        return current

    def expire(self, packed):
        catalog = read_catalog(packed / "catalog.bin")
        live = {f"packs/{pack}.hogg" for pack in catalog["packs"]}
        before = hoggs(packed)
        obsolete = set(before).difference(live)
        if not obsolete or not live.issubset(before):
            raise AssertionError("Expiration test needs live and superseded packs")
        cmd = [self.args.publisher, "pack", "expire", "--output", packed]
        print("fixture-expiration-preview", flush=True)
        preview = json.loads(self.run(cmd)[0])
        expected_bytes = sum(before[path][2] for path in obsolete)
        if (preview["expired_packs"] != len(obsolete)
                or preview["expired_bytes"] != expected_bytes
                or hoggs(packed) != before):
            raise AssertionError("Expiration preview listed the wrong packs")
        print("fixture-expiration-apply", flush=True)
        applied = json.loads(self.run([*cmd, "--apply"])[0])
        if (applied["expired_bytes"] != expected_bytes
                or hoggs(packed) != {path: before[path] for path in live}):
            raise AssertionError("Expiration changed live packs or retained old packs")
        self.results["expiration"] = applied
        self.save()

    def verify_membership(self, target, snapshot, descriptors):
        expected_archives = set(snapshot["archives"])
        actual = {str(path.relative_to(target))
                  for path in payload_paths(target, "*.hogg")}
        if actual != expected_archives:
            raise AssertionError(f"Wrong installed archives for {snapshot['name']}")
        for archive, versions in snapshot["archives"].items():
            expected_names = sorted(descriptors[v]["name"] for v in versions)
            stdout = self.run([self.args.piggle, "list", target / archive])[0]
            if sorted(stdout.splitlines()) != expected_names:
                raise AssertionError(f"Wrong archive membership in {archive}")
        loose_names = {descriptors[v]["name"] for v in snapshot["loose"]}
        actual_names = {str(path.relative_to(target))
                        for path in payload_paths(target, "*") if path.is_file()}
        if actual_names != expected_archives | loose_names:
            raise AssertionError(f"Wrong loose files for {snapshot['name']}")
        for version in snapshot["loose"]:
            record = descriptors[version]
            with (target / record["name"]).open("rb") as file:
                digest = hashlib.file_digest(file, "sha256").hexdigest()
            if digest != record["sha256"]:
                raise AssertionError(f"Wrong installed bytes for {record['name']}")

    def install(self, label, launcher, snapshots, snapshot, target, file_repo,
                descriptors, *, prior=None, no_delay=False, extra_repo=None,
                fault=None, frozen_catalog=None, before_pack=None, expect=True,
                channel=None):
        routes = {"releases": snapshots, "files": file_repo}
        if extra_repo is not None:
            routes["extra"] = extra_repo
        before = hoggs(target)
        # Older baseline launchers store their files outside the target.
        sidecar = target.with_name(target.name + ".publisher-launcher")
        print(f"{label} ({snapshot['name']})", flush=True)
        with serve(routes, 0 if no_delay else self.args.delay,
                   fault, frozen_catalog, before_pack) as (server, url):
            extension = "bin" if launcher == self.args.launcher else "json"
            location = (f"channels/{channel}.json" if channel else
                        f"snapshots/{snapshot['name']}.{extension}")
            cmd = [launcher, "install", f"{url}/releases/{location}", "--install",
                   target, "--file-repository", f"{url}/files", "--json"]
            if extra_repo is not None:
                cmd.extend(["--file-repository", f"{url}/extra"])
            stdout, stderr, elapsed, peak = self.run(
                cmd, expect, watch=(target, sidecar, self.tmp))
            events = server.events()

        if expect:
            result = json.loads(stdout)
            if (result["files"] != len(selection(snapshot))
                    or result["archives"] != len(snapshot["archives"])
                    or result["release"] != snapshot["name"]):
                raise AssertionError(f"Wrong installed release report for {label}")
            self.verify_membership(target, snapshot, descriptors)
        elif not stderr:
            raise AssertionError(f"No diagnostic for {label}")
        catalog_path = frozen_catalog or file_repo / "catalog.bin"
        catalog = read_catalog(catalog_path) if catalog_path.is_file() else None
        wanted = required_objects(descriptors, selection(snapshot))
        if prior is not None:
            for digest in required_objects(descriptors, selection(prior)):
                wanted.pop(digest, None)
        metrics = transfer_metrics(events, wanted, catalog)
        after = hoggs(target)
        metrics.update({
            "label": label, "release": snapshot["name"],
            "elapsed_s": elapsed, "additional_peak_disk_bytes": peak,
            "installed_hogg_bytes_replaced": sum(v[2] for k, v in after.items()
                                                 if before.get(k) != v),
            "outcome": "installed" if expect else "failed as expected",
            "diagnostic": stderr.strip() if not expect else "",
        })
        self.results["runs"].append(metrics)
        with self.log_requests.open("a", encoding="utf-8") as stream:
            for event in events:
                stream.write(json.dumps({"run": label, **asdict(event)}) + "\n")
        self.save()
        return events

    def real(self, source):
        scratch = self.root / "real"
        output = self.args.i24_packed or scratch / "packed"
        releases = source / "releases"
        if self.args.i24_packed:
            catalog = read_catalog(output / "catalog.bin")
        else:
            catalog = self.pack("i24-seal", "seal", source / "public", output)
        descriptors = {key: json.loads(value)
                       for key, value in catalog["versions"].items()}
        snapshots = {group: json.loads(self.run([
            self.args.publisher, "show", f"i24-1-{group}", "--repository",
            releases, "--json"])[0]) for group in ("local", "client", "server")}
        client, server, local = (selection(snapshots[name])
                                 for name in ("client", "server", "local"))
        if client | server != local or not client & server:
            raise AssertionError("Real i24 client/server selections do not form local")
        if len(descriptors) <= len(local):
            raise AssertionError("The i24 pack dropped independent repository versions")
        uncaptured = local.difference(descriptors)
        if uncaptured:
            raise AssertionError(f"Missing {len(uncaptured)} i24 descriptors")
        self.results["i24"] = {
            "packed_repository": str(output),
            "archive_union": len(local), "shared_versions": len(client & server),
            "independent_versions": len(descriptors) - len(local),
            "range_plans": {
                group: {str(gap): span_plan(catalog, required_objects(
                    descriptors, selection(snapshot)), gap)
                    for gap in (0, 65536)}
                for group, snapshot in snapshots.items()
            },
        }
        self.save()
        for name in ("client", "server"):
            self.install(f"i24-cold-{name}", self.args.launcher, releases,
                         snapshots[name], scratch / name, output, descriptors,
                         no_delay=True)

    def fixture(self):
        Fixture(self).run()


class Fixture:
    def __init__(self, experiment):
        self.experiment = experiment
        self.args = experiment.args
        self.root = experiment.root / "fixture"
        self.root.mkdir()
        self.author = self.root / "author"
        self.packed = self.root / "packed"
        self.release_root = self.root / "releases"
        self.source = self.root / "source"
        self.descriptors = {}
        self.placements = {}
        self.base = {}
        self.groups = {}

    def add(self, name, size, revision=0, **options):
        version = self.experiment.capture(
            self.source, self.author, name, size, revision, **options)
        self.descriptors[version] = read_json(self.author / "versions" /
                                              f"{version}.json")
        self.placements[version] = ("asset" if options.get("asset", True)
                                    else "loose")
        return version

    def snapshot(self, name, selected, mixed=False):
        archives = defaultdict(list)
        loose = []
        for version in selected.values():
            info = self.descriptors[version]
            if self.placements[version] == "loose":
                loose.append(version)
            else:
                archive = ("piggs/bin.hogg" if info["name"].endswith(".bin")
                           and not mixed else "piggs/assets.hogg")
                archives[archive].append(version)
        snapshot = {"schema": "publisher.release/1", "name": name,
                    "archives": {k: sorted(v) for k, v in archives.items()},
                    "loose": sorted(loose), "entrypoint": None,
                    "run_arguments": []}
        manifest = self.root / "manifests" / f"{name}.json"
        json_document(manifest, snapshot)
        self.experiment.run([self.args.publisher, "commit", name, "--manifest",
                             manifest, "--repository", self.release_root])
        if self.args.baseline != self.args.launcher:
            json_document(self.release_root / "snapshots" / f"{name}.json",
                          snapshot)
        return snapshot

    def seed(self):
        for index in range(18):
            name = f"resource/{index:03}.asset"
            self.groups[name] = ("shared", "client", "server")[index % 3]
            size = (4 * 1024, MIB, 16 * MIB)[(index // 3) % 3]
            self.base[name] = self.add(name, size)
        for name, size in (("bin/hot.bin", 4 * MIB), ("bin/remove.bin", 4096),
                           ("bin/empty.bin", 0), ("resource/cached.asset", MIB)):
            self.base[name] = self.add(name, size, texture=name.endswith(".asset"))
        for name in ("resource/shared-keep.asset", "resource/shared-drop.asset"):
            self.base[name] = self.add(name, 4096, seed="shared payload")
        self.base["server-only/loose.dat"] = self.add("server-only/loose.dat",
                                                       4096, asset=False)

    def install(self, label, snapshot, target, packed=None, prior=None, **kw):
        launcher = self.args.launcher if packed is not None else self.args.baseline
        repo = packed if packed is not None else self.author
        return self.experiment.install(label, launcher, self.release_root,
                                       snapshot, self.root / target, repo,
                                       self.descriptors, prior=prior, **kw)

    def run(self):
        self.seed()
        catalog = self.experiment.pack("fixture-base", "seal", self.author, self.packed)
        initial = self.snapshot("fixture-local-0", self.base)
        initial_mixed = self.snapshot("fixture-mixed-0", self.base, mixed=True)
        subsets = {}
        for kind in ("client", "server"):
            selected = {name: version for name, version in self.base.items()
                        if self.groups.get(name, "shared") in (kind, "shared")
                        and (kind == "server" or not name.startswith("server-only/"))}
            snapshot = self.snapshot(f"fixture-{kind}", selected)
            subsets[kind] = snapshot
            self.install(f"fixture-loose-{kind}", snapshot, f"loose-{kind}")
            self.install(f"fixture-packed-{kind}", snapshot, f"packed-{kind}",
                         self.packed)
        shards = self.root / "sharded"
        sharded = self.experiment.pack(
            "fixture-shards", "seal", self.author, shards,
            ("--max-pack-bytes", str(24 * MIB)))
        for kind, snapshot in subsets.items():
            self.install(f"fixture-sharded-{kind}", snapshot,
                         f"sharded-{kind}", shards)
        self.experiment.results["fixture_base_plans"] = {
            layout: {
                group: {str(gap): span_plan(layout_catalog, required_objects(
                    self.descriptors, selection(snapshot)), gap)
                        for gap in (0, 65536)}
                for group, snapshot in subsets.items()
            }
            for layout, layout_catalog in (("single", catalog), ("sharded", sharded))
        }

        targets = [("loose-split", None, initial),
                   ("packed-split", self.packed, initial),
                   ("packed-mixed", self.packed, initial_mixed)]
        for target, repo, snapshot in targets:
            self.install(f"{target}-base", snapshot, target, repo)
        selected = dict(self.base)
        for step in range(1, 4):
            selected["bin/hot.bin"] = self.add("bin/hot.bin", MIB * (3 + step), step)
            if step == 1:
                patch_drop = selected["bin/hot.bin"]
            else:
                name = f"resource/added-{step}.asset"
                selected[name] = self.add(name, step * 4096)
            if step == 2:
                selected["resource/003.asset"] = self.add(
                    "resource/003.asset", 128 * 1024, step)
            if step == 3:
                selected.pop("bin/remove.bin")
                selected.pop("resource/shared-drop.asset")
            snapshot = self.snapshot(f"fixture-local-{step}", selected)
            mixed = self.snapshot(f"fixture-mixed-{step}", selected, mixed=True)
            self.experiment.pack(f"fixture-patch-{step}", "seal",
                                 self.author, self.packed)
            json_document(self.release_root / "channels/latest.json", {
                "schema": "publisher.channel/1", "release": snapshot["name"],
            })
            for target, repo, old in targets:
                current = mixed if target == "packed-mixed" else snapshot
                self.install(f"{target}-step-{step}", current, target, repo,
                             prior=old, channel="latest" if current is snapshot else None)
            targets = [(t, r, mixed if t == "packed-mixed" else snapshot)
                       for t, r, _ in targets]

        self.install("fixture-precompact-cold", snapshot, "before-compact", self.packed)
        self.retirement(snapshot, patch_drop)

    def retirement(self, latest, patch_drop):
        self.install("removed-but-retained", self.snapshot(
            "fixture-removed", {"bin/remove.bin": self.base["bin/remove.bin"]}),
            "removed-but-retained", self.packed)
        drop = self.base["resource/shared-drop.asset"]
        keep = self.base["resource/shared-keep.asset"]
        retired = self.snapshot("fixture-retired", {"resource/shared-drop.asset": drop})
        retained = self.snapshot("fixture-retained", {"resource/shared-keep.asset": keep})
        drop_list = self.root / "drop-list.txt"
        drop_list.write_text(f"{drop}\n{patch_drop}\n", encoding="utf-8")
        catalog_path = self.packed / "catalog.bin"
        before = catalog_path.read_bytes()
        old_catalog = read_catalog(catalog_path)
        old_digest = self.descriptors[patch_drop]["sha256"]
        retired_pack = old_catalog["objects"][old_digest]["pack"]
        stale = self.snapshot("fixture-stale-patch", {"bin/hot.bin": patch_drop})
        frozen = self.root / "frozen-catalog.bin"
        frozen.write_bytes(before)
        options = ("--drop-list", drop_list)
        self.experiment.pack("fixture-compact-preview", "compact", None,
                             self.packed, options)
        if catalog_path.read_bytes() != before:
            raise AssertionError("Compact preview wrote the catalog")
        def compact_in_flight():
            self.experiment.pack("fixture-compact", "compact", None,
                                 self.packed, (*options, "--apply"))

        self.install("stale-catalog", stale, "stale-catalog", self.packed,
                     frozen_catalog=frozen, before_pack=compact_in_flight)
        catalog = read_catalog(self.packed / "catalog.bin")
        if ({drop, patch_drop} & catalog["versions"].keys()
                or keep not in catalog["versions"]):
            raise AssertionError("Compaction retained the wrong exact versions")
        if (retired_pack in catalog["packs"]
                or not (self.packed / "packs" / f"{retired_pack}.hogg").is_file()):
            raise AssertionError("The prior pack must remain readable after catalog swap")
        shared = self.descriptors[keep]["sha256"]
        if shared not in catalog["objects"]:
            raise AssertionError("Compaction discarded a shared payload")
        self.install("fixture-compacted-cold", latest, "after-compact", self.packed)
        self.install("retired-exact-version", retired, "retired", self.packed,
                     expect=False)
        self.experiment.pack("fixture-seal-after-retirement", "seal", self.author,
                             self.packed)
        if {drop, patch_drop} & read_catalog(self.packed / "catalog.bin")["versions"].keys():
            raise AssertionError("A seal resurrected a retired version")
        self.install("retained-shared-object", retained, "retained", self.packed)
        self.federation(retired, retained, drop, keep)
        self.experiment.expire(self.packed)
        self.install("retained-after-expiration", retained, "after-expiration",
                     self.packed)

    def federation(self, retired, retained, drop, keep):
        other_author = self.root / "other-author"
        for name, expected in (("resource/shared-drop.asset", drop),
                               ("resource/shared-keep.asset", keep)):
            actual = self.experiment.capture(self.source, other_author, name, 4096,
                                             seed="shared payload")
            if actual != expected:
                raise AssertionError("Federated provider needs identical versions")
        other = self.root / "other-packed"
        self.experiment.pack("fixture-independent-provider", "seal",
                             other_author, other)
        events = self.install("federated-exact-fallback", retired, "federated",
                              self.packed, extra_repo=other)
        if not any(event.path == "/extra/catalog.bin" for event in events):
            raise AssertionError("Expected an exact lookup at the second provider")
        if (not any(e.path.startswith("/files/packs/") for e in events)
                or any(e.path.startswith("/extra/packs/") for e in events)):
            raise AssertionError("Metadata and payload resolution must be independent")
        for fault in ("missing", "ignore", "wrong-range", "truncate", "corrupt"):
            events = self.install(f"fault-{fault}", retained, f"fault-{fault}",
                                  self.packed, extra_repo=other, fault=fault,
                                  expect=False)
            if not any(e.kind == "packs" and e.path.startswith("/files/")
                       for e in events):
                raise AssertionError(f"{fault} did not reach a packed range")
            if any(e.path.startswith("/extra/") for e in events):
                raise AssertionError(f"{fault} incorrectly fell through providers")
        self.experiment.results["checks"].append(
            "release removal, compact preview/apply, stale catalog, retained shared "
            "object, exact fallback, retired fingerprint, invalid HTTP responses")
        self.experiment.save()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--publisher", type=Path, required=True)
    parser.add_argument("--launcher", type=Path, required=True)
    parser.add_argument("--baseline", type=Path,
                        help="schema-v1 launcher for flat comparison (default: --launcher)")
    parser.add_argument("--piggle", type=Path, required=True,
                        help="Piggle CLI used to independently list installed HOGGs")
    parser.add_argument("--work-dir", type=Path, required=True,
                        help="new directory on workspace disk")
    parser.add_argument("--i24", type=Path, help="local i24 distribution root")
    parser.add_argument("--i24-packed", type=Path, help="reuse a sealed i24 file root")
    parser.add_argument("--delay-ms", type=float, default=40)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--fixture-only", action="store_true")
    mode.add_argument("--real-only", action="store_true")
    args = parser.parse_args()
    if args.i24_packed is not None and args.i24 is None:
        parser.error("--i24-packed requires --i24")
    if args.real_only and args.i24 is None:
        parser.error("--real-only requires --i24")
    if args.baseline is None:
        args.baseline = args.launcher
    if args.delay_ms < 0:
        parser.error("--delay-ms cannot be negative")
    for key in ("publisher", "launcher", "baseline", "piggle", "work_dir", "i24",
                "i24_packed"):
        path = getattr(args, key)
        if path is not None:
            setattr(args, key, path.resolve())
    args.delay = args.delay_ms / 1000
    experiment = Experiment(args)
    if not args.real_only:
        experiment.fixture()
    if args.i24 and not args.fixture_only:
        experiment.real(args.i24)
    experiment.save()
    print(f"Results: {experiment.root / 'results.json'}")


if __name__ == "__main__":
    main()
