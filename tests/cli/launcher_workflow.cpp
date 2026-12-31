#include "../catalog_fixture.hpp"
#include "../launcher_support.hpp"
#include <gtest/gtest.h>
#include <iomanip>
#include <sstream>

namespace fs = std::filesystem;
using publisher_launcher_test::Archive;
using publisher_launcher_test::Fixture;

TEST(LauncherOverlay, UsesFirstPlacementAndDownloadsOnlyTheLastVersion)
{
	Fixture base, first, last;
	base.add("art.bin", "base", "data.hogg");
	auto source = base.publish("game", {"base.hogg"});
	first.add("art.bin", "first");
	first.add("new.bin", "new");
	auto one = first.publish("one");
	last.add("art.bin", "last", "patch.hogg");
	last.add("new.bin", "updated", "patch.hogg");
	auto two = last.publish("two", {"empty.hogg"});
	auto result = base.launch(source.u8string(), {
		"--overlay", one.u8string(), "--overlay=" + two.u8string(),
		"--file-repository", last.repository.u8string()}, false);
	ASSERT_EQ(result.exit_code, 0) << result.error;
	const std::string expected =
		"{\"ok\":true,\"release\":\"game\",\"files\":2,"
		"\"archives\":3}";
#ifdef _WIN32
	EXPECT_EQ(result.output, expected + "\r\n");
#else
	EXPECT_EQ(result.output, expected + "\n");
#endif
	EXPECT_EQ(Archive(base.install / "data.hogg").read("art.bin"), "last");
	EXPECT_EQ(publisher_test::read(base.install / "new.bin"), "updated");
	EXPECT_FALSE(fs::exists(base.install / "patch.hogg"));
	EXPECT_EQ(Archive(base.install / "empty.hogg").count(), 0u);
	EXPECT_EQ(Archive(base.install / "base.hogg").count(), 0u);
}

TEST(LauncherOverlay, ProtectsTheBaseCommandEvenFromIntermediateChanges)
{
	Fixture base, patch;
	base.add("game.exe", "good");
	auto source = base.publish("game", {}, "game.exe");
	patch.add("game.exe", "other");
	auto overlay = patch.publish();
	auto result = base.launch(source.u8string(), {"--overlay",
		overlay.u8string(), "--overlay", source.u8string()});
	EXPECT_EQ(result.exit_code, 1);
	EXPECT_NE(result.error.find("entrypoint"), std::string::npos);
	EXPECT_FALSE(fs::exists(base.install));
}

TEST(LauncherOverlay, SeparatesAliasNamespacesAndUsesEverySubscription)
{
	Fixture base, a, b;
	auto source = base.publish();
	a.add("item", "A");
	a.publish();
	a.channel();
	b.add("item", "B");
	b.publish();
	b.channel();
	auto first = a.temporary.path / "a.json";
	auto second = b.temporary.path / "b.json";
	auto third = a.temporary.path / "files.json";
	const std::string schema = R"({"schema":"publisher.launcher-index/2",)";
	for (auto &index : {first, second})
		publisher_test::write(index, schema +
			R"("channels":{"live":)"
			R"("Release Repository/channels/live.json"}})");
	publisher_test::write(third, schema +
		R"("file_repositories":["File Repository"]})");
	auto run = [&](const char *name) {
		return base.launch(source.u8string(), {
			"--overlay-index", first.u8string(),
			"--overlay-index", second.u8string(),
			"--overlay-index", third.u8string(),
			"--overlay-channel", "2:live",
			"--overlay-channel", name}, false);
	};
	EXPECT_EQ(run("live").exit_code, 1);
	EXPECT_EQ(run("3:live").exit_code, 1);
	EXPECT_EQ(run("4:live").exit_code, 2);
	EXPECT_FALSE(fs::exists(base.install));
	auto result = run("1:live");
	ASSERT_EQ(result.exit_code, 0) << result.error;
	EXPECT_EQ(publisher_test::read(base.install / "item"), "A");
}

TEST(LauncherOverlay, SearchesScopedThenSharedInSubscriptionOrder)
{
	Fixture fixture;
	fixture.add("item", "installed");
	fixture.publish();
	fixture.channel();
	publisher_test::HttpServer server(fixture.releases);
	publisher_test::HttpServer files(fixture.repository);
	const std::string schema = R"({"schema":"publisher.launcher-index/2",)";
	const std::string channel = R"("channels":{"live":{)"
		R"("source":"channels/live.json","file_repositories":[")";
	auto index = [&](const char *path, std::string scoped,
		std::string shared) {
		server.respond(path, 200, schema + channel + scoped +
			R"("]}},"file_repositories":[")" + shared + "\"]}");
		return server.url + path;
	};
	auto base = index("/base", "absent", "bad");
	auto a = index("/a", files.url, "bad");
	auto b = index("/b", "bad", "bad");
	server.respond("/bad/catalog.bin", 403, "");
	auto run = [&]() {
		return fixture.install_index(base, "--channel", "live",
			{"--overlay-index", a, "--overlay-index", b,
			 "--overlay-channel", "2:live", "--overlay-channel",
			 "1:live"});
	};
	auto result = run();
	ASSERT_EQ(result.exit_code, 0) << result.error;
	EXPECT_EQ(server.requests("/channels/live.json"), 1u);
	EXPECT_EQ(server.requests("/snapshots/first.bin"), 1u);
	EXPECT_EQ(server.requests("/bad/catalog.bin"), 0u);
	fixture.install = fixture.temporary.path / "second";
	index("/base", "absent", "absent");
	index("/a", "absent", files.url);
	index("/b", "absent", "bad");
	result = run();
	ASSERT_EQ(result.exit_code, 0) << result.error;
	EXPECT_EQ(server.requests("/bad/catalog.bin"), 0u);
	fixture.install = fixture.temporary.path / "third";
	index("/base", "absent", "bad");
	EXPECT_EQ(run().exit_code, 1);
	EXPECT_GT(server.requests("/bad/catalog.bin"), 0u);
}

TEST(LauncherOverlay, RejectsInvalidSyntaxAndReportsUnavailableSources)
{
	Fixture base;
	auto source = base.publish().u8string();
	for (const auto &args : std::vector<std::vector<std::string>>{
		{"--overlay-channel", "live"},
		{"--overlay-index", "a", "--overlay-channel", "0:live"},
		{"--overlay-release-root", "a"},
		{"--overlay-index", "a", "--overlay-snapshot", "1:fixed",
		 "--overlay-release-root", "a"},
		{"--overlay", "--json"}})
		EXPECT_EQ(base.launch(source, args).exit_code, 2);
	auto index = base.temporary.path / "index.json";
	publisher_test::write(index,
		R"({"schema":"publisher.launcher-index/2",)"
		R"("snapshots":{"fixed":"bad.json"}})");
	auto bad = base.temporary.path / "bad.json";
	publisher_test::write(bad, "{}");
	auto result = base.launch(source, {"--overlay-index", index.u8string(),
		"--overlay-snapshot", "fixed"});
	EXPECT_EQ(result.exit_code, 1);
	EXPECT_NE(result.error.find("bad.json"), std::string::npos);
	EXPECT_NE(result.error.find("\"operation\":\"overlay\""),
		std::string::npos);
	EXPECT_NE(result.error.find("\"reason\":\"invalid_metadata\""),
		std::string::npos);
	EXPECT_FALSE(fs::exists(base.install));
}

