#include "../support.hpp"
#include "cli.hpp"
#include <gtest/gtest.h>
#include <cucumber-cpp/autodetect.hpp>
#include <publisher/publisher.h>
#include <algorithm>
#include <regex>
#include <vector>

using cucumber::ScenarioScope;
namespace fs = std::filesystem;

namespace {

struct Scenario {
	publisher_test::TemporaryDirectory temporary;
	fs::path tree = temporary.path / "Asset Tree";
	fs::path root = temporary.path / "Release Workspace";
	fs::path repository = temporary.path / "Shared Files";
	fs::path copied_workspace = temporary.path / "Copied Workspace";
	publisher_workspace *workspace = nullptr;
	publisher_repository_versions *catalog = nullptr;
	publisher_error error{};
	std::string name;
	std::string version;
	std::string previous;
	std::string selected;
	std::string release_name;
	fs::path external;
	std::string private_tree;
	std::string private_workspace;
	std::string channel_revision;
	std::string catalog_original;
	int64_t catalog_last_added = 0;
	std::vector<std::string> mixed_names;
	std::vector<std::string> mixed_versions;
	std::vector<fs::path> mixed_roots;
	publisher_acceptance::CliResult cli;

	~Scenario()
	{
		publisher_workspace_close(&workspace);
		publisher_repository_versions_free(&catalog);
	}

	void command(std::vector<std::string> arguments, bool ingestion = false)
	{
		std::vector<std::string> options{"--json", "--progress",
			"never",
			ingestion ? "--tree" : "--workspace",
			ingestion ? tree.u8string() : root.u8string()};
		options.insert(options.end(), arguments.begin(),
			arguments.end());
		cli = publisher_acceptance::run_cli(options, temporary.path);
	}

	void remember()
	{
		ASSERT_EQ(cli.exit_code, 0) << cli.error;
		std::smatch match;
		ASSERT_TRUE(std::regex_search(cli.output, match,
			std::regex("\\\"name\\\":\\\"([^\\\"]+)\\\"")));
		name = match[1];
		ASSERT_TRUE(std::regex_search(cli.output, match,
			std::regex("\\\"version\\\":\\\"([0-9a-f]{128})\\\"")));
		previous = version;
		version = match[1];
	}

	publisher_version *read_version()
	{
		publisher_version *result = nullptr;
		std::string files = repository.u8string();
		const char *roots[] = {files.c_str()};
		EXPECT_EQ(publisher_read_version(roots, 1, name.c_str(),
			version.c_str(), nullptr, nullptr, &result, &error),
			PUBLISHER_OK) << error.message;
		return result;
	}

	void inventory()
	{
		publisher_repository_versions_free(&catalog);
		ASSERT_EQ(publisher_list_versions(repository.u8string().c_str(),
			&catalog, &error), PUBLISHER_OK) << error.message;
		ASSERT_NE(catalog, nullptr);
	}
};

static std::string unknown_version(const std::string &name)
{
	publisher_buffer *normalized = nullptr;
	publisher_error error{};
	EXPECT_EQ(publisher_normalize_name(name.c_str(), &normalized, &error),
		PUBLISHER_OK);
	publisher_buffer_free(&normalized);
	/* A real capture supplies a valid name hash; changing the metadata half
	 * constructs an unavailable exact version. */
	publisher_test::TemporaryDirectory temp;
	publisher_test::write(temp.path / "source", "identity fixture");
	publisher_version *version = nullptr;
	EXPECT_EQ(publisher_capture_version(
		(temp.path / "files").u8string().c_str(),
		(temp.path / "source").u8string().c_str(), name.c_str(),
		nullptr, PUBLISHER_COMPRESSION_AUTO, nullptr,
		nullptr, &version, &error), PUBLISHER_OK) << error.message;
	const publisher_file_info *file = publisher_version_info(version);
	std::string result = file ? file->version : std::string(128, '0');
	publisher_version_free(&version);
	result.replace(64, 64, 64, 'a');
	return result;
}

}

GIVEN("^an asset tree and a separate release workspace "
	"sharing a file repository$")
{
	ScenarioScope<Scenario> s;
	fs::create_directories(s->tree);
	publisher_tree *tree = nullptr;
	ASSERT_EQ(publisher_tree_init(s->tree.u8string().c_str(),
		s->repository.u8string().c_str(), &tree, &s->error),
		PUBLISHER_OK) << s->error.message;
	publisher_tree_close(&tree);
	std::string repository = s->repository.u8string();
	publisher_init_options options{};
	options.file_repository = repository.c_str();
	ASSERT_EQ(publisher_workspace_init(s->root.u8string().c_str(), &options,
		nullptr, nullptr, &s->workspace, &s->error), PUBLISHER_OK)
		<< s->error.message;
}

GIVEN("^an asset \"([^\"]+)\" containing \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, name);
	REGEX_PARAM(std::string, bytes);
	ScenarioScope<Scenario> s;
	publisher_test::write(s->tree / name, bytes);
}

WHEN("^I pin the live channel to the first empty release$")
{
	ScenarioScope<Scenario> s;
	publisher_test::write(s->root / "releases/channels/live.json",
		R"({"release":"first","schema":"publisher.channel/2",)"
		R"("snapshot_sha256":")"
		"b72e928bb5f2ed055b00466eaea6c6e7"
		"f632a8f99e1cc151a642d1b4d09bfb08\"}\n");
}

THEN("^the live channel pins the second empty release$")
{
	ScenarioScope<Scenario> s;
	auto document = publisher_test::read(
		s->root / "releases/channels/live.json");
	EXPECT_NE(document.find(R"("schema":"publisher.channel/2")"),
		std::string::npos);
	const char pin[] = "\"snapshot_sha256\":\""
		"670e0dfb2aea84853de9d800380eac0f"
		"358474984fb64d4bcf91df57bf658f53\"";
	EXPECT_NE(document.find(pin), std::string::npos);
}

WHEN("^I assign the CLI channel \"([^\"]+)\" to \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, channel);
	REGEX_PARAM(std::string, release);
	ScenarioScope<Scenario> s;
	s->command({"channel", "set", channel, release});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
}