TEST(LauncherOverlay, SupportsRelocatedChannelsAndIndexedFixedSnapshots)
{
	Fixture base, patch;
	auto source = base.publish();
	patch.add("item", "only");
	patch.publish();
	auto copy = patch.temporary.path / "copied.json";
	fs::copy_file(patch.channel(), copy);
	auto index = patch.temporary.path / "index.json";
	publisher_test::write(index,
		R"({"schema":"publisher.launcher-index/2",)"
		R"("file_repositories":["File Repository"],)"
		R"("snapshots":{"fixed":)"
		R"("Release Repository/snapshots/first.bin"}})");
	auto result = base.launch(source.u8string(), {
		"--overlay-index", index.u8string(),
		"--overlay", copy.u8string(), "--overlay-release-root",
		patch.releases.u8string(), "--overlay-snapshot", "fixed"});
	ASSERT_EQ(result.exit_code, 0) << result.error;
	EXPECT_EQ(publisher_test::read(base.install / "item"), "only");
}

TEST(LauncherWorkflow, InstallsLocalSnapshotIntoManifestDestinations)
{
	Fixture fixture;
	fixture.add("bin/game.exe", "executable bytes");
	fixture.add("data/example.bin", "asset bytes", "piggs/assets.hogg");
	auto snapshot = fixture.publish("first", {"piggs/empty.hogg"});
	auto result = fixture.launch(snapshot.u8string());
	ASSERT_EQ(result.exit_code, 0) << result.error;
	EXPECT_NE(result.output.find("\"release\":\"first\""),
		std::string::npos);
	EXPECT_EQ(publisher_test::read(fixture.install / "bin/game.exe"),
		"executable bytes");
	Archive archive(fixture.install / "piggs/assets.hogg");
	EXPECT_EQ(archive.read("data/example.bin"), "asset bytes");
	EXPECT_EQ(archive.count(), 1u);
	Archive empty(fixture.install / "piggs/empty.hogg");
	EXPECT_EQ(empty.count(), 0u);
}

TEST(LauncherWorkflow, WorkerLimitsPreserveExactInstalledContents)
{
	Fixture fixture;
	fixture.add("bin/game.exe", "executable bytes");
	publisher_header_recipe recipe{PUBLISHER_HEADER_PREFIX, 5, 0};
	fixture.add("data/example.bin", std::string(65536, 'a'),
		"piggs/assets.hogg", &recipe);
	auto snapshot = fixture.publish("first", {"piggs/empty.hogg"});
	auto serial = fixture.launch(snapshot.u8string(), {"--jobs", "1"});
	ASSERT_EQ(serial.exit_code, 0) << serial.error;
	const auto expected = fixture.install;
	fixture.install = fixture.temporary.path / "Parallel Install";
	auto parallel = fixture.launch(snapshot.u8string(), {"--jobs=16"});
	ASSERT_EQ(parallel.exit_code, 0) << parallel.error;
	EXPECT_EQ(parallel.output, serial.output);
	EXPECT_EQ(publisher_test::read(fixture.install / "bin/game.exe"),
		publisher_test::read(expected / "bin/game.exe"));
	Archive first(expected / "piggs/assets.hogg");
	Archive second(fixture.install / "piggs/assets.hogg");
	EXPECT_EQ(first.count(), 1u);
	EXPECT_EQ(second.count(), 1u);
	EXPECT_EQ(first.read("data/example.bin", PG_READ_STORED),
		second.read("data/example.bin", PG_READ_STORED));
	for (auto *archive : {&first, &second}) {
		pg_file *file = nullptr;
		ASSERT_EQ(pg_source_find(archive->source, "data/example.bin",
			&file, &archive->error), PG_OK);
		pg_file_info info{};
		ASSERT_EQ(pg_file_inspect(file, &info, &archive->error), PG_OK);
		EXPECT_EQ(info.cached_header_size, 5u);
		EXPECT_EQ(pg_file_close(&file, &archive->error), PG_OK);
	}
	Archive empty(fixture.install / "piggs/empty.hogg");
	EXPECT_EQ(empty.count(), 0u);
}

TEST(LauncherWorkflow, RejectsInvalidWorkerLimits)
{
	Fixture fixture;
	auto snapshot = fixture.publish();
	for (const auto *value : {"0", "17", "-1", "1.5", "many"}) {
		auto result = fixture.launch(snapshot.u8string(),
			{"--jobs", value});
		EXPECT_EQ(result.exit_code, 2) << value << ": " << result.error;
		EXPECT_NE(result.error.find("\"error\":\"invalid\""),
			std::string::npos) << value;
		EXPECT_NE(result.error.find("--jobs"), std::string::npos)
			<< result.error;
	}
	EXPECT_FALSE(fs::exists(fixture.install));
}

TEST(LauncherWorkflow, PreservesCompressedStoredBytesAndCachedHeader)
{
	Fixture fixture;
	publisher_header_recipe recipe{PUBLISHER_HEADER_PREFIX, 16, 0};
	std::string logical(65536, 'a');
	auto *info = fixture.add("bin/cache.bin", logical,
		"piggs/compressed.hogg", &recipe);
	ASSERT_EQ(info->encoding, PUBLISHER_ZLIB);
	auto snapshot = fixture.publish();
	auto result = fixture.launch(snapshot.u8string());
	ASSERT_EQ(result.exit_code, 0) << result.error;
	Archive archive(fixture.install / "piggs/compressed.hogg");
	EXPECT_EQ(archive.read("bin/cache.bin"), logical);
	auto object = fixture.repository / "objects" / info->sha256;
	EXPECT_EQ(archive.read("bin/cache.bin", PG_READ_STORED),
		publisher_test::read(object));
	pg_file *file = nullptr;
	ASSERT_EQ(pg_source_find(archive.source, "bin/cache.bin", &file,
		&archive.error), PG_OK) << archive.error.message;
	pg_file_info packed{};
	ASSERT_EQ(pg_file_inspect(file, &packed, &archive.error), PG_OK);
	EXPECT_EQ(packed.cached_header_size, 16u);
	EXPECT_EQ(std::string((const char *)packed.cached_header,
		packed.cached_header_size), logical.substr(0, 16));
	EXPECT_EQ(packed.logical_size, info->size);
	EXPECT_EQ(packed.stored_size, info->stored_size);
	EXPECT_EQ(packed.mtime, 0);
	EXPECT_EQ(packed.encoding, PG_ZLIB);
	EXPECT_EQ(pg_file_close(&file, &archive.error), PG_OK);
}

TEST(LauncherWorkflow, ResolvesLocalChannelWithoutImplicitFileRepository)
{
	Fixture fixture;
	fixture.add("game.exe", "channel executable");
	fixture.publish();
	auto channel = fixture.channel();
	auto absent = fixture.launch(channel.u8string(), {}, false);
	EXPECT_EQ(absent.exit_code, 1);
	EXPECT_NE(absent.error.find("\"error\":\"not-found\""),
		std::string::npos) << absent.error;
	auto result = fixture.launch(channel.u8string());
	ASSERT_EQ(result.exit_code, 0) << result.error;
	EXPECT_EQ(publisher_test::read(fixture.install / "game.exe"),
		"channel executable");
}

TEST(LauncherWorkflow, RenamedSnapshotsRemainUsable)
{
	Fixture fixture;
	fixture.add("game.exe", "renamed snapshot executable");
	auto snapshot = fixture.publish();
	auto renamed = fixture.temporary.path / "downloaded release.snapshot";
	fs::copy_file(snapshot, renamed);
	auto result = fixture.launch(renamed.u8string());
	ASSERT_EQ(result.exit_code, 0) << result.error;
	EXPECT_EQ(publisher_test::read(fixture.install / "game.exe"),
		"renamed snapshot executable");
}

TEST(LauncherWorkflow, CanonicalSnapshotFilenameMustMatchReleaseName)
{
	Fixture fixture;
	auto snapshot = fixture.publish();
	auto wrong = fixture.releases / "snapshots/wrong.bin";
	fs::copy_file(snapshot, wrong);
	auto result = fixture.launch(wrong.u8string());
	EXPECT_EQ(result.exit_code, 1);
	EXPECT_TRUE(result.output.empty());
	EXPECT_NE(result.error.find("\"error\":\"integrity\""),
		std::string::npos) << result.error;
}

TEST(LauncherWorkflow, RenamedChannelRequiresExplicitReleaseRoot)
{
	Fixture fixture;
	fixture.add("game.exe", "explicit root executable");
	fixture.publish();
	auto channel = fixture.channel();
	auto renamed = fixture.temporary.path / "channel.download";
	fs::copy_file(channel, renamed);
	auto absent = fixture.launch(renamed.u8string());
	EXPECT_EQ(absent.exit_code, 1);
	EXPECT_NE(absent.error.find("--release-root"), std::string::npos);
	auto result = fixture.launch(renamed.u8string(),
		{"--release-root", fixture.releases.u8string()});
	ASSERT_EQ(result.exit_code, 0) << result.error;
	EXPECT_EQ(publisher_test::read(fixture.install / "game.exe"),
		"explicit root executable");
}

TEST(LauncherWorkflow, PreservesFullHttpSnapshotUrlAndContentDecoding)
{
	Fixture fixture;
	fixture.add("game.exe", "HTTP snapshot executable");
	const std::string argument(4096, 'x');
	auto snapshot = fixture.publish("first", {}, "game.exe",
		{argument.c_str()});
	const std::string bytes = publisher_test::read(snapshot);
	ASSERT_GT(bytes.size(), 20u);
	EXPECT_EQ(bytes[20], 1);
	publisher_test::HttpServer documents(fixture.releases);
	publisher_test::HttpServer files(fixture.repository);
	const std::string path = "/download?token=literal%2Fvalue";
	documents.respond(path, 200, publisher_test::gzip(bytes), "gzip");
	auto result = fixture.launch(documents.url + path,
		{"--file-repository", files.url}, false);
	ASSERT_EQ(result.exit_code, 0) << result.error;
	EXPECT_EQ(documents.requests(path), 1u);
	EXPECT_GT(files.requests(), 0u);
	EXPECT_EQ(publisher_test::read(fixture.install / "game.exe"),
		"HTTP snapshot executable");
}

TEST(LauncherWorkflow, ResolvesHttpChannelAndSnapshot)
{
	Fixture fixture;
	fixture.add("game.exe", "HTTP channel executable");
	fixture.publish();
	auto channel = fixture.channel();
	publisher_test::HttpServer documents(fixture.releases);
	publisher_test::HttpServer files(fixture.repository);
	const std::string path = "/channels/live.json?token=abc";
	documents.respond(path, 200, publisher_test::read(channel));
	auto result = fixture.launch(documents.url + path,
		{"--file-repository", files.url}, false);
	ASSERT_EQ(result.exit_code, 0) << result.error;
	EXPECT_EQ(documents.requests(path), 1u);
	EXPECT_EQ(documents.requests("/snapshots/first.bin"), 1u);
	EXPECT_EQ(publisher_test::read(fixture.install / "game.exe"),
		"HTTP channel executable");
}

TEST(LauncherWorkflow, ProgressRedactsUrlSecretsWithoutChangingRequests)
{
	Fixture fixture;
	auto snapshot = fixture.publish("empty");
	publisher_test::HttpServer documents(fixture.releases);
	const std::string path = "/download?token=progress-token";
	documents.respond(path, 200, publisher_test::read(snapshot));
	const std::string source = "http://progress-user:progress-password@" +
		documents.url.substr(7) + path + "#progress-fragment";
	for (bool json : {true, false}) {
		std::vector<std::string> arguments{"install", source,
			"--install", fixture.install.u8string(), "--progress",
			"always"};
		if (json)
			arguments.push_back("--json");
		auto result = fixture.run(arguments);
		ASSERT_EQ(result.exit_code, 0) << result.error;
		std::string output = result.output + result.error;
		EXPECT_EQ(output.find("progress-user"), std::string::npos);
		EXPECT_EQ(output.find("progress-password"), std::string::npos);
		EXPECT_EQ(output.find("progress-token"), std::string::npos);
		EXPECT_EQ(output.find("progress-fragment"), std::string::npos);
		if (json)
			EXPECT_NE(result.error.find(documents.url),
				std::string::npos);
	}
	EXPECT_EQ(documents.requests(path), 2u);
}

TEST(LauncherWorkflow, MissingRepositoryFallsBackInExplicitOrder)
{
	Fixture fixture;
	fixture.add("game.exe", "fallback executable");
	auto snapshot = fixture.publish();
	auto missing = fixture.temporary.path / "missing";
	auto result = fixture.launch(snapshot.u8string(),
		{"--file-repository", missing.u8string(),
		 "--file-repository", fixture.repository.u8string()}, false);
	ASSERT_EQ(result.exit_code, 0) << result.error;
	EXPECT_EQ(publisher_test::read(fixture.install / "game.exe"),
		"fallback executable");
}

TEST(LauncherWorkflow, CorruptMetadataDoesNotFallBack)
{
	Fixture fixture;
	auto *info = fixture.add("game.exe", "valid executable");
	auto snapshot = fixture.publish();
	auto corrupt = fixture.temporary.path / "corrupt";
	publisher_test::write(corrupt / "versions" /
		(std::string(info->version) + ".json"), "broken metadata");
	auto result = fixture.launch(snapshot.u8string(),
		{"--file-repository", corrupt.u8string(),
		 "--file-repository", fixture.repository.u8string()}, false);
	EXPECT_EQ(result.exit_code, 1);
	EXPECT_TRUE(result.output.empty());
	EXPECT_NE(result.error.find("\"error\":\"integrity\""),
		std::string::npos) << result.error;
	EXPECT_FALSE(fs::exists(fixture.install / "game.exe"));
}

TEST(LauncherWorkflow, EmptyReleaseNeedsNoRepositoryRoots)
{
	Fixture fixture;
	auto snapshot = fixture.publish("empty", {"piggs/empty.hogg"});
	auto result = fixture.launch(snapshot.u8string(), {}, false);
	ASSERT_EQ(result.exit_code, 0) << result.error;
	Archive archive(fixture.install / "piggs/empty.hogg");
	EXPECT_EQ(archive.count(), 0u);
}

TEST(LauncherWorkflow, HelpDescribesInstallOptions)
{
	Fixture fixture;
	auto help = fixture.run({"--help"});
	ASSERT_EQ(help.exit_code, 0);
	EXPECT_TRUE(help.error.empty());
	for (const char *text : {"install SOURCE --install DIR",
		"--file-repository ROOT", "--release-root ROOT",
		"--overlay SOURCE", "--overlay-index INDEX",
		"--overlay-channel [N:]NAME", "--overlay-snapshot [N:]NAME",
		"--overlay-release-root ROOT",
		"ROOT/channels/NAME.json", "--jobs N", "1 to 16 (default 4)",
		"--progress MODE", "--json", "-h, --help", "--version",
		"Exit status"}) {
		EXPECT_NE(help.output.find(text), std::string::npos) << text;
	}
	auto alias = fixture.run({"install", "-h"});
	EXPECT_EQ(alias.exit_code, 0);
	EXPECT_EQ(alias.output, help.output);
	EXPECT_TRUE(alias.error.empty());
}