WHEN("^I set display declarations for CLI channel \"([^\"]+)\" "
	"from a file$")
{
	REGEX_PARAM(std::string, channel);
	ScenarioScope<Scenario> s;
	const auto file = s->temporary.path / "Channel Display.json";
	publisher_test::write(file, R"({"name":"Service status","icon":)"
		R"({"url":"https://example.invalid/icon.png",)"
		R"("refresh_seconds":5}})");
	s->command({"channel", "display", channel, "--file", file.u8string()});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
	EXPECT_NE(s->cli.output.find("{\"ok\":true}"), std::string::npos);
}

WHEN("^I clear display declarations for CLI channel \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, channel);
	ScenarioScope<Scenario> s;
	s->command({"channel", "display", channel, "--clear"});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
	EXPECT_NE(s->cli.output.find("{\"ok\":true}"), std::string::npos);
}

THEN("^CLI channel \"([^\"]+)\" targets \"([^\"]+)\" (with|without) "
	"display declarations$")
{
	REGEX_PARAM(std::string, channel);
	REGEX_PARAM(std::string, release);
	REGEX_PARAM(std::string, presence);
	ScenarioScope<Scenario> s;
	const auto releases = s->root / "releases";
	const auto document = publisher_test::read(releases / "channels" /
		(channel + ".json"));
	publisher_buffer *target = nullptr;
	ASSERT_EQ(publisher_read_channel(releases.u8string().c_str(),
		channel.c_str(), nullptr, nullptr, &target, &s->error),
		PUBLISHER_OK) << s->error.message;
	EXPECT_STREQ((const char *)publisher_buffer_data(target),
		release.c_str());
	publisher_buffer_free(&target);
	if (presence == "with") {
		EXPECT_NE(document.find("\"name\":\"Service status\""),
			std::string::npos);
		EXPECT_NE(document.find(
			"\"url\":\"https://example.invalid/icon.png\""),
			std::string::npos);
		EXPECT_NE(document.find("\"refresh_seconds\":5"),
			std::string::npos);
	} else {
		EXPECT_EQ(document.find("\"display\""), std::string::npos);
	}
}

GIVEN("^a compressible asset \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, name);
	ScenarioScope<Scenario> s;
	publisher_test::write(s->tree / name, std::string(65536, 'A'));
}

GIVEN("^a malformed asset \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, name);
	ScenarioScope<Scenario> s;
	publisher_test::write(s->tree / name, std::string(4, '\xff'));
}

WHEN("^I add \"([^\"]+)\" through the CLI$")
{
	REGEX_PARAM(std::string, path);
	ScenarioScope<Scenario> s;
	s->command({"add", path}, true);
	s->remember();
}

WHEN("^I add \"([^\"]+)\" without caching$")
{
	REGEX_PARAM(std::string, path);
	ScenarioScope<Scenario> s;
	s->command({"add", path, "--no-cache"}, true);
	s->remember();
}

WHEN("^I add \"([^\"]+)\" with compression \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, path);
	REGEX_PARAM(std::string, policy);
	ScenarioScope<Scenario> s;
	s->command({"add", path, "--compression", policy}, true);
	s->remember();
}

WHEN("^I stream a manual directly into the shared repository$")
{
	ScenarioScope<Scenario> s;
	std::string bytes = "committed bytes";
	const char *digest = "bd9d61af8c2082b7b8073f3fe347543a"
		"efba3dbddb0d6de46638f85ae7040717";
	auto read = [](void *state, void *data, size_t capacity,
		size_t *count) {
		auto *rest = static_cast<std::string *>(state);
		*count = rest->copy(static_cast<char *>(data), capacity);
		rest->erase(0, *count);
		return PUBLISHER_OK;
	};
	publisher_version *captured = nullptr;
	ASSERT_EQ(publisher_capture_stream(s->repository.u8string().c_str(),
		read, &bytes, bytes.size(), digest, "manual/en.txt", nullptr,
		PUBLISHER_COMPRESSION_AUTO, nullptr, nullptr, &captured,
		&s->error), PUBLISHER_OK) << s->error.message;
	const auto *info = publisher_version_info(captured);
	ASSERT_NE(info, nullptr);
	s->name = info->name;
	s->version = info->version;
	EXPECT_STREQ(info->logical_sha256, digest);
	publisher_version_free(&captured);
}

THEN("^the stored name is \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, name);
	ScenarioScope<Scenario> s;
	EXPECT_EQ(s->name, name);
	publisher_version *version = s->read_version();
	publisher_version_free(&version);
}

THEN("^the release selection is empty$")
{
	ScenarioScope<Scenario> s;
	publisher_selections *selections = nullptr;
	ASSERT_EQ(publisher_workspace_selections(s->workspace, &selections,
		&s->error), PUBLISHER_OK) << s->error.message;
	EXPECT_EQ(publisher_selections_count(selections), 0u);
	publisher_selections_free(&selections);
}

THEN("^no release has been published$")
{
	ScenarioScope<Scenario> s;
	publisher_strings *releases = nullptr;
	ASSERT_EQ(publisher_workspace_releases(s->workspace, &releases,
		&s->error), PUBLISHER_OK) << s->error.message;
	EXPECT_EQ(publisher_strings_count(releases), 0u);
	publisher_strings_free(&releases);
}

WHEN("^I select the stored version$")
{
	ScenarioScope<Scenario> s;
	s->command({"select", s->name, s->version});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
	s->selected = s->version;
}

WHEN("^I select the stored version as a loose file$")
{
	ScenarioScope<Scenario> s;
	s->command({"select", s->name, s->version, "--loose"});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
	s->selected = s->version;
}

WHEN("^I publish \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, name);
	ScenarioScope<Scenario> s;
	s->command({"commit", name});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
	s->release_name = name;
}

WHEN("^I try to overwrite published release \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, name);
	ScenarioScope<Scenario> s;
	s->command({"commit", name});
}

WHEN("^I request to edit release \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, name);
	ScenarioScope<Scenario> s;
	s->command({"edit", name});
}