TEST(LauncherWorkflow, SyntaxDiagnosticsHonorLaterJsonFlag)
{
	Fixture fixture;
	auto invalid = fixture.run({"--unknown", "--json"});
	EXPECT_EQ(invalid.exit_code, 2);
	EXPECT_TRUE(invalid.output.empty());
	EXPECT_NE(invalid.error.find("\"error\":\"invalid\""),
		std::string::npos);
	auto literal = fixture.run({"--install=--json", "unknown"});
	EXPECT_EQ(literal.exit_code, 2);
	EXPECT_NE(literal.error.find("publisher-launcher: invalid:"),
		std::string::npos);
	auto omitted = fixture.run({"install", "source.json", "--json"});
	EXPECT_EQ(omitted.exit_code, 2);
}

TEST(LauncherIndex, ListsResolvedLocationsWithoutFetchingEntries)
{
	Fixture fixture;
	publisher_test::HttpServer aliases(fixture.temporary.path);
	publisher_test::HttpServer documents(fixture.temporary.path);
	const auto &base = documents.url;
	const std::string index = aliases.url + "/index";
	const std::string target = "/catalog/current/index.json?index-secret";
	aliases.redirect("/index", base + target);
	documents.respond(target, 200, publisher_test::gzip(
		"{\"schema\":\"publisher.launcher-index/2\","
		"\"file_repositories\":[\"../primary\",\"../mirror/\"],"
		"\"channels\":{\"play\":\"/channels/live.json?channel-secret\""
		"},\"snapshots\":{\"pinned\":\"http://"
		"index-user:index-password@" + base.substr(7) +
		"/snapshots/first.bin?snapshot-secret#fragment-secret\"}}"),
		"gzip");
	for (bool json : {false, true}) {
		std::vector<std::string> arguments{"list", index,
			"--progress", "always"};
		if (json)
			arguments.push_back("--json");
		auto result = fixture.run(arguments);
		ASSERT_EQ(result.exit_code, 0) << result.error;
		if (json) {
			EXPECT_NE(result.output.find("\"ok\":true"),
				std::string::npos);
			EXPECT_NE(result.output.find("\"file_repositories\""),
				std::string::npos);
			EXPECT_NE(result.output.find("\"channels\""),
				std::string::npos);
			EXPECT_NE(result.output.find("\"snapshots\""),
				std::string::npos);
		}
		auto primary = result.output.find(base + "/catalog/primary");
		auto mirror = result.output.find(base + "/catalog/mirror");
		ASSERT_NE(primary, std::string::npos);
		ASSERT_NE(mirror, std::string::npos);
		EXPECT_LT(primary, mirror);
		EXPECT_NE(result.output.find(base + "/channels/live.json"),
			std::string::npos);
		EXPECT_NE(result.output.find(base + "/snapshots/first.bin"),
			std::string::npos);
		EXPECT_NE(result.output.find("play"), std::string::npos);
		EXPECT_NE(result.output.find("pinned"), std::string::npos);
		for (const char *secret : {"index-secret", "channel-secret",
			     "index-user", "index-password", "snapshot-secret",
			     "fragment-secret"}) {
			EXPECT_EQ((result.output + result.error).find(secret),
				std::string::npos);
		}
	}
	EXPECT_EQ(aliases.requests(), 2u);
	EXPECT_EQ(documents.requests(target), 2u);
	EXPECT_EQ(documents.requests(), 2u);
	EXPECT_FALSE(fs::exists(fixture.install));
}

TEST(LauncherIndex, KeepsIndexedSnapshotQueryWhenFetching)
{
	Fixture fixture;
	auto snapshot = fixture.publish();
	publisher_test::HttpServer documents(fixture.releases);
	for (const std::string query : {"?token=exact%2Fvalue", "?"}) {
		SCOPED_TRACE(query);
		const std::string index = "/catalog/index.json" + query;
		const std::string path = "/snapshots/first.bin" + query;
		documents.respond(path, 200, publisher_test::read(snapshot));
		documents.respond(index, 200,
			"{\"schema\":\"publisher.launcher-index/2\","
			"\"channels\":{\"pinned\":\"/channels/live.json\"},"
			"\"snapshots\":{\"pinned\":\".." + path +
			"#section\"}}");
		auto result = fixture.install_index(documents.url + index,
			"--snapshot", "pinned");
		ASSERT_EQ(result.exit_code, 0) << result.error;
		EXPECT_NE(result.output.find("\"release\":\"first\""),
			std::string::npos);
		EXPECT_EQ(documents.requests(index), 1u);
		EXPECT_EQ(documents.requests(path), 1u);
	}
	EXPECT_EQ(documents.requests("/channels/live.json"), 0u);
}

TEST(LauncherIndex, IndexedChannelSupportsAnExplicitReleaseRoot)
{
	Fixture fixture;
	fixture.add("game.exe", "indexed channel bytes");
	fixture.publish();
	auto renamed = fixture.temporary.path / "download.json";
	fs::copy_file(fixture.channel(), renamed);
	auto index = fixture.temporary.path / "index.json";
	std::ostringstream document;
	document << "{\"schema\":\"publisher.launcher-index/2\","
		"\"file_repositories\":["
		<< std::quoted(fixture.repository.generic_u8string()) << "],"
		"\"channels\":{\"live\":"
		<< std::quoted(renamed.generic_u8string()) << "}}";
	publisher_test::write(index, document.str());
	auto result = fixture.install_index(index.u8string(), "--channel",
		"live", {"--release-root", fixture.releases.u8string()});
	ASSERT_EQ(result.exit_code, 0) << result.error;
	EXPECT_EQ(publisher_test::read(fixture.install / "game.exe"),
		"indexed channel bytes");
}

#ifdef PG_HOGG_RETAINED_VIEWS
static void publish_channel_version(Fixture &fixture, const std::string &alias,
	const std::string &release)
{
	for (auto &entry : fixture.entries)
		publisher_version_free(&entry.version);
	fixture.entries.clear();
	fixture.add("game.exe", release + " game");
	fixture.add("asset.bin", release + " asset", "assets.hogg");
	fixture.publish(release);
	fixture.channel(alias, release);
}

TEST(LauncherOverlay, LiveOverlaysLeaveTheOfflineBaseIntact)
{
	Fixture base, patch;
	base.add("item", "base");
	base.add("asset", "original", "art.hogg");
	base.publish();
	base.channel();
	patch.add("item", "patched");
	patch.add("asset", "new", "art.hogg");
	auto overlay = patch.publish();
	auto index = base.temporary.path / "index.json";
	publisher_test::write(index,
		R"({"schema":"publisher.launcher-index/2",)"
		R"("file_repositories":["File Repository"],)"
		R"("channels":{"live":)"
		R"("Release Repository/channels/live.json"}})");
	auto run = [&](std::vector<std::string> args) {
		return base.install_index(index.u8string(), "--channel",
			"live", args);
	};
	ASSERT_EQ(run({}).exit_code, 0);
	std::vector<std::string> args = {"--overlay", overlay.u8string(),
		"--file-repository", patch.repository.u8string()};
	auto result = run(args);
	ASSERT_EQ(result.exit_code, 0) << result.error;
	EXPECT_EQ(publisher_test::read(base.install / "item"), "patched");
	EXPECT_EQ(Archive(base.install / "art.hogg").read("asset"), "new");
	fs::remove(overlay);
	EXPECT_EQ(run(args).exit_code, 1);
	args.push_back("--offline");
	EXPECT_EQ(run(args).exit_code, 2);
	EXPECT_EQ(publisher_test::read(base.install / "item"), "patched");
	fs::remove(index);
	result = run({"--offline"});
	ASSERT_EQ(result.exit_code, 0) << result.error;
	EXPECT_EQ(publisher_test::read(base.install / "item"), "base");
	EXPECT_EQ(Archive(base.install / "art.hogg").read("asset"), "original");
}

TEST(LauncherIndex, ExplicitOfflineSkipsIndexAndOnlineHonorsItsResponse)
{
	Fixture fixture;
	fixture.publish();
	fixture.channel();
	publisher_test::HttpServer server(fixture.releases);
	auto index = server.url + "/index.json";
	const std::string schema = "{\"schema\":\"publisher.launcher-index/2\"";
	server.respond("/index.json", 200, schema +
		",\"channels\":{\"play\":\"channels/live.json\"}}");
	auto result = fixture.install_index(index, "--channel", "play");
	ASSERT_EQ(result.exit_code, 0) << result.error;

	server.respond("/index.json", 403, "");
	auto before = server.requests();
	result = fixture.install_index(index, "--channel", "play",
		{"--offline"});
	EXPECT_EQ(result.exit_code, 0) << result.error;
	EXPECT_NE(result.output.find("\"cached\":true"), std::string::npos);
	EXPECT_EQ(server.requests(), before);
	for (int code : {403, 404, 410}) {
		server.respond("/index.json", code, "");
		result = fixture.install_index(index, "--channel", "play");
		EXPECT_EQ(result.exit_code, 1);
		EXPECT_NE(result.error.find("\"http_status\":" +
			std::to_string(code)), std::string::npos);
	}
	server.respond("/index.json", 200, schema + "}");
	result = fixture.install_index(index, "--channel", "play");
	EXPECT_EQ(result.exit_code, 1);
	EXPECT_NE(result.error.find("\"error\":\"not-found\""),
		std::string::npos);
	server.respond("/index.json", 200, "{");
	result = fixture.install_index(index, "--channel", "play");
	EXPECT_EQ(result.exit_code, 1);
	EXPECT_NE(result.error.find("\"error\":\"integrity\""),
		std::string::npos);
}

TEST(LauncherIndex, ReusesSnapshotOnlyForFreshMatchingChannelDigest)
{
	Fixture fixture;
	fixture.add("game.exe", "cached executable");
	auto snapshot = fixture.publish();
	publisher_test::HttpServer server(fixture.releases);
	publisher_test::HttpServer files(fixture.repository);
	const auto index = server.url + "/index.json";
	server.respond("/index.json", 200,
		R"({"schema":"publisher.launcher-index/2",)"
		R"("file_repositories":[")" + files.url + R"("],)"
		R"("channels":{"play":"channels/live.json"}})");
	const std::string bytes = publisher_test::read(snapshot);
	publisher_release *release = nullptr;
	publisher_error error{};
	ASSERT_EQ(publisher_release_decode(bytes.data(), bytes.size(),
		&release, &error), PUBLISHER_OK) << error.message;
	publisher_buffer *canonical = nullptr;
	auto status = publisher_release_encode(
		publisher_release_info_get(release), &canonical, &error);
	publisher_release_free(&release);
	ASSERT_EQ(status, PUBLISHER_OK) << error.message;
	const std::string encoded(
		(const char *)publisher_buffer_data(canonical),
		publisher_buffer_size(canonical));
	publisher_buffer_free(&canonical);
	std::string digest = fixture.add("canonical.json", encoded)->sha256;
	auto select = [&](const std::string &hash) {
		server.respond("/channels/live.json", 200,
			std::string(R"({"schema":"publisher.channel/2",)") +
			R"("release":"first","snapshot_sha256":")" + hash +
			R"("})");
	};
	select(digest);
	auto result = fixture.install_index(index, "--channel", "play");
	ASSERT_EQ(result.exit_code, 0) << result.error;
	EXPECT_EQ(server.requests("/snapshots/first.bin"), 1u);
	result = fixture.install_index(index, "--channel", "play");
	ASSERT_EQ(result.exit_code, 0) << result.error;
	EXPECT_EQ(server.requests("/channels/live.json"), 2u);
	EXPECT_EQ(server.requests("/snapshots/first.bin"), 1u);

	digest[0] = digest[0] == '0' ? '1' : '0';
	select(digest);
	result = fixture.install_index(index, "--channel", "play");
	EXPECT_EQ(result.exit_code, 1);
	EXPECT_NE(result.error.find("Snapshot digest mismatch"),
		std::string::npos);
	server.respond("/snapshots/first.bin", 503, "");
	result = fixture.install_index(index, "--channel", "play");
	EXPECT_EQ(result.exit_code, 1);
	EXPECT_NE(result.error.find("503"), std::string::npos);
	EXPECT_EQ(publisher_test::read(fixture.install / "game.exe"),
		"cached executable");
}

TEST(LauncherIndex, DisconnectedIndexPreservesFreshInstallDiagnostic)
{
	Fixture fixture;
	std::string index;
	{
		publisher_test::HttpServer server(fixture.releases);
		index = server.url + "/index.json";
	}
	auto result = fixture.install_index(index, "--channel", "play");
	EXPECT_EQ(result.exit_code, 1);
	EXPECT_NE(result.error.find("\"error\":\"network\""),
		std::string::npos);
	EXPECT_FALSE(fs::exists(fixture.install));
}

TEST(LauncherIndex, PartlyUnavailableIndexSetCannotMaskChannelRebinding)
{
	Fixture fixture;
	fixture.publish();
	fixture.channel();
	auto first = fixture.temporary.path / "first.json";
	auto second = fixture.temporary.path / "second.json";
	const std::string schema = "{\"schema\":\"publisher.launcher-index/2\"";
	publisher_test::write(first, schema +
		",\"channels\":{\"play\":"
		"\"Release Repository/channels/live.json\"}}");
	publisher_test::write(second, schema + "}");
	const std::vector<std::string> extra = {"--index", second.u8string()};
	auto result = fixture.install_index(first.u8string(), "--channel",
		"play", extra);
	ASSERT_EQ(result.exit_code, 0) << result.error;
	fs::remove(second);
	publisher_test::write(first, schema +
		",\"channels\":{\"play\":\"another/channels/play.json\"}}");
	result = fixture.install_index(first.u8string(), "--channel",
		"play", extra);
	EXPECT_EQ(result.exit_code, 1);
	EXPECT_TRUE(result.output.empty());
}