WHEN("^I edit release \"([^\"]+)\" and discard unpublished changes$")
{
	REGEX_PARAM(std::string, name);
	ScenarioScope<Scenario> s;
	s->command({"edit", name, "--force"});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
}

WHEN("^I preview publication to \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, name);
	ScenarioScope<Scenario> s;
	s->command({"commit", name, "--dry-run"});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
	EXPECT_NE(s->cli.output.find("\"before_version\":\"" + s->previous +
		"\""), std::string::npos);
	EXPECT_NE(s->cli.output.find("\"after_version\":\"" + s->selected +
		"\""), std::string::npos);
}

THEN("^the CLI refuses the conflicting release operation$")
{
	ScenarioScope<Scenario> s;
	EXPECT_EQ(s->cli.exit_code, 1) << s->cli.error;
	EXPECT_TRUE(s->cli.output.empty());
	EXPECT_NE(s->cli.error.find("\"error\":\"conflict\""),
		std::string::npos);
}

THEN("^release \"([^\"]+)\" still contains the previous version$")
{
	REGEX_PARAM(std::string, name);
	ScenarioScope<Scenario> s;
	s->command({"show", name});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
	EXPECT_NE(s->cli.output.find(s->previous), std::string::npos);
	EXPECT_EQ(s->cli.output.find(s->version), std::string::npos);
}

THEN("^release \"([^\"]+)\" contains the selected exact version$")
{
	REGEX_PARAM(std::string, name);
	ScenarioScope<Scenario> s;
	publisher_release *release = nullptr;
	ASSERT_EQ(publisher_read_release((s->root / "releases").u8string()
		.c_str(), name.c_str(), nullptr, nullptr, &release, &s->error),
		PUBLISHER_OK) << s->error.message;
	const publisher_release_info *info =
		publisher_release_info_get(release);
	ASSERT_EQ(info->entry_count, 1u);
	EXPECT_EQ(s->selected.substr(0, 64), info->entries[0].name);
	EXPECT_EQ(s->selected, info->entries[0].version);
	publisher_release_free(&release);
}

THEN("^the binary snapshot groups fingerprints by archive$")
{
	ScenarioScope<Scenario> s;
	std::string bytes = publisher_test::read(s->root /
		"releases/snapshots" / (s->release_name + ".bin"));
	EXPECT_EQ(bytes.compare(0, 8, "\x89PSNAP\n\x01", 8), 0);
	EXPECT_EQ(std::string::npos, bytes.find(s->selected));
	EXPECT_EQ(std::string::npos, bytes.find(s->name));
	publisher_release *release = nullptr;
	ASSERT_EQ(publisher_release_decode(bytes.data(), bytes.size(), &release,
		&s->error), PUBLISHER_OK) << s->error.message;
	const auto *info = publisher_release_info_get(release);
	EXPECT_EQ(info->entry_count, 1u);
	if (info->entry_count == 1) {
		EXPECT_STREQ(info->entries[0].archive, "piggs/assets.hogg");
		EXPECT_EQ(info->entries[0].version, s->selected);
	}
	publisher_release_free(&release);
}

THEN("^verification checks ([0-9]+) local versions "
	"and ([0-9]+) external references$")
{
	REGEX_PARAM(int, local);
	REGEX_PARAM(int, external);
	ScenarioScope<Scenario> s;
	s->command({"verify", s->release_name});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
	EXPECT_NE(s->cli.output.find("\"versions_checked\":" +
		std::to_string(local)), std::string::npos);
	EXPECT_NE(s->cli.output.find("\"external_references\":" +
		std::to_string(external)), std::string::npos);
}

THEN("^the CLI reports cached reuse$")
{
	ScenarioScope<Scenario> s;
	EXPECT_NE(s->cli.output.find("\"cached\":true"), std::string::npos);
	EXPECT_EQ(s->version, s->previous);
}

THEN("^the CLI reports a fresh capture of the same version$")
{
	ScenarioScope<Scenario> s;
	EXPECT_NE(s->cli.output.find("\"cached\":false"), std::string::npos);
	EXPECT_EQ(s->version, s->previous);
}

WHEN("^I remember its recorded repository addition$")
{
	ScenarioScope<Scenario> s;
	ASSERT_NO_FATAL_FAILURE(s->inventory());
	ASSERT_EQ(publisher_repository_versions_count(s->catalog), 1u);
	const auto *item = publisher_repository_versions_data(s->catalog);
	EXPECT_EQ(s->name, item->name);
	EXPECT_EQ(s->version, item->version);
	EXPECT_GT(item->last_added_unix_ms, 0);
	s->catalog_original = item->version;
	s->catalog_last_added = item->last_added_unix_ms;
}

WHEN("^I re-add \"([^\"]+)\" through the original tree$")
{
	REGEX_PARAM(std::string, path);
	ScenarioScope<Scenario> s;
	s->tree = s->temporary.path / "Asset Tree";
	s->command({"add", path}, true);
	s->remember();
}

THEN("^the cached re-add reuses the original version$")
{
	ScenarioScope<Scenario> s;
	EXPECT_NE(s->cli.output.find("\"cached\":true"), std::string::npos);
	EXPECT_EQ(s->version, s->catalog_original);
	EXPECT_NE(s->version, s->previous);
}

THEN("^repository inventory puts that version first without duplication$")
{
	ScenarioScope<Scenario> s;
	ASSERT_NO_FATAL_FAILURE(s->inventory());
	ASSERT_EQ(publisher_repository_versions_count(s->catalog), 2u);
	const auto *items = publisher_repository_versions_data(s->catalog);
	EXPECT_EQ(s->name, items[0].name);
	EXPECT_EQ(s->name, items[1].name);
	EXPECT_EQ(s->version, items[0].version);
	EXPECT_EQ(s->previous, items[1].version);
	EXPECT_GE(items[0].last_added_unix_ms, s->catalog_last_added);
}