TEST(LauncherIndex, ResumesChannelSwitchAndRollsBackInTheSameInstall)
{
	Fixture fixture;
	const auto root = fixture.temporary.path / "packed";
	std::vector<publisher_test::CatalogPack> packs;
	std::vector<publisher_test::CatalogObject> objects;
	std::vector<std::pair<std::string, std::string>> versions;
	/* One payload per pack so each can be withheld independently. */
	auto add = [&](const char *name, const std::string &bytes,
		const char *archive) {
		const publisher_header_recipe raw{PUBLISHER_HEADER_NONE, 0, 0};
		auto *info = fixture.add(name, bytes, archive, &raw,
			PUBLISHER_COMPRESSION_NEVER);
		const std::string digest = info->sha256;
		const std::string version = info->version;
		auto path = root / "packs" / (digest + ".hogg");
		publisher_test::write(path, bytes);
		objects.push_back({digest, packs.size(), 0, bytes.size()});
		packs.push_back({digest, bytes.size(), packs.empty()});
		versions.emplace_back(version, publisher_test::read(
			fixture.repository / "versions" / (version + ".json")));
		return path;
	};
	const auto game = add("game.exe", "executable", "");
	const auto fixed = add("fixed.bin", "unchanged", "data.hogg");
	fs::path next;
	for (const char *release : {"a", "b", "c"}) {
		next = add("changing.bin", release, "data.hogg");
		fixture.publish(release, {}, "game.exe", {release, "x y"});
		publisher_version_free(&fixture.entries.back().version);
		fixture.entries.pop_back();
	}
	publisher_test::write(root / "catalog.bin",
		publisher_test::catalog_fixture(packs, objects, versions));
	fixture.channel("live", "a");
	fixture.channel("test", "c");
	const auto index = fixture.temporary.path / "index.json";
	publisher_test::write(index, R"({"schema":"publisher.launcher-index/2",
		"file_repositories":["packed"],"channels":{
		"live":"Release Repository/channels/live.json",
		"test":"Release Repository/channels/test.json"}})");

	const auto control = fixture.install / ".launcher";
	const auto state = control / "state.json";
	auto check_files = [&](const std::string &release) {
		EXPECT_EQ(publisher_test::read(fixture.install / "game.exe"),
			"executable");
		Archive archive(fixture.install / "data.hogg");
		EXPECT_EQ(archive.count(), 2u);
		EXPECT_EQ(archive.read("fixed.bin"), "unchanged");
		EXPECT_EQ(archive.read("changing.bin"), release);
	};
	std::string identity;
	auto update = [&](const char *channel, const std::string &release,
		bool offline = false) {
		SCOPED_TRACE(testing::Message() << channel << " -> " << release
			<< (offline ? " offline" : " online"));
		std::vector<std::string> args;
		if (offline)
			args.push_back("--offline");
		auto result = fixture.install_index(index.u8string(),
			"--channel", channel, args);
		ASSERT_EQ(result.exit_code, 0) << result.error;
		EXPECT_NE(result.output.find("\"release\":\"" + release + "\""),
			std::string::npos) << result.output;
		EXPECT_EQ(result.output.find("\"cached\":true") !=
			std::string::npos, offline);
		const auto saved = publisher_test::read(state);
		const auto start = saved.find("\"identity\":\"");
		ASSERT_NE(start, std::string::npos);
		const auto end = saved.find(',', start);
		ASSERT_NE(end, std::string::npos);
		if (identity.empty())
			identity = saved.substr(start, end - start);
		EXPECT_EQ(saved.substr(start, end - start), identity);
		EXPECT_NE(saved.find("\"incomplete\":false"),
			std::string::npos);
		EXPECT_NE(saved.find("\"entrypoint\":\"game.exe\""),
			std::string::npos);
		EXPECT_NE(saved.find("\"run_arguments\":[\"" + release +
			"\",\"x y\"]"), std::string::npos);
		check_files(release);
		for (auto name : {"transaction", "transaction.next",
		     "transaction.done"})
			EXPECT_FALSE(fs::exists(control / name)) << name;
		auto stage = control / "stage";
		EXPECT_TRUE(!fs::exists(stage) || fs::is_empty(stage));
	};

	ASSERT_NO_FATAL_FAILURE(update("live", "a"));
	ASSERT_TRUE(fs::remove(fixed));
	ASSERT_TRUE(fs::remove(game));
	fixture.channel("live", "b");
	ASSERT_NO_FATAL_FAILURE(update("live", "b"));

	/* Interrupt staging of C while preserving B's installed content. */
	const auto before = publisher_test::read(state);
	const auto held = fixture.temporary.path / "withheld";
	fs::rename(next, held);
	auto failed = fixture.install_index(index.u8string(), "--channel",
		"test");
	ASSERT_EQ(failed.exit_code, 1) << failed.error;
	EXPECT_NE(failed.error.find("\"error\":\"integrity\""),
		std::string::npos) << failed.error;
	const auto pending = control / "transaction";
	ASSERT_EQ(publisher_test::read(pending / "base/state.json"), before);
	EXPECT_NE(publisher_test::read(pending / "snapshot").find(
		"\"name\":\"c\""), std::string::npos);
	check_files("b");
	fs::rename(held, next);
	ASSERT_NO_FATAL_FAILURE(update("test", "c"));
	ASSERT_NO_FATAL_FAILURE(update("live", "b", true));
	ASSERT_NO_FATAL_FAILURE(update("test", "c", true));
	fixture.channel("live", "a");
	ASSERT_NO_FATAL_FAILURE(update("live", "a"));
}

TEST(LauncherIndex, LiveChannelReusesRetainedDescriptorsAndAssets)
{
	Fixture fixture;
	publish_channel_version(fixture, "one", "first");
	publish_channel_version(fixture, "two", "second");
	publisher_test::HttpServer files(fixture.repository);
	publisher_test::HttpServer releases(fixture.releases);
	auto index = releases.url + "/index.json";
	releases.respond("/index.json", 200,
		"{\"schema\":\"publisher.launcher-index/2\","
		"\"file_repositories\":[\"" + files.url + "\"],\"channels\":{"
		"\"one\":\"channels/one.json\","
		"\"two\":\"channels/two.json\"}}");
	for (auto name : {"one", "two"}) {
		auto result = fixture.install_index(index, "--channel", name);
		ASSERT_EQ(result.exit_code, 0) << result.error;
	}
	auto before = files.requests();
	auto channels = releases.requests("/channels/one.json");
	auto result = fixture.install_index(index, "--channel", "one");
	ASSERT_EQ(result.exit_code, 0) << result.error;
	EXPECT_EQ(files.requests(), before);
	EXPECT_GT(releases.requests("/channels/one.json"), channels);
	EXPECT_EQ(Archive(fixture.install / "assets.hogg").read("asset.bin"),
		"first asset");

	/* Updating the active channel must preserve the inactive release. */
	publish_channel_version(fixture, "one", "third");
	result = fixture.install_index(index, "--channel", "one");
	ASSERT_EQ(result.exit_code, 0) << result.error;
	EXPECT_EQ(Archive(fixture.install / "assets.hogg").read("asset.bin"),
		"third asset");
	result = fixture.install_index(index, "--channel", "two",
		{"--offline"});
	ASSERT_EQ(result.exit_code, 0) << result.error;
	EXPECT_EQ(Archive(fixture.install / "assets.hogg").read("asset.bin"),
		"second asset");
	EXPECT_EQ(publisher_test::read(fixture.install / "game.exe"),
		"second game");
}

TEST(LauncherIndex, SingleChannelUpdatesAndRepairsKeepOnlyCurrentRelease)
{
	Fixture fixture;
	auto index = fixture.temporary.path / "index.json";
	publisher_test::write(index,
		"{\"schema\":\"publisher.launcher-index/2\","
		"\"file_repositories\":[\"File Repository\"],\"channels\":{"
		"\"one\":\"Release Repository/channels/one.json\"}}");
	for (const auto *release : {"first", "second"}) {
		publish_channel_version(fixture, "one", release);
		auto result = fixture.install_index(index.u8string(),
			"--channel", "one");
		ASSERT_EQ(result.exit_code, 0) << result.error;
	}
	auto hogg = fixture.install / "assets.hogg";
	auto payload = Archive(hogg).read("asset.bin", PG_READ_STORED);
	auto bytes = publisher_test::read(hogg);
	auto offset = bytes.find(payload);
	ASSERT_FALSE(payload.empty());
	ASSERT_NE(offset, std::string::npos);
	bytes[offset] ^= 1;
	auto timestamp = fs::last_write_time(hogg);
	publisher_test::write(hogg, bytes);
	fs::last_write_time(hogg, timestamp);
	publisher_test::write(fixture.install / "game.exe", "bad payload");
	auto result = fixture.run({"repair", "--index", index.u8string(),
		"--channel", "one", "--install", fixture.install.u8string()});
	ASSERT_EQ(result.exit_code, 0) << result.error;
	EXPECT_EQ(publisher_test::read(fixture.install / "game.exe"),
		"second game");
	EXPECT_EQ(Archive(hogg).read("asset.bin"), "second asset");
	auto control = fixture.install / ".launcher";
	EXPECT_FALSE(fs::exists(control / "hogg-cache"));
	EXPECT_FALSE(fs::exists(fixture.install / "assets.hogg.piggle-views"));
	size_t manifests = 0;
	for (auto &file : fs::directory_iterator(control / "retained")) {
		auto name = file.path().filename().string();
		if (name.find("channel-") == 0)
			++manifests;
		else
			EXPECT_EQ(name.find("indexes-"), 0u) << name;
	}
	EXPECT_EQ(manifests, 1u);
}
#endif

TEST(LauncherIndex, EarlierIndexedRepositoryIntegrityFailureStopsInstall)
{
	Fixture fixture;
	auto *info = fixture.add("game.exe", "valid executable");
	fixture.publish();
	auto corrupt = fixture.temporary.path / "corrupt";
	auto index = fixture.temporary.path / "index.json";
	publisher_test::write(corrupt / "versions" /
		(std::string(info->version) + ".json"), "broken metadata");
	publisher_test::write(index,
		"{\"schema\":\"publisher.launcher-index/2\","
		"\"file_repositories\":[\"corrupt\",\"File Repository\"],"
		"\"snapshots\":{\"pinned\":"
		"\"Release Repository/snapshots/first.bin\"}}");
	auto result = fixture.install_index(index.u8string(), "--snapshot",
		"pinned");
	EXPECT_EQ(result.exit_code, 1);
	EXPECT_TRUE(result.output.empty());
	EXPECT_NE(result.error.find("\"error\":\"integrity\""),
		std::string::npos) << result.error;
	EXPECT_FALSE(fs::exists(fixture.install / "game.exe"));
}

TEST(LauncherIndex, MalformedIndexFailsBeforeCreatingInstallation)
{
	Fixture fixture;
	auto index = fixture.temporary.path / "index.json";
	const char *const invalid[] = {
		"{",
		"{}",
		R"({"schema":"publisher.launcher-index/3"})",
		R"({"schema":"publisher.launcher-index/1"})",
		R"({"schema":"publisher.launcher-index/2",
		"channels":{"live":{"file_repositories":["files"]}}})",
		R"({"schema":"publisher.launcher-index/2",
		"channels":{"live":{"source":"a","source":"b"}}})",
		R"({"schema":"publisher.launcher-index/2",
		"channels":{"live":{"source":"a",
		"file_repositories":"files"}}})",
		R"({"schema":"publisher.launcher-index/2",
		"snapshots":{"first":{"source":"a"}}})",
		"{\"schema\":\"publisher.launcher-index/2\",\"unknown\":[]}",
		"{\"schema\":\"publisher.launcher-index/2\",\"channels\":[]}",
		"{\"schema\":\"publisher.launcher-index/2\","
		"\"channels\":{},\"channels\":{}}",
		"{\"schema\":\"publisher.launcher-index/2\","
		"\"snapshots\":{\"name\":\"one.json\",\"name\":\"two.json\"}}",
		"{\"schema\":\"publisher.launcher-index/2\","
		"\"snapshots\":{\"invalid name\":\"one.json\"}}",
		"{\"schema\":\"publisher.launcher-index/2\","
		"\"snapshots\":{\"name\":\"one\\u0000.json\"}}",
		"{\"schema\":\"publisher.launcher-index/2\","
		"\"snapshots\":{\"name\":\"ftp://example.org/one.json\"}}",
		"{\"schema\":\"publisher.launcher-index/2\","
		"\"file_repositories\":[\"https://example.org/files?token\"]}",
	};
	for (const char *document : invalid) {
		SCOPED_TRACE(document);
		publisher_test::write(index, document);
		auto listed = fixture.run({"list", index.u8string(), "--json"});
		EXPECT_EQ(listed.exit_code, 1);
		EXPECT_TRUE(listed.output.empty());
		EXPECT_NE(listed.error.find("\"error\":\"integrity\""),
			std::string::npos) << listed.error;
		auto installed = fixture.install_index(index.u8string(),
			"--snapshot", "name");
		EXPECT_EQ(installed.exit_code, 1);
		EXPECT_TRUE(installed.output.empty());
		EXPECT_NE(installed.error.find("\"error\":\"integrity\""),
			std::string::npos) << installed.error;
		EXPECT_FALSE(fs::exists(fixture.install));
		EXPECT_FALSE(fs::exists(fs::u8path(fixture.install.u8string() +
			".publisher-launcher")));
	}
}

TEST(LauncherIndex, MissingSelectionAndMismatchedKindFailBeforeInstall)
{
	Fixture fixture;
	fixture.publish();
	auto index = fixture.temporary.path / "index.json";
	publisher_test::write(index,
		"{\"schema\":\"publisher.launcher-index/2\","
		"\"channels\":{\"play\":"
		"\"Release Repository/snapshots/first.bin\"}}");
	auto missing = fixture.install_index(index.u8string(), "--channel",
		"absent");
	EXPECT_EQ(missing.exit_code, 1);
	EXPECT_TRUE(missing.output.empty());
	EXPECT_NE(missing.error.find("\"error\":\"not-found\""),
		std::string::npos) << missing.error;
	auto wrong_kind = fixture.install_index(index.u8string(), "--channel",
		"play");
	EXPECT_EQ(wrong_kind.exit_code, 1);
	EXPECT_TRUE(wrong_kind.output.empty());
	EXPECT_NE(wrong_kind.error.find("\"error\":\"integrity\""),
		std::string::npos) << wrong_kind.error;
	EXPECT_FALSE(fs::exists(fixture.install));
	EXPECT_FALSE(fs::exists(fs::u8path(fixture.install.u8string() +
		".publisher-launcher")));
}