THEN("^repository inventory retains the successful capture \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, name);
	ScenarioScope<Scenario> s;
	ASSERT_NO_FATAL_FAILURE(s->inventory());
	ASSERT_EQ(publisher_repository_versions_count(s->catalog), 1u);
	const auto *item = publisher_repository_versions_data(s->catalog);
	EXPECT_EQ(name, item->name);
	EXPECT_GT(item->last_added_unix_ms, 0);
	s->name = item->name;
	s->version = item->version;
	publisher_version *version = s->read_version();
	publisher_version_free(&version);
}

THEN("^repository inventory lists both exact versions newest first$")
{
	ScenarioScope<Scenario> s;
	ASSERT_NO_FATAL_FAILURE(s->inventory());
	ASSERT_EQ(publisher_repository_versions_count(s->catalog), 2u);
	const auto *items = publisher_repository_versions_data(s->catalog);
	EXPECT_EQ(s->name, items[0].name);
	EXPECT_EQ(s->name, items[1].name);
	EXPECT_EQ(s->version, items[0].version);
	EXPECT_EQ(s->previous, items[1].version);
	EXPECT_GT(items[0].last_added_unix_ms, 0);
	EXPECT_GT(items[1].last_added_unix_ms, 0);
}

WHEN("^I change \"([^\"]+)\" to \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, name);
	REGEX_PARAM(std::string, bytes);
	ScenarioScope<Scenario> s;
	publisher_test::write(s->tree / name, bytes);
}

THEN("^a new independent version is stored$")
{
	ScenarioScope<Scenario> s;
	EXPECT_NE(s->version, s->previous);
}

THEN("^the release selection still contains the previous version$")
{
	ScenarioScope<Scenario> s;
	publisher_selections *selections = nullptr;
	ASSERT_EQ(publisher_workspace_selections(s->workspace, &selections,
		&s->error), PUBLISHER_OK) << s->error.message;
	ASSERT_EQ(publisher_selections_count(selections), 1u);
	EXPECT_EQ(s->previous,
		publisher_selections_data(selections)[0].version);
	publisher_selections_free(&selections);
}

WHEN("^I move the asset tree away$")
{
	ScenarioScope<Scenario> s;
	fs::rename(s->tree, s->temporary.path / "Moved Tree");
}

WHEN("^I try adding \"([^\"]+)\" and \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, first);
	REGEX_PARAM(std::string, second);
	ScenarioScope<Scenario> s;
	s->command({"add", first, second}, true);
}

THEN("^the addition fails without success output$")
{
	ScenarioScope<Scenario> s;
	EXPECT_EQ(s->cli.exit_code, 1) << s->cli.error;
	EXPECT_TRUE(s->cli.output.empty());
	EXPECT_FALSE(s->cli.error.empty());
}

THEN("^the failure confirms no public versions were written$")
{
	ScenarioScope<Scenario> s;
	EXPECT_NE(s->cli.error.find("No public versions written"),
		std::string::npos);
	EXPECT_EQ(s->cli.error.find("Immutable output may remain"),
		std::string::npos);
	EXPECT_TRUE(fs::is_empty(s->repository / "versions"));
}

WHEN("^I try adding the directory \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, path);
	ScenarioScope<Scenario> s;
	s->command({"add", path}, true);
}

WHEN("^I try adding a file outside the tree$")
{
	ScenarioScope<Scenario> s;
	fs::path outside = s->temporary.path / "outside.bin";
	publisher_test::write(outside, "outside");
	s->command({"add", outside.u8string()}, true);
}

WHEN("^another tree adds \"([^\"]+)\" containing \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, path);
	REGEX_PARAM(std::string, bytes);
	ScenarioScope<Scenario> s;
	s->tree = s->temporary.path / "Second Tree";
	publisher_test::write(s->tree / path, bytes);
	publisher_tree *tree = nullptr;
	ASSERT_EQ(publisher_tree_init(s->tree.u8string().c_str(),
		s->repository.u8string().c_str(), &tree, &s->error),
		PUBLISHER_OK) << s->error.message;
	publisher_tree_close(&tree);
	s->command({"add", path}, true);
	s->remember();
}

THEN("^both exact versions remain readable in the shared repository$")
{
	ScenarioScope<Scenario> s;
	EXPECT_NE(s->version, s->previous);
	publisher_version *version = s->read_version();
	publisher_version_free(&version);
	s->version.swap(s->previous);
	version = s->read_version();
	publisher_version_free(&version);
	s->version.swap(s->previous);
}

THEN("^the stored encoding is \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, encoding);
	ScenarioScope<Scenario> s;
	publisher_version *version = s->read_version();
	ASSERT_NE(version, nullptr);
	const publisher_file_info *info = publisher_version_info(version);
	EXPECT_STREQ(info->encoding == PUBLISHER_RAW ? "raw" : "zlib",
		encoding.c_str());
	publisher_version_free(&version);
}

WHEN("^I remove the selected name$")
{
	ScenarioScope<Scenario> s;
	s->command({"remove", s->name});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
}

THEN("^the stored version remains readable$")
{
	ScenarioScope<Scenario> s;
	publisher_version *version = s->read_version();
	publisher_version_free(&version);
}

GIVEN("^a published base release with the chosen asset$")
{
	ScenarioScope<Scenario> s;
	publisher_test::write(s->tree / "bin/base.bin", "base data");
	s->command({"add", "bin/base.bin"}, true);
	s->remember();
	s->command({"select", s->name, s->version});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
	s->command({"commit", "base001"});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
}

WHEN("^I remove the asset from my shared draft$")
{
	ScenarioScope<Scenario> s;
	s->command({"remove", s->name});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
}

WHEN("^I start a separate draft from the reviewed live channel$")
{
	ScenarioScope<Scenario> s;
	s->command({"channel", "revision", "live"});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
	std::smatch match;
	const std::regex revision("\"revision\":\"([0-9a-f]{64})\"");
	ASSERT_TRUE(std::regex_search(s->cli.output, match, revision));
	s->channel_revision = match[1];
	s->cli = publisher_acceptance::run_cli({"--json", "init",
		s->copied_workspace.u8string(), "--from",
		(s->root / "releases").u8string(), "--channel", "live",
		"--expected-revision", s->channel_revision}, s->temporary.path);
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
}

THEN("^the separate draft contains the original asset$")
{
	ScenarioScope<Scenario> s;
	s->cli = publisher_acceptance::run_cli({"--json", "--workspace",
		s->copied_workspace.u8string(), "selections"},
		s->temporary.path);
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
	EXPECT_NE(s->cli.output.find(s->version), std::string::npos);
}

THEN("^the shared draft still has my unpublished removal$")
{
	ScenarioScope<Scenario> s;
	s->command({"status"});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
	EXPECT_NE(s->cli.output.find(s->version), std::string::npos);
	EXPECT_NE(s->cli.output.find("removed"), std::string::npos);
}

THEN("^the old review cannot move the live channel back to \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, release);
	ScenarioScope<Scenario> s;
	s->command({"channel", "set", "live", release, "--expected-revision",
		s->channel_revision});
	ASSERT_EQ(s->cli.exit_code, 1) << s->cli.error;
	EXPECT_NE(s->cli.error.find("conflict"), std::string::npos);
}

WHEN("^I publish an independent copy \"([^\"]+)\" of \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, copy);
	REGEX_PARAM(std::string, source);
	ScenarioScope<Scenario> s;
	const std::string root = s->copied_workspace.u8string();
	s->cli = publisher_acceptance::run_cli({"--json", "--progress", "never",
		"init", root, "--from", (s->root / "releases").u8string(),
		"--release", source}, s->temporary.path);
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
	s->cli = publisher_acceptance::run_cli({"--json", "--progress", "never",
		"--workspace", root, "commit", copy}, s->temporary.path);
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
}

THEN("^copied release \"([^\"]+)\" still contains the previous version$")
{
	REGEX_PARAM(std::string, name);
	ScenarioScope<Scenario> s;
	s->cli = publisher_acceptance::run_cli({"--json", "--progress", "never",
		"--workspace", s->copied_workspace.u8string(), "show", name},
		s->temporary.path);
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
	EXPECT_NE(s->cli.output.find(s->previous), std::string::npos);
	EXPECT_EQ(s->cli.output.find(s->version), std::string::npos);
}

WHEN("^I initialize another workspace from that release$")
{
	ScenarioScope<Scenario> s;
	std::string from = (s->root / "releases").u8string();
	publisher_workspace_close(&s->workspace);
	s->root = s->temporary.path / "Imported Workspace";
	publisher_init_options options{};
	options.release_repository = from.c_str();
	options.release = "base001";
	ASSERT_EQ(publisher_workspace_init(s->root.u8string().c_str(), &options,
		nullptr, nullptr, &s->workspace, &s->error), PUBLISHER_OK)
		<< s->error.message;
}

THEN("^the imported selection contains the exact base version$")
{
	ScenarioScope<Scenario> s;
	publisher_selections *selections = nullptr;
	ASSERT_EQ(publisher_workspace_selections(s->workspace, &selections,
		&s->error), PUBLISHER_OK) << s->error.message;
	ASSERT_EQ(publisher_selections_count(selections), 1u);
	EXPECT_EQ(s->version, publisher_selections_data(selections)[0].version);
	publisher_selections_free(&selections);
}

THEN("^the imported workspace has no copied file metadata or objects$")
{
	ScenarioScope<Scenario> s;
	for (const char *child : {"versions", "objects"})
		EXPECT_TRUE(fs::is_empty(s->root / "files" / child));
}

THEN("^it has not published the imported release$")
{
	ScenarioScope<Scenario> s;
	EXPECT_FALSE(fs::exists(s->root / "releases/snapshots/base001.bin"));
}

GIVEN("^an unfamiliar exact asset version$")
{
	ScenarioScope<Scenario> s;
	s->name = "bin/unavailable.bin";
	s->version = unknown_version(s->name);
}

WHEN("^I remove the stored metadata$")
{
	ScenarioScope<Scenario> s;
	fs::remove(s->repository / "versions" / (s->version + ".json"));
}

THEN("^the verification output does not claim complete verification$")
{
	ScenarioScope<Scenario> s;
	s->command({"verify", s->release_name});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
	EXPECT_NE(s->cli.output.find("\"external_references\":1"),
		std::string::npos);
}

WHEN("^I corrupt the stored payload$")
{
	ScenarioScope<Scenario> s;
	publisher_version *version = s->read_version();
	ASSERT_NE(version, nullptr);
	std::string digest = publisher_version_info(version)->sha256;
	publisher_version_free(&version);
	publisher_test::write(s->repository / "objects" / digest, "corrupt");
}

THEN("^verification fails with an integrity error$")
{
	ScenarioScope<Scenario> s;
	s->command({"verify", s->release_name});
	EXPECT_EQ(s->cli.exit_code, 1);
	EXPECT_NE(s->cli.error.find("\"error\":\"integrity\""),
		std::string::npos) << s->cli.error;
}

THEN("^human show displays the full manifest with indentation$")
{
	ScenarioScope<Scenario> s;
	s->cli = publisher_acceptance::run_cli({"--workspace",
		s->root.u8string(),
		"show", s->release_name}, s->temporary.path);
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
	EXPECT_NE(s->cli.output.find("\n  \"archives\": "), std::string::npos);
	EXPECT_NE(s->cli.output.find(s->selected), std::string::npos);
}

THEN("^JSON show matches the published snapshot contents$")
{
	ScenarioScope<Scenario> s;
	s->command({"show", s->release_name});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
	publisher_release *release = nullptr;
	publisher_buffer *json = nullptr;
	ASSERT_EQ(publisher_read_release((s->root / "releases").u8string()
		.c_str(), s->release_name.c_str(), nullptr, nullptr, &release,
		&s->error), PUBLISHER_OK) << s->error.message;
	ASSERT_EQ(publisher_release_encode(publisher_release_info_get(release),
		&json, &s->error), PUBLISHER_OK) << s->error.message;
	EXPECT_EQ(s->cli.output, std::string(
		(const char *)publisher_buffer_data(json),
		publisher_buffer_size(json)));
	publisher_buffer_free(&json);
	publisher_release_free(&release);
}