TEST(LauncherIndex, CombinesLocationsAndKeepsFirstMatchingAlias)
{
	Fixture fixture;
	publisher_test::HttpServer documents(fixture.temporary.path);
	auto local = fixture.temporary.path / "local/index.json";
	const std::string path = "/catalog/current/index.json";
	const std::string remote = documents.url + path;
	const std::string mirror = documents.url + "/repeated-mirror";
	publisher_test::write(local,
		"{\"schema\":\"publisher.launcher-index/2\","
		"\"file_repositories\":[\"first-repo\",\"" + mirror + "\"],"
		"\"channels\":{\"game\":\"local-channel.json\"},"
		"\"snapshots\":{\"game\":\"local-snapshot.json\"}}");
	documents.respond(path, 200,
		"{\"schema\":\"publisher.launcher-index/2\","
		"\"file_repositories\":[\"../second-repo\",\"" + mirror + "\"],"
		"\"channels\":{\"game\":\"../remote-channel.json\","
		"\"extra\":\"unique-channel.json\"},"
		"\"snapshots\":{\"game\":\"../remote-snapshot.json\"}}");
	const std::string local_path = local.u8string();
	auto result = fixture.run({"list", "--index=" + local_path, remote,
		"--json"});
	ASSERT_EQ(result.exit_code, 0) << result.error;
	auto first_root = result.output.find("first-repo");
	auto first_mirror = result.output.find(mirror);
	auto second_root = result.output.find(documents.url +
		"/catalog/second-repo");
	ASSERT_NE(first_mirror, std::string::npos);
	auto second_mirror = result.output.find(mirror, first_mirror + 1);
	ASSERT_NE(second_mirror, std::string::npos);
	EXPECT_LT(first_root, first_mirror);
	EXPECT_LT(first_mirror, second_root);
	EXPECT_LT(second_root, second_mirror);
	EXPECT_NE(result.output.find("local-channel.json"), std::string::npos);
	EXPECT_NE(result.output.find("local-snapshot.json"), std::string::npos);
	EXPECT_NE(result.output.find(documents.url +
		"/catalog/current/unique-channel.json"), std::string::npos);
	EXPECT_EQ(result.output.find("remote-channel.json"), std::string::npos);
	EXPECT_EQ(result.output.find("remote-snapshot.json"),
		std::string::npos);
	auto reversed = fixture.run({"list", remote, "--index", local_path,
		"--json"});
	ASSERT_EQ(reversed.exit_code, 0) << reversed.error;
	EXPECT_NE(reversed.output.find(documents.url +
		"/catalog/remote-channel.json"), std::string::npos);
	EXPECT_NE(reversed.output.find(documents.url +
		"/catalog/remote-snapshot.json"), std::string::npos);
	EXPECT_EQ(reversed.output.find("local-channel.json"),
		std::string::npos);
	EXPECT_EQ(reversed.output.find("local-snapshot.json"),
		std::string::npos);
	EXPECT_EQ(documents.requests(path), 2u);
	EXPECT_EQ(documents.requests(), 2u);
}

TEST(LauncherIndex, ValidatesLaterIndexBeforeListingOrInstalling)
{
	Fixture fixture;
	fixture.publish();
	auto first = fixture.temporary.path / "first.json";
	auto second = fixture.temporary.path / "second.json";
	publisher_test::write(first,
		"{\"schema\":\"publisher.launcher-index/2\","
		"\"snapshots\":{\"pinned\":"
		"\"Release Repository/snapshots/first.bin\"}}");
	publisher_test::write(second, "{");
	auto listed = fixture.run({"list", first.u8string(), second.u8string(),
		"--json"});
	EXPECT_EQ(listed.exit_code, 1);
	EXPECT_TRUE(listed.output.empty());
	EXPECT_NE(listed.error.find("\"error\":\"integrity\""),
		std::string::npos) << listed.error;
	auto installed = fixture.install_index(first.u8string(), "--snapshot",
		"pinned", {"--index", second.u8string()});
	EXPECT_EQ(installed.exit_code, 1);
	EXPECT_TRUE(installed.output.empty());
	EXPECT_NE(installed.error.find("\"error\":\"integrity\""),
		std::string::npos) << installed.error;
	EXPECT_FALSE(fs::exists(fixture.install));
	EXPECT_FALSE(fs::exists(fs::u8path(fixture.install.u8string() +
		".publisher-launcher")));
}

TEST(LauncherIndex, RejectsMixedOrIncompleteCommandForms)
{
	Fixture fixture;
	const auto destination = fixture.install.u8string();
	const std::vector<std::vector<std::string>> invalid = {
		{"list", "index.json", "--install", destination},
		{"list", "index.json", "--index="},
		{"install", "--index", "index.json", "--install", destination},
		{"install", "--channel", "play", "--install", destination},
		{"install", "--index", "index.json", "--install", destination,
			"--channel", "--json"},
		{"install", "--index", "index.json", "--channel", "play",
			"--snapshot", "pinned", "--install", destination},
		{"install", "--index", "index.json", "--channel", "play",
			"source.json", "--install", destination},
		{"install", "--index", "index.json", "--snapshot", "pinned",
			"--release-root", "releases", "--install", destination},
	};
	for (auto arguments : invalid) {
		if (arguments.back() != "--json")
			arguments.push_back("--json");
		auto result = fixture.run(arguments);
		EXPECT_EQ(result.exit_code, 2);
		EXPECT_TRUE(result.output.empty());
		EXPECT_NE(result.error.find("\"error\":\"invalid\""),
			std::string::npos) << result.error;
	}
}

int main(int argc, char **argv)
{
	testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}

TEST(LauncherIndex, SearchesExplicitThenSelectedChannelThenSharedRoots)
{
	Fixture fixture;
	fixture.add("game.exe", "channel executable");
	fixture.publish();
	fixture.channel("live");
	publisher_test::HttpServer unavailable(fixture.temporary.path);
	unavailable.respond("/bad/catalog.bin", 503, "unavailable");
	const auto bad = unavailable.url + "/bad";
	const auto index = fixture.temporary.path / "index.json";
	const auto later = fixture.temporary.path / "later.json";
	publisher_test::write(index,
		"{\"schema\":\"publisher.launcher-index/2\","
		"\"file_repositories\":[\"" + bad + "\"],\"channels\":{"
		"\"play\":{\"source\":"
		"\"Release Repository/channels/live.json\","
		"\"file_repositories\":[\"missing\",\"File Repository\"]},"
		"\"other\":{\"source\":"
		"\"Release Repository/channels/live.json\","
		"\"file_repositories\":[\"" + bad + "\"]}}}");
	publisher_test::write(later,
		"{\"schema\":\"publisher.launcher-index/2\",\"channels\":{"
		"\"play\":{\"source\":\"ignored\","
		"\"file_repositories\":[\"" + bad + "\"]}}}");
	auto listed = fixture.run({"list", index.u8string(), "--json"});
	ASSERT_EQ(listed.exit_code, 0) << listed.error;
	EXPECT_NE(listed.output.find("\"play\":{\"source\":"),
		std::string::npos);
	auto result = fixture.install_index(index.u8string(), "--channel",
		"play", {"--index", later.u8string()});
	ASSERT_EQ(result.exit_code, 0) << result.error;
	EXPECT_EQ(unavailable.requests(), 0u);

	fixture.install = fixture.temporary.path / "Other Install";
	result = fixture.install_index(index.u8string(), "--channel",
		"other", {"--file-repository", fixture.repository.u8string(),
			"--file-repository", bad});
	ASSERT_EQ(result.exit_code, 0) << result.error;
	EXPECT_EQ(unavailable.requests(), 0u);

	fixture.install = fixture.temporary.path / "Failed Install";
	result = fixture.install_index(index.u8string(), "--channel",
		"play", {"--file-repository", bad,
			"--file-repository", fixture.repository.u8string()});
	EXPECT_EQ(result.exit_code, 1);
	EXPECT_EQ(unavailable.requests("/bad/catalog.bin"), 1u);

	publisher_test::write(index,
		R"({"schema":"publisher.launcher-index/2",
		"file_repositories":["File Repository"],
		"channels":{"play":{
		"source":"Release Repository/channels/live.json",
		"file_repositories":["missing"]}}})");
	fixture.install = fixture.temporary.path / "Fallback Install";
	result = fixture.install_index(index.u8string(), "--channel", "play");
	ASSERT_EQ(result.exit_code, 0) << result.error;
}