GIVEN("^a selected exact loose executable version$")
{
	ScenarioScope<Scenario> s;
	s->name = "game.exe";
	s->version = unknown_version(s->name);
	s->command({"select", s->name, s->version, "--loose"});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
}

WHEN("^I set launch arguments to \"([^\"]+)\", \"([^\"]+)\", \"([^\"]*)\"$")
{
	REGEX_PARAM(std::string, first);
	REGEX_PARAM(std::string, second);
	REGEX_PARAM(std::string, third);
	ScenarioScope<Scenario> s;
	s->command({"entrypoint", "set", s->name, "--arg=" + first,
		"--arg=" + second, "--arg=" + third});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
}

THEN("^inspecting launch settings preserves all three literal arguments$")
{
	ScenarioScope<Scenario> s;
	s->command({"entrypoint"});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
	EXPECT_NE(s->cli.output.find("[\"--fullscreen\",\"Player One\",\"\"]"),
		std::string::npos);
}

WHEN("^I clear launch settings$")
{
	ScenarioScope<Scenario> s;
	s->command({"entrypoint", "clear"});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
}

THEN("^inspecting launch settings has no executable or arguments$")
{
	ScenarioScope<Scenario> s;
	s->command({"entrypoint"});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
	EXPECT_NE(s->cli.output.find("\"entrypoint\":null"), std::string::npos);
	EXPECT_NE(s->cli.output.find("\"run_arguments\":[]"),
		std::string::npos);
}

GIVEN("^an external executable \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, filename);
	ScenarioScope<Scenario> s;
	s->external = s->temporary.path / "Build Output" / filename;
	publisher_test::write(s->external, std::string(65536, 'X'));
	s->private_tree = publisher_test::read(s->tree /
		".publisher/tree.json");
	s->private_workspace = publisher_test::read(s->root /
		".publisher/state.sqlite3");
}

WHEN("^I add the external file directly$")
{
	ScenarioScope<Scenario> s;
	s->cli = publisher_acceptance::run_cli({"--json", "--progress",
		"never", "add", s->external.u8string(), "--repository",
		s->repository.u8string()}, s->temporary.path);
	s->remember();
}

WHEN("^I add the external file directly as \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, target);
	ScenarioScope<Scenario> s;
	s->cli = publisher_acceptance::run_cli({"--json", "--progress",
		"never", "add", s->external.u8string(), "--repository",
		s->repository.u8string(), "--as", target}, s->temporary.path);
	s->remember();
}

WHEN("^I add the external file with an explicit capture policy$")
{
	ScenarioScope<Scenario> s;
	s->cli = publisher_acceptance::run_cli({"--json", "--progress",
		"never", "add", s->external.u8string(), "--repository",
		s->repository.u8string(), "--as", "bin/repacked.bin",
		"--compression", "never", "--cached-header",
		"prefix", "--header-prefix-size", "4"}, s->temporary.path);
	s->remember();
}

THEN("^the stored file is compressed with no header or placement$")
{
	ScenarioScope<Scenario> s;
	publisher_version *version = s->read_version();
	ASSERT_NE(version, nullptr);
	const publisher_file_info *info = publisher_version_info(version);
	EXPECT_EQ(info->encoding, PUBLISHER_ZLIB);
	EXPECT_EQ(info->header_recipe.mode, PUBLISHER_HEADER_NONE);
	EXPECT_EQ(info->header_size, 0u);
	EXPECT_NE(info->logical_sha256, nullptr);
	publisher_version_free(&version);
}

THEN("^direct addition left tree and workspace state unchanged$")
{
	ScenarioScope<Scenario> s;
	EXPECT_EQ(s->private_tree, publisher_test::read(s->tree /
		".publisher/tree.json"));
	EXPECT_EQ(s->private_workspace, publisher_test::read(s->root /
		".publisher/state.sqlite3"));
	EXPECT_FALSE(fs::exists(s->tree / ".publisher/cache.sqlite3"));
	EXPECT_FALSE(fs::exists(s->external.parent_path() / ".publisher"));
	EXPECT_TRUE(fs::is_regular_file(s->repository /
		".publisher/repository.sqlite3"));
}

WHEN("^I choose the stored executable as the entrypoint$")
{
	ScenarioScope<Scenario> s;
	s->command({"entrypoint", "set", s->name, "--no-args"});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
}

WHEN("^I remove the external source$")
{
	ScenarioScope<Scenario> s;
	ASSERT_TRUE(fs::remove(s->external));
}

WHEN("^I change the external file$")
{
	ScenarioScope<Scenario> s;
	publisher_test::write(s->external, "updated executable bytes");
}

THEN("^release \"([^\"]+)\" launches \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, name);
	REGEX_PARAM(std::string, entrypoint);
	ScenarioScope<Scenario> s;
	publisher_release *release = nullptr;
	ASSERT_EQ(publisher_read_release((s->root / "releases").u8string()
		.c_str(), name.c_str(), nullptr, nullptr, &release, &s->error),
		PUBLISHER_OK) << s->error.message;
	const publisher_release_info *info =
		publisher_release_info_get(release);
	EXPECT_STREQ(info->entrypoint, entrypoint.c_str());
	publisher_release_free(&release);
}

THEN("^the stored asset has a four-byte cached header$")
{
	ScenarioScope<Scenario> s;
	publisher_version *version = s->read_version();
	ASSERT_NE(version, nullptr);
	const publisher_file_info *info = publisher_version_info(version);
	EXPECT_EQ(info->header_recipe.mode, PUBLISHER_HEADER_PREFIX);
	EXPECT_EQ(info->header_size, 4u);
	publisher_version_free(&version);
}

GIVEN("^named private and public file repositories$")
{
	ScenarioScope<Scenario> s;
	s->command({"repository", "rename", "default", "private"});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
	fs::path public_root = s->temporary.path / "Public Files";
	s->command({"repository", "add", "public", public_root.u8string()});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
	EXPECT_FALSE(fs::exists(public_root));
}

WHEN("^I store and select an executable from each named repository$")
{
	ScenarioScope<Scenario> s;
	const char *aliases[] = {"private", "public"};
	fs::path roots[] = {s->repository,
		s->temporary.path / "Public Files"};
	for (size_t i = 0; i < 2; ++i) {
		std::string filename = std::string(aliases[i]) + ".exe";
		fs::path source = s->temporary.path / "Build" / filename;
		publisher_test::write(source, filename + " executable bytes");
		s->cli = publisher_acceptance::run_cli({"--json", "add",
			source.u8string(), "--repository", roots[i].u8string()},
			s->temporary.path);
		ASSERT_NO_FATAL_FAILURE(s->remember());
		s->command({"repository", "use", aliases[i]});
		ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
		s->command({"select", s->name, s->version, "--loose"});
		ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
		s->mixed_names.push_back(s->name);
		s->mixed_versions.push_back(s->version);
		s->mixed_roots.push_back(roots[i]);
	}
}

THEN("^the private and public connections persist with public active$")
{
	ScenarioScope<Scenario> s;
	s->command({"repository", "list"});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
	EXPECT_TRUE(std::regex_search(s->cli.output,
		std::regex("\"name\":\"private\"[^}]*\"active\":false")));
	EXPECT_TRUE(std::regex_search(s->cli.output,
		std::regex("\"name\":\"public\"[^}]*\"active\":true")));
}

THEN("^release \"([^\"]+)\" contains both repository selections$")
{
	REGEX_PARAM(std::string, name);
	ScenarioScope<Scenario> s;
	publisher_release *release = nullptr;
	ASSERT_EQ(publisher_read_release((s->root / "releases").u8string()
		.c_str(), name.c_str(), nullptr, nullptr, &release, &s->error),
		PUBLISHER_OK) << s->error.message;
	const publisher_release_info *info =
		publisher_release_info_get(release);
	ASSERT_EQ(info->entry_count, 2u);
	std::vector<std::string> expected = s->mixed_versions;
	std::sort(expected.begin(), expected.end());
	for (size_t i = 0; i < info->entry_count; ++i) {
		EXPECT_EQ(expected[i].substr(0, 64), info->entries[i].name);
		EXPECT_EQ(expected[i], info->entries[i].version);
		EXPECT_EQ(info->entries[i].kind, PUBLISHER_LOOSE);
	}
	publisher_release_free(&release);
}

WHEN("^I disconnect the inactive private repository$")
{
	ScenarioScope<Scenario> s;
	s->command({"repository", "remove", "private"});
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
}

THEN("^both repository selections and stored versions remain$")
{
	ScenarioScope<Scenario> s;
	publisher_selections *selections = nullptr;
	ASSERT_EQ(publisher_workspace_selections(s->workspace, &selections,
		&s->error), PUBLISHER_OK) << s->error.message;
	ASSERT_EQ(publisher_selections_count(selections), 2u);
	const publisher_selection *items =
		publisher_selections_data(selections);
	for (size_t i = 0; i < 2; ++i) {
		EXPECT_EQ(s->mixed_names[i], items[i].name);
		EXPECT_EQ(s->mixed_versions[i], items[i].version);
		std::string root = s->mixed_roots[i].u8string();
		const char *roots[] = {root.c_str()};
		publisher_version *version = nullptr;
		EXPECT_EQ(publisher_read_version(roots, 1,
			s->mixed_names[i].c_str(), s->mixed_versions[i].c_str(),
			nullptr, nullptr, &version, &s->error), PUBLISHER_OK)
			<< s->error.message;
		publisher_version_free(&version);
	}
	publisher_selections_free(&selections);
}

WHEN("^I add the same private executable to the public repository$")
{
	ScenarioScope<Scenario> s;
	fs::path source = s->temporary.path / "Build" / "private.exe";
	s->cli = publisher_acceptance::run_cli({"--json", "add",
		source.u8string(), "--repository",
		s->mixed_roots[1].u8string()}, s->temporary.path);
	ASSERT_NO_FATAL_FAILURE(s->remember());
	EXPECT_EQ(s->version, s->mixed_versions[0]);
}

WHEN("^I corrupt the inactive private repository copy$")
{
	ScenarioScope<Scenario> s;
	std::string root = s->mixed_roots[0].u8string();
	const char *roots[] = {root.c_str()};
	publisher_version *version = nullptr;
	ASSERT_EQ(publisher_read_version(roots, 1, s->mixed_names[0].c_str(),
		s->mixed_versions[0].c_str(), nullptr, nullptr, &version,
		&s->error), PUBLISHER_OK) << s->error.message;
	const publisher_file_info *info = publisher_version_info(version);
	publisher_test::write(s->mixed_roots[0] / "objects" / info->sha256,
		"corrupt private copy");
	publisher_version_free(&version);
}

GIVEN("^I have captured a version in a new packed workspace repository$")
{
	ScenarioScope<Scenario> scenario;
	scenario->cli = publisher_acceptance::run_cli({
		"init", scenario->root.u8string(),
		"--repository", scenario->repository.u8string()
	}, scenario->temporary.path);
	ASSERT_EQ(scenario->cli.exit_code, 0) << scenario->cli.error;
	auto source = scenario->temporary.path / "game.exe";
	publisher_test::write(source, "verified HOGG test payload");
	scenario->cli = publisher_acceptance::run_cli({
		"--json", "add", source.u8string(),
		"--repository", scenario->repository.u8string()
	}, scenario->temporary.path);
	scenario->remember();
}

THEN("^consumers cannot read that exact version from the repository$")
{
	ScenarioScope<Scenario> scenario;
	auto root = scenario->repository.u8string();
	const char *roots[] = {root.c_str()};
	publisher_version *version = nullptr;
	EXPECT_EQ(publisher_read_version(roots, 1, scenario->name.c_str(),
		scenario->version.c_str(), nullptr, nullptr, &version,
		&scenario->error), PUBLISHER_NOT_FOUND);
	EXPECT_EQ(version, nullptr);
	publisher_version_free(&version);
}

WHEN("^I pack the pending versions$")
{
	ScenarioScope<Scenario> scenario;
	scenario->command({"repository", "pack"});
	ASSERT_EQ(scenario->cli.exit_code, 0) << scenario->cli.error;
}

THEN("^the repository publishes a binary pack catalog$")
{
	ScenarioScope<Scenario> scenario;
	const auto catalog = publisher_test::read(
		scenario->repository / "catalog.bin");
	EXPECT_EQ(catalog.compare(0, 8, "\x89PCAT\r\n\x01", 8), 0);
	EXPECT_EQ(catalog.find(scenario->version), std::string::npos);
}

THEN("^consumers can verify the exact captured version$")
{
	ScenarioScope<Scenario> scenario;
	auto root = scenario->repository.u8string();
	const char *roots[] = {root.c_str()};
	publisher_version *version = scenario->read_version();
	ASSERT_NE(version, nullptr) << scenario->error.message;
	EXPECT_EQ(publisher_verify_version(roots, 1, version, nullptr, nullptr,
		&scenario->error), PUBLISHER_OK) << scenario->error.message;
	publisher_version_free(&version);
}

WHEN("^I retire the exact packed version$")
{
	ScenarioScope<Scenario> scenario;
	scenario->command({"repository", "retire", scenario->version});
	ASSERT_EQ(scenario->cli.exit_code, 0) << scenario->cli.error;
}

THEN("^the repository lists the retired version with its fingerprint$")
{
	ScenarioScope<Scenario> scenario;
	scenario->command({"repository", "retired"});
	ASSERT_EQ(scenario->cli.exit_code, 0) << scenario->cli.error;
	EXPECT_NE(scenario->cli.output.find(scenario->name), std::string::npos);
	EXPECT_NE(scenario->cli.output.find(scenario->version),
		std::string::npos);
}

WHEN("^I restore the exact packed version$")
{
	ScenarioScope<Scenario> scenario;
	scenario->command({"repository", "restore", scenario->version});
	ASSERT_EQ(scenario->cli.exit_code, 0) << scenario->cli.error;
}

WHEN("^I publish the captured version loose as \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, release);
	ScenarioScope<Scenario> scenario;
	scenario->command({"select", scenario->name, scenario->version,
		"--loose"});
	ASSERT_EQ(scenario->cli.exit_code, 0) << scenario->cli.error;
	scenario->command({"commit", release});
	ASSERT_EQ(scenario->cli.exit_code, 0) << scenario->cli.error;
	scenario->previous = release;
}

WHEN("^I publish the captured version in a HOGG as \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, release);
	ScenarioScope<Scenario> scenario;
	scenario->command({"select", scenario->name, scenario->version,
		"--archive", "piggs/moved.hogg"});
	ASSERT_EQ(scenario->cli.exit_code, 0) << scenario->cli.error;
	scenario->command({"commit", release});
	ASSERT_EQ(scenario->cli.exit_code, 0) << scenario->cli.error;
	scenario->release_name = release;
}

THEN("^both layouts reference the same captured version$")
{
	ScenarioScope<Scenario> scenario;
	auto releases = (scenario->root / "releases").u8string();
	const struct {
		const std::string *name;
		const char *archive;
	} layouts[] = {
		{&scenario->previous, nullptr},
		{&scenario->release_name, "piggs/moved.hogg"}
	};
	for (const auto &layout : layouts) {
		publisher_release *release = nullptr;
		ASSERT_EQ(publisher_read_release(releases.c_str(),
			layout.name->c_str(), nullptr, nullptr, &release,
			&scenario->error), PUBLISHER_OK)
			<< scenario->error.message;
		const auto *info = publisher_release_info_get(release);
		EXPECT_EQ(info->entry_count, 1u);
		if (info->entry_count == 1) {
			EXPECT_STREQ(info->entries[0].version,
				scenario->version.c_str());
			EXPECT_STREQ(info->entries[0].archive, layout.archive);
		}
		publisher_release_free(&release);
	}
}

WHEN("^I verify it using a payload mirror and two ordered fallbacks$")
{
	ScenarioScope<Scenario> s;
	auto *version = s->read_version();
	ASSERT_NE(version, nullptr);
	auto object = fs::path("objects") /
		publisher_version_info(version)->sha256;
	publisher_version_free(&version);
	auto mirror = s->temporary.path / "Payload Mirror";
	auto first = s->temporary.path / "First Fallback";
	auto descriptor = fs::path("versions") / (s->version + ".json");
	publisher_test::write(mirror / object,
		publisher_test::read(s->repository / object));
	publisher_test::write(first / descriptor,
		publisher_test::read(s->repository / descriptor));
	s->cli = publisher_acceptance::run_cli({"--json", "verify", s->name,
		s->version, "--repository", mirror.u8string(), "--fallback",
		first.u8string(), "--fallback=" + s->repository.u8string()},
		s->temporary.path);
	ASSERT_EQ(s->cli.exit_code, 0) << s->cli.error;
}

THEN("^the mirror supplies the payload and the first fallback supplies "
	"metadata$")
{
	ScenarioScope<Scenario> s;
	EXPECT_NE(s->cli.output.find("\"providers\":{\"metadata\":1,"
		"\"payload\":0,"), std::string::npos) << s->cli.output;
}

THEN("^the second fallback supplies the cached header$")
{
	ScenarioScope<Scenario> s;
	EXPECT_NE(s->cli.output.find("\"header\":2}"), std::string::npos)
		<< s->cli.output;
}

WHEN("^I capture a work in progress revision of the same file$")
{
	ScenarioScope<Scenario> scenario;
	auto source = scenario->temporary.path / "game.exe";
	publisher_test::write(source, "work in progress");
	scenario->cli = publisher_acceptance::run_cli({
		"--json", "add", source.u8string(), "--wip",
		"--repository", scenario->repository.u8string()
	}, scenario->temporary.path);
	scenario->remember();
}

WHEN("^I promote the tested revision$")
{
	ScenarioScope<Scenario> scenario;
	scenario->command({"repository", "promote", scenario->version});
	ASSERT_EQ(scenario->cli.exit_code, 0) << scenario->cli.error;
}
