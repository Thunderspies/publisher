#include "../catalog_fixture.hpp"
#include "../support.hpp"
#include "../../launcher/state.h"
#include "../../launcher/transaction.h"
#include "../../src/internal.h"
#include <gtest/gtest.h>
#include <array>
#include <chrono>
#include <cstring>
#include <future>
#include <initializer_list>
#include <set>
#include <thread>
#include <vector>
#ifdef PL_PIGGLE_SESSION
#include <piggle/piggle.h>
#endif

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/stat.h>
#endif

namespace fs = std::filesystem;

class LauncherInstall : public testing::Test {
protected:
	publisher_test::TemporaryDirectory temporary;
	fs::path repository = temporary.path / "files";
	fs::path releases = temporary.path / "releases";
	fs::path install = temporary.path / "game";
	publisher_error error{};
	std::string source;
	std::string root = repository.u8string();
	std::string destination = install.u8string();
	const char *roots[1] = {root.c_str()};
	pl_options options{};
	pl_result result{};
	std::vector<publisher_version *> versions;

	fs::path sidecar()
	{
		return install / ".launcher";
	}

	fs::path accepted_state_path()
	{
		auto pending = sidecar() / "transaction" / "base" /
			"state.json";
		return fs::exists(pending) ? pending :
			sidecar() / "state.json";
	}

	void expect_pending(const char *name, bool committed)
	{
		pl_fs *installed = nullptr, *saved = nullptr;
		pl_transaction *pending = nullptr;
		char identity[128]{};
		ASSERT_EQ(pl_fs_open(destination.c_str(), 0, &installed,
			&error), PUBLISHER_OK) << error.message;
		EXPECT_EQ(pl_fs_identity(installed, identity, &error),
			PUBLISHER_OK) << error.message;
		pl_fs_close(&installed);
		ASSERT_EQ(pl_fs_open(sidecar().u8string().c_str(), 0, &saved,
			&error), PUBLISHER_OK) << error.message;
		EXPECT_EQ(pl_fs_lock(saved, &error), PUBLISHER_OK)
			<< error.message;
		EXPECT_EQ(pl_transaction_open(saved, identity, &pending,
			&error), PUBLISHER_OK) << error.message;
		EXPECT_NE(pending, nullptr);
		if (pending) {
			const auto *pinned = pl_transaction_release(pending);
			EXPECT_STREQ(publisher_release_info_get(pinned)->name,
				name);
			EXPECT_EQ(pl_transaction_committed(pending), committed);
		}
		pl_transaction_close(&pending);
		pl_fs_close(&saved);
		EXPECT_FALSE(fs::exists(sidecar() / "state.json"));
	}

	pl_inventory inventory()
	{
		pl_fs *installed = nullptr, *saved = nullptr;
		pl_inventory state{};
		char identity[128]{};
		EXPECT_EQ(pl_fs_open(destination.c_str(), 0, &installed,
			&error), PUBLISHER_OK) << error.message;
		EXPECT_EQ(pl_fs_identity(installed, identity, &error),
			PUBLISHER_OK) << error.message;
		const auto dir = accepted_state_path().parent_path();
		EXPECT_EQ(pl_fs_open(dir.u8string().c_str(), 0, &saved,
			&error), PUBLISHER_OK) << error.message;
		EXPECT_EQ(pl_state_load(saved, identity, &state, &error),
			PUBLISHER_OK) << error.message;
		pl_fs_close(&saved);
		pl_fs_close(&installed);
		return state;
	}

	void SetUp() override
	{
		options.install = destination.c_str();
		options.repositories = roots;
		options.repository_count = 1;
	}

	void TearDown() override
	{
		for (auto *version : versions)
			publisher_version_free(&version);
	}

	std::string capture(const char *name, const std::string &bytes,
		publisher_file_kind kind = PUBLISHER_LOOSE,
		const publisher_header_recipe *recipe = nullptr)
	{
		fs::path path = temporary.path / "source";
		publisher_test::write(path, bytes);
		publisher_version *version = nullptr;
		EXPECT_EQ(publisher_capture_version(root.c_str(),
			path.u8string().c_str(), name, recipe,
			kind == PUBLISHER_LOOSE ? PUBLISHER_COMPRESSION_NEVER :
				PUBLISHER_COMPRESSION_AUTO,
			nullptr, nullptr, &version, &error), PUBLISHER_OK)
			<< error.message;
		versions.push_back(version);
		return version ? publisher_version_info(version)->version : "";
	}

	void publish(const char *name,
		const std::vector<publisher_release_entry> &entries,
		const std::vector<const char *> &archives = {},
		const char *entrypoint = nullptr)
	{
		publisher_release_info info{};
		info.name = name;
		info.entries = entries.data();
		info.entry_count = entries.size();
		info.archives = archives.data();
		info.archive_count = archives.size();
		info.entrypoint = entrypoint;
		publisher_buffer *bytes = nullptr;
		ASSERT_EQ(publisher_release_encode(&info, &bytes, &error),
			PUBLISHER_OK) << error.message;
		source = (releases / "snapshots" /
			(std::string(name) + ".bin")).u8string();
		publisher_test::write(source, std::string((const char *)
			publisher_buffer_data(bytes),
			publisher_buffer_size(bytes)));
		publisher_buffer_free(&bytes);
		options.source = source.c_str();
	}

	void verify_archive(const char *archive,
		std::initializer_list<size_t> members)
	{
		std::vector<pl_archive_file> expected;
		for (size_t index : members) {
			const auto *version = versions[index];
			const auto *info = publisher_version_info(version);
			expected.push_back({info});
		}
		pl_fs *installed = nullptr;
		ASSERT_EQ(pl_fs_open(destination.c_str(), 0, &installed,
			&error), PUBLISHER_OK) << error.message;
		EXPECT_EQ(pl_archive_verify(installed, archive, expected.data(),
			expected.size(), nullptr, nullptr, &error),
			PUBLISHER_OK) << error.message;
		pl_fs_close(&installed);
	}

#ifdef PL_PIGGLE_SESSION
	void write_pigg(const fs::path &path, const char *name,
		const std::string &bytes)
	{
		fs::create_directories(path.parent_path());
		pg_context *context = nullptr;
		pg_archive_builder *builder = nullptr;
		pg_error detail{};
		const std::string output = path.u8string();
		ASSERT_EQ(pg_context_open(&context, &detail), PG_OK);
		ASSERT_EQ(pg_archive_builder_create(context, output.c_str(),
			PG_PIGG2, 0, &builder, &detail),
			PG_OK) << detail.message;
		pg_entry_options entry{};
		entry.compression = PG_COMPRESS_FORCE;
		ASSERT_EQ(pg_archive_builder_write_all(builder, name,
			bytes.data(), bytes.size(), &entry, &detail), PG_OK)
			<< detail.message;
		ASSERT_EQ(pg_archive_builder_finish(builder, &detail), PG_OK)
			<< detail.message;
		EXPECT_EQ(pg_archive_builder_close(&builder, &detail), PG_OK);
		EXPECT_EQ(pg_context_close(&context, &detail), PG_OK);
	}
#endif

	void opaque_header(size_t index, const char *digest)
	{
		auto info = *publisher_version_info(versions[index]);
		info.header_sha256 = digest;
		publisher_buffer *metadata = nullptr;
		ASSERT_EQ(publisher_version_encode(&info, &metadata, &error),
			PUBLISHER_OK) << error.message;
		publisher_version *version = nullptr;
		auto status = publisher_version_decode(
			publisher_buffer_data(metadata),
			publisher_buffer_size(metadata), nullptr, &version,
			&error);
		publisher_buffer_free(&metadata);
		ASSERT_EQ(status, PUBLISHER_OK) << error.message;
		publisher_version_free(&versions[index]);
		versions[index] = version;
	}

	void pack(const fs::path &packed,
		const std::vector<std::string> &payloads,
		const std::vector<size_t> &groups = {})
	{
		ASSERT_EQ(versions.size(), payloads.size());
		ASSERT_TRUE(groups.empty() || groups.size() == payloads.size());
		const std::string ids[] = {std::string(64, 'a'),
			std::string(64, 'b')};
		std::string archives[] = {"prefix", "prefix"};
		bool used[] = {groups.empty(), false};
		std::vector<publisher_test::CatalogPack> files;
		std::vector<publisher_test::CatalogObject> objects;
		std::vector<std::pair<std::string, std::string>> metadata;
		std::set<std::string> digests;
		for (size_t i = 0; i < versions.size(); ++i) {
			const auto *info = publisher_version_info(versions[i]);
			publisher_buffer *bytes = nullptr;
			ASSERT_EQ(px_version_serialize(versions[i], &bytes,
				&error), PUBLISHER_OK) << error.message;
			metadata.emplace_back(info->version, std::string(
				(const char *)publisher_buffer_data(bytes),
				publisher_buffer_size(bytes)));
			publisher_buffer_free(&bytes);
			if (!digests.insert(info->sha256).second)
				continue;
			const size_t group = groups.empty() ? 0 : groups[i];
			ASSERT_LT(group, 2u);
			used[group] = true;
			std::string &archive = archives[group];
			objects.push_back({info->sha256, group, archive.size(),
				payloads[i].size()});
			archive += payloads[i];
		}
		for (size_t i = 0; i < 2; ++i) {
			if (!used[i])
				continue;
			if (i != files.size())
				for (auto &object : objects)
					if (object.pack == i)
						object.pack = files.size();
			const auto &archive = archives[i];
			files.push_back({ids[i], archive.size(), i == 0});
			publisher_test::write(packed / "packs" /
				(ids[i] + ".hogg"), archive);
		}
		publisher_test::write(packed / "catalog.bin",
			publisher_test::catalog_fixture(files, objects,
				metadata));
	}

	void channel(const char *name, const char *release)
	{
		ASSERT_EQ(publisher_write_channel(releases.u8string().c_str(),
			name, release, nullptr, nullptr, &error), PUBLISHER_OK)
			<< error.message;
		source = (releases / "channels" /
			(std::string(name) + ".json")).u8string();
		options.source = source.c_str();
	}
};

struct InstallInterruption {
	std::string phase = "install";
	std::string path;
	fs::path changed_path;
	std::string changed_bytes;
	bool directory = false;
	bool cancel = true;
	bool triggered = false;
};

static int interrupt_install(const publisher_progress *progress, void *opaque)
{
	auto *interruption = static_cast<InstallInterruption *>(opaque);
	if (!progress->phase || interruption->phase != progress->phase ||
	    !progress->path || interruption->path != progress->path)
		return 1;
	interruption->triggered = true;
	if (!interruption->changed_path.empty()) {
		if (interruption->directory)
			fs::create_directories(interruption->changed_path);
		else
			publisher_test::write(interruption->changed_path,
				interruption->changed_bytes);
	}
	return !interruption->cancel;
}

static bool tracks_path(const pl_inventory &inventory, const char *path)
{
	for (size_t i = 0; i < inventory.owned.count; ++i)
		if (!strcmp(inventory.owned.items[i], path))
			return true;
	for (size_t i = 0; i < inventory.attempt_count; ++i)
		if (!strcmp(inventory.attempts[i].path, path))
			return true;
	return false;
}

static std::string archive_identity(const fs::path &path)
{
#ifdef _WIN32
	HANDLE file = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
		OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	EXPECT_NE(file, INVALID_HANDLE_VALUE);
	if (file == INVALID_HANDLE_VALUE)
		return {};
	BY_HANDLE_FILE_INFORMATION info{};
	const bool observed = GetFileInformationByHandle(file, &info);
	CloseHandle(file);
	EXPECT_TRUE(observed);
	if (!observed)
		return {};
	return std::to_string(info.dwVolumeSerialNumber) + "/" +
		std::to_string(info.nFileIndexHigh) + "/" +
		std::to_string(info.nFileIndexLow);
#else
	struct stat info{};
	const int status = stat(path.c_str(), &info);
	EXPECT_EQ(status, 0);
	if (status)
		return {};
	return std::to_string(info.st_dev) + "/" + std::to_string(info.st_ino);
#endif
}

TEST_F(LauncherInstall, UpdatesOnlyTheChangedHoggInPlace)
{
	const char *archive = "piggs/assets.hogg";
	const char *stable_archive = "piggs/base.hogg";
	const auto path = install / archive;
	const auto seed = capture("data/seed.bin", "seed bytes",
		PUBLISHER_ASSET);
	const auto stable = capture("data/base.bin", "unchanged base bytes",
		PUBLISHER_ASSET);
	const publisher_release_entry first{nullptr, seed.c_str(),
		PUBLISHER_ASSET, archive};
	const publisher_release_entry base{nullptr, stable.c_str(),
		PUBLISHER_ASSET, stable_archive};
	publish("seed", {first, base});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	const auto identity = archive_identity(path);
	const auto base_identity = archive_identity(install / stable_archive);
	ASSERT_FALSE(identity.empty());
	ASSERT_FALSE(base_identity.empty());

	const auto raw = capture("data/raw.bin", "raw addition",
		PUBLISHER_ASSET);
	const publisher_header_recipe prefix{PUBLISHER_HEADER_PREFIX, 4096, 0};
	const auto zlib = capture("data/encoded.bin", std::string(20000, 'z'),
		PUBLISHER_ASSET, &prefix);
	const auto *raw_info = publisher_version_info(versions[2]);
	const auto *zlib_info = publisher_version_info(versions[3]);
	ASSERT_EQ(raw_info->encoding, PUBLISHER_RAW);
	ASSERT_EQ(zlib_info->encoding, PUBLISHER_ZLIB);
	ASSERT_EQ(zlib_info->header_size, 4096u);
	const auto *seed_info = publisher_version_info(versions[0]);
	ASSERT_TRUE(fs::remove(repository / "objects" / seed_info->sha256));
	publish("extended", {first, base,
		{nullptr, raw.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, zlib.c_str(), PUBLISHER_ASSET, archive}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(archive_identity(path), identity);
	EXPECT_EQ(archive_identity(install / stable_archive), base_identity);
	verify_archive(archive, {0, 2, 3});
	verify_archive(stable_archive, {1});

	source = (releases / "snapshots/seed.bin").u8string();
	options.source = source.c_str();
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(archive_identity(path), identity);
	EXPECT_EQ(archive_identity(install / stable_archive), base_identity);
	verify_archive(archive, {0});
}

static bool corrupt_archive_payload(const fs::path &path, const char *payload)
{
	const auto bytes = publisher_test::read(path);
	const auto offset = bytes.find(payload);
	if (offset == std::string::npos)
		return false;
	const auto previous = fs::last_write_time(path);
	std::fstream output(path, std::ios::binary | std::ios::in |
		std::ios::out);
	output.seekp(offset);
	output.put(bytes[offset] ^ 1);
	output.close();
	if (!output)
		return false;
	fs::last_write_time(path, previous + std::chrono::seconds(1));
	return true;
}

struct ActivationVerification {
	bool activated = false;
	bool reread = false;
};

static int observe_activation(const publisher_progress *event, void *opaque)
{
	auto *state = static_cast<ActivationVerification *>(opaque);
	if (!strcmp(event->phase, "install"))
		state->activated = true;
	if (state->activated && !strcmp(event->phase, "verify"))
		state->reread = true;
	return 1;
}

#ifdef PL_PIGGLE_SESSION
TEST_F(LauncherInstall, ReusesFreshPayloadVerificationAtActivation)
{
	const auto asset = capture("data/fresh.bin", "new archived data",
		PUBLISHER_ASSET);
	const auto loose = capture("fresh.exe", "new loose data");
	const char *archive = "piggs/assets.hogg";
	publish("seed", {{nullptr, asset.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, loose.c_str(), PUBLISHER_LOOSE, nullptr}});
	ActivationVerification verification;
	options.progress = observe_activation;
	options.state = &verification;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_TRUE(verification.activated);
	EXPECT_FALSE(verification.reread);
	verify_archive(archive, {0});
	EXPECT_EQ(publisher_test::read(install / "fresh.exe"),
		"new loose data");
}

TEST_F(LauncherInstall, ReusesFreshStageWhenRestoringTheSameRelease)
{
	const char *archive = "piggs/assets.hogg";
	const auto asset = capture("data/asset.bin", "original archive data",
		PUBLISHER_ASSET);
	const auto loose = capture("launch.exe", "original executable");
	publish("seed", {{nullptr, asset.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, loose.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	publisher_test::write(install / archive, "not a HOGG");
	ASSERT_TRUE(fs::remove(install / "launch.exe"));

	ActivationVerification verification;
	options.progress = observe_activation;
	options.state = &verification;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_TRUE(verification.activated);
	EXPECT_FALSE(verification.reread);
	verify_archive(archive, {0});
	EXPECT_EQ(publisher_test::read(install / "launch.exe"),
		"original executable");

	ASSERT_TRUE(corrupt_archive_payload(install / archive,
		"original archive data"));
	verification = {};
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_TRUE(verification.activated);
	EXPECT_TRUE(verification.reread);
	verify_archive(archive, {0});
}

TEST_F(LauncherInstall, ReusesPreflightVerificationOfRetainedPayloads)
{
	const auto seed = capture("data/seed.bin", "retained archive data",
		PUBLISHER_ASSET);
	const auto asset = capture("data/fresh.bin", "new archived data",
		PUBLISHER_ASSET);
	const char *archive = "piggs/assets.hogg";
	publish("seed", {{nullptr, seed.c_str(), PUBLISHER_ASSET, archive}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	const auto path = install / archive;
	fs::last_write_time(path, fs::last_write_time(path) +
		std::chrono::seconds(1));
	publish("upgrade", {{nullptr, seed.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, asset.c_str(), PUBLISHER_ASSET, archive}});
	ActivationVerification verification;
	options.progress = observe_activation;
	options.state = &verification;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_TRUE(verification.activated);
	EXPECT_FALSE(verification.reread);
	verify_archive(archive, {0, 1});
}

struct ArchiveTamper {
	fs::path archive;
	const char *payload;
	const char *phase = "install";
	const char *path = "z.exe";
	bool changed = false;
};

static int tamper_at_progress(const publisher_progress *event,
	void *opaque)
{
	auto *state = static_cast<ArchiveTamper *>(opaque);
	if (state->changed || strcmp(event->phase, state->phase) ||
	    strcmp(event->path, state->path))
		return 1;
	state->changed = corrupt_archive_payload(state->archive,
		state->payload);
	return state->changed;
}

TEST_F(LauncherInstall, VerifiesMissingArchiveInputsOnceDuringRepair)
{
	const char *archive = "piggs/assets.hogg";
	const auto asset = capture("data/asset.bin", "restored archive data",
		PUBLISHER_ASSET);
	const auto loose = capture("z.exe", "healthy loose data");
	publish("seed", {{nullptr, asset.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, loose.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	ASSERT_TRUE(fs::remove(install / archive));
	options.repair = true;
	ActivationVerification verification;
	options.progress = observe_activation;
	options.state = &verification;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_TRUE(verification.activated);
	EXPECT_FALSE(verification.reread);
	verify_archive(archive, {0});

	publisher_test::write(install / archive, "unreadable original");
	verification = {};
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_TRUE(verification.reread);
	verify_archive(archive, {0});

	ASSERT_TRUE(fs::remove(install / archive));
	ArchiveTamper tamper{install / archive, "restored archive data"};
	options.progress = tamper_at_progress;
	options.state = &tamper;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_INTEGRITY)
		<< error.message;
	EXPECT_TRUE(tamper.changed);
}

TEST_F(LauncherInstall, RechecksFreshlyWrittenArchiveChangedAfterActivation)
{
	const auto asset = capture("data/fresh.bin", "new archived data",
		PUBLISHER_ASSET);
	const auto loose = capture("z.exe", "new loose data");
	const char *archive = "piggs/assets.hogg";
	publish("seed", {{nullptr, asset.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, loose.c_str(), PUBLISHER_LOOSE, nullptr}});
	ArchiveTamper tamper{install / archive, "new archived data"};
	options.progress = tamper_at_progress;
	options.state = &tamper;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_INTEGRITY)
		<< error.message;
	EXPECT_TRUE(tamper.changed);
	expect_pending("seed", true);
	options.progress = nullptr;
	options.state = nullptr;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	verify_archive(archive, {0});
}

TEST_F(LauncherInstall, RechecksRetainedRepairEntryChangedAfterActivation)
{
	const char *archive = "piggs/assets.hogg";
	const auto damaged = capture("a.bin", "entry to repair",
		PUBLISHER_ASSET);
	const auto healthy = capture("b.bin", "healthy at preflight",
		PUBLISHER_ASSET);
	const auto loose = capture("z.exe", "loose data");
	publish("seed", {{nullptr, damaged.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, healthy.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, loose.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	ArchiveTamper tamper{install / archive, "healthy at preflight"};
	ASSERT_TRUE(corrupt_archive_payload(tamper.archive, "entry to repair"));
	options.repair = true;
	options.progress = tamper_at_progress;
	options.state = &tamper;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_INTEGRITY)
		<< error.message;
	EXPECT_TRUE(tamper.changed);
	expect_pending("seed", true);
}

TEST_F(LauncherInstall, DetectsRetainedEntryChangedWhileStagingRepair)
{
	const char *archive = "piggs/assets.hogg";
	const auto a = capture("a.bin", "data to repair", PUBLISHER_ASSET);
	const auto b = capture("b.bin", "retained bytes", PUBLISHER_ASSET);
	publish("seed", {{nullptr, a.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, b.c_str(), PUBLISHER_ASSET, archive}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	ArchiveTamper tamper{install / archive, "retained bytes", "pack",
		"a.bin"};
	ASSERT_TRUE(corrupt_archive_payload(tamper.archive, "data to repair"));
	options.repair = true;
	options.progress = tamper_at_progress;
	options.state = &tamper;
	const auto status = pl_install(&options, &result, &error);
	EXPECT_TRUE(tamper.changed);
	EXPECT_TRUE(status == PUBLISHER_INTEGRITY ||
		status == PUBLISHER_CONFLICT) << error.message;
}

#ifndef _WIN32
TEST_F(LauncherInstall, RejectsReplacedArchiveParentBeforeNextBatch)
{
	const char *archive = "piggs/assets.hogg";
	const auto seed = capture("seed.bin", "seed", PUBLISHER_ASSET);
	std::vector<publisher_release_entry> entries{
		{nullptr, seed.c_str(), PUBLISHER_ASSET, archive}};
	publish("seed", entries);
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;

	for (int i = 0; i < 33; ++i) {
		auto name = "asset" + std::to_string(i);
		capture(name.c_str(), "extra bytes", PUBLISHER_ASSET);
		auto *info = publisher_version_info(versions.back());
		entries.push_back({nullptr, info->version, PUBLISHER_ASSET,
			archive});
	}
	publish("extended", entries);
	struct Replacement {
		fs::path root;
		int announced = 0;
		std::string before;
	} swap{install, 0, {}};
	options.state = &swap;
	options.progress = [](const publisher_progress *event, void *state) {
		auto *swap = (Replacement *)state;
		if (!strcmp(event->phase, "pack") && ++swap->announced == 33) {
			fs::rename(swap->root / "piggs", swap->root / "old");
			swap->before = publisher_test::read(
				swap->root / "old/assets.hogg");
			publisher_test::write(swap->root / "piggs/assets.hogg",
				"untouched");
		}
		return 1;
	};
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CONFLICT)
		<< error.message;
	ASSERT_EQ(swap.announced, 33);
	EXPECT_EQ(publisher_test::read(install / "old/assets.hogg"),
		swap.before);
	EXPECT_EQ(publisher_test::read(install / archive), "untouched");
	expect_pending("extended", false);
}
#endif

TEST_F(LauncherInstall, ResumedActivationRechecksFreshPayloads)
{
	const auto asset = capture("data/fresh.bin", "new archived data",
		PUBLISHER_ASSET);
	const auto loose = capture("fresh.exe", "new loose data");
	const char *archive = "piggs/assets.hogg";
	publish("seed", {{nullptr, asset.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, loose.c_str(), PUBLISHER_LOOSE, nullptr}});
	InstallInterruption stop;
	stop.path = "fresh.exe";
	options.progress = interrupt_install;
	options.state = &stop;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED);
	ASSERT_TRUE(stop.triggered);
	expect_pending("seed", true);
	ActivationVerification verification;
	options.progress = observe_activation;
	options.state = &verification;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_TRUE(verification.activated);
	EXPECT_TRUE(verification.reread);
	verify_archive(archive, {0});
}
#endif

TEST_F(LauncherInstall, ReusesVerificationOfUnchangedArchive)
{
	const char *archive = "piggs/assets.hogg";
	const auto seed = capture("data/seed.bin", "seed bytes",
		PUBLISHER_ASSET);
	publish("seed", {{nullptr, seed.c_str(), PUBLISHER_ASSET, archive}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;

	InstallInterruption verify;
	verify.phase = "verify";
	verify.path = "data/seed.bin";
	options.progress = interrupt_install;
	options.state = &verify;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_FALSE(verify.triggered);

	InstallInterruption recheck;
	recheck.phase = "recheck";
	recheck.path = archive;
	options.state = &recheck;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	EXPECT_TRUE(recheck.triggered);
	EXPECT_FALSE(fs::exists(sidecar() / "transaction"));
	options.state = &verify;

	options.repair = true;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	EXPECT_TRUE(verify.triggered);

	options.repair = false;
	verify.triggered = false;
	const auto path = install / archive;
	const auto before = archive_identity(path);
	const auto modified = fs::last_write_time(path);
	auto bytes = publisher_test::read(path);
	const auto offset = bytes.find("seed bytes");
	ASSERT_NE(offset, std::string::npos);
	bytes[offset] ^= 1;
	publisher_test::write(path, bytes);
	fs::last_write_time(path, modified + std::chrono::seconds(1));
	ASSERT_EQ(archive_identity(path), before);
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	EXPECT_TRUE(verify.triggered);
}

TEST_F(LauncherInstall, ReusesVerificationOfUnchangedLooseFile)
{
	const auto seed = capture("bin/seed.exe", "loose seed bytes");
	publish("seed", {{nullptr, seed.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;

	InstallInterruption verify;
	verify.phase = "verify";
	verify.path = "bin/seed.exe";
	options.progress = interrupt_install;
	options.state = &verify;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_FALSE(verify.triggered);

	options.repair = true;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	EXPECT_TRUE(verify.triggered);
}

TEST_F(LauncherInstall, RechecksChangedArchiveWithSameSnapshotMembership)
{
	const char *archive = "piggs/assets.hogg";
	const auto file = capture("data/seed.bin", "seed bytes",
		PUBLISHER_ASSET);
	const publisher_release_entry entry{nullptr, file.c_str(),
		PUBLISHER_ASSET, archive};
	publish("first", {entry});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;

	const auto path = install / archive;
	const auto modified = fs::last_write_time(path);
	auto bytes = publisher_test::read(path);
	const auto offset = bytes.find("seed bytes");
	ASSERT_NE(offset, std::string::npos);
	bytes[offset] ^= 1;
	publisher_test::write(path, bytes);
	fs::last_write_time(path, modified + std::chrono::seconds(1));

	publish("second", {entry});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	verify_archive(archive, {0});
}

TEST_F(LauncherInstall, ChecksArchiveRecoveryOnIdenticalSnapshot)
{
	const char *archive = "piggs/assets.hogg";
	const auto seed = capture("data/seed.bin", "archive asset",
		PUBLISHER_ASSET);
	publish("seed", {{nullptr, seed.c_str(), PUBLISHER_ASSET, archive}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;

	// The journal can appear before the archive metadata changes.
	const auto journal = install / "piggs/assets.hogg.piggle-redo";
	publisher_test::write(journal, "unfinished archive edit");
	InstallInterruption planning;
	planning.phase = "metadata";
	planning.path = seed;
	options.progress = interrupt_install;
	options.state = &planning;

	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	EXPECT_TRUE(planning.triggered);
	EXPECT_EQ(publisher_test::read(journal), "unfinished archive edit");
}

TEST_F(LauncherInstall, UpdatesChangedSnapshotWithSameReleaseName)
{
	const auto first = capture("bin/seed.exe", "first version");
	publish("seed", {{nullptr, first.c_str(), PUBLISHER_LOOSE}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;

	const auto second = capture("bin/seed.exe", "other version");
	publish("seed", {{nullptr, second.c_str(), PUBLISHER_LOOSE}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(install / "bin/seed.exe"),
		"other version");
}

TEST_F(LauncherInstall, RestoresMissingLooseFileAcrossArchiveUpdates)
{
	const char *archive = "piggs/assets.hogg";
	const auto first = capture("data/first", "old", PUBLISHER_ASSET);
	const auto dll = capture("cg.dll", "library");
	const publisher_release_entry loose{nullptr, dll.c_str(),
		PUBLISHER_LOOSE};
	publish("seed", {{nullptr, first.c_str(), PUBLISHER_ASSET, archive},
		loose});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	ASSERT_TRUE(fs::remove(install / "cg.dll"));
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(install / "cg.dll"), "library");
	verify_archive(archive, {0});

	const auto second = capture("data/second", "new", PUBLISHER_ASSET);
	publish("seed", {{nullptr, second.c_str(), PUBLISHER_ASSET, archive},
		loose});
	ASSERT_TRUE(fs::remove(install / "cg.dll"));
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(install / "cg.dll"), "library");
	verify_archive(archive, {2});

	const auto journal = install / "piggs/assets.hogg.piggle-redo";
	publisher_test::write(journal, "unfinished archive edit");
	ASSERT_TRUE(fs::remove(install / "cg.dll"));
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_INTEGRITY);
	EXPECT_EQ(publisher_test::read(journal), "unfinished archive edit");
}

#ifdef PL_PIGGLE_RETENTION
TEST_F(LauncherInstall, UsesOnlyTheCachedReleaseForTheObservedChannel)
{
	const auto a = capture("game.bin", "channel data");
	publish("one", {{nullptr, a.c_str(), PUBLISHER_LOOSE, nullptr}});
	channel("live", "one");
	const char *indexes[] = {"https://example.invalid/index.json"};
	pl_channel_cache cache = {};
	ASSERT_EQ(pl_select_channel_cache(&options, indexes, 1, "live", &cache,
		&error), PUBLISHER_OK);
	ASSERT_EQ(pl_update(&options, "live", "Live", &result, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_FALSE(result.cached);
	fs::remove(source);
	ASSERT_EQ(pl_update(&options, "live", "Live", &result, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_TRUE(result.cached);
	EXPECT_STREQ(result.release, "one");
	publisher_test::write(install / "game.bin", "damaged data");
	options.repair = true;
	ASSERT_EQ(pl_update(&options, "live", "Live", &result, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_test::read(install / "game.bin"), "channel data");
	options.repair = false;
	auto moved = (releases / "channels/moved.json").u8string();
	options.source = moved.c_str();
	EXPECT_EQ(pl_update(&options, "live", "Live", &result, &error),
		PUBLISHER_CONFLICT) << error.message;

	publish("two", {{nullptr, a.c_str(), PUBLISHER_LOOSE, nullptr}});
	channel("live", "two");
	fs::remove(releases / "snapshots/two.bin");
	EXPECT_EQ(pl_update(&options, "live", "Live", &result, &error),
		PUBLISHER_NOT_FOUND) << error.message;
	pl_play_record play = {};
	ASSERT_EQ(pl_read_play(options.install, &play, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_STREQ(play.release, "one");
	pl_play_record_free(&play);
}

TEST_F(LauncherInstall, HealthyRepairKeepsPreviouslyInstalledChannel)
{
	const char *archive = "assets.hogg";
	const auto a = capture("map.bin", "map one", PUBLISHER_ASSET);
	const auto b = capture("map.bin", "map two", PUBLISHER_ASSET);
	const char *indexes[] = {"https://example.invalid/index.json"};
	pl_channel_cache cache = {};
	publish("one", {{nullptr, a.c_str(), PUBLISHER_ASSET, archive}});
	channel("one", "one");
	ASSERT_EQ(pl_select_channel_cache(&options, indexes, 1, "one", &cache,
		&error), PUBLISHER_OK);
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	publish("two", {{nullptr, b.c_str(), PUBLISHER_ASSET, archive}});
	channel("two", "two");
	ASSERT_EQ(pl_select_channel_cache(&options, indexes, 1, "two", &cache,
		&error), PUBLISHER_OK);
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	options.repair = true;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	verify_archive(archive, {1});
	options.repair = false;
	options.offline = true;
	options.repository_count = 0;
	ASSERT_EQ(pl_select_channel_cache(&options, indexes, 1, "one", &cache,
		&error), PUBLISHER_OK);
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	verify_archive(archive, {0});
}

TEST_F(LauncherInstall, ChecksStrongPayloadDigestBeforePublishingView)
{
	const char *archive = "assets.hogg";
	auto version = capture("map.bin", "map data", PUBLISHER_ASSET);
	publish("one", {{nullptr, version.c_str(), PUBLISHER_ASSET, archive}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	pl_fs *game = nullptr, *cache = nullptr;
	ASSERT_EQ(pl_fs_open(destination.c_str(), 0, &game, &error),
		PUBLISHER_OK);
	ASSERT_EQ(pl_fs_open(sidecar().u8string().c_str(), 0, &cache, &error),
		PUBLISHER_OK);
	uint8_t id[16] = {1};
	bool available = false;
	ASSERT_EQ(pl_archive_view(game, archive, cache, "test.view",
		PL_VIEW_SAVE, nullptr, &available, &error), PUBLISHER_OK);
	ASSERT_TRUE(available);
	ASSERT_EQ(pl_archive_view(game, archive, cache, "test.view",
		PL_VIEW_PREPARE, id, &available, &error), PUBLISHER_OK);
	ASSERT_TRUE(available);
	auto expected = *publisher_version_info(versions[0]);
	std::string wrong(64, '0');
	expected.sha256 = expected.logical_sha256 = wrong.c_str();
	pl_archive_file file = {&expected};
	bool retained = false;
	EXPECT_EQ(pl_archive_verify_prepared(game, archive, id, &file, 1,
		nullptr, nullptr, &retained, &error), PUBLISHER_INTEGRITY);
	EXPECT_TRUE(retained);
	EXPECT_EQ(pl_archive_session_discard(game, archive, id, &error),
		PUBLISHER_OK);
	pl_fs_close(&cache);
	pl_fs_close(&game);
	verify_archive(archive, {0});
}

TEST_F(LauncherInstall, ScopesOfflineChannelsToTheirIndexLocations)
{
	const auto first = temporary.path / "first";
	const auto second = temporary.path / "second";
	fs::create_directories(first);
	fs::create_directories(second);
	const auto original = fs::current_path();
	auto key = [&](const fs::path &cwd, const char *index,
		       const char *release_root = nullptr) {
		char digest[65]{};
		fs::current_path(cwd);
		auto status = pl_retention_key(&index, 1, "live", release_root,
			digest, &error);
		fs::current_path(original);
		EXPECT_EQ(status, PUBLISHER_OK) << error.message;
		return std::string(digest);
	};
	const auto local = key(first, "index.json");
	const auto absolute = (first / "index.json").u8string();
	EXPECT_EQ(local, key(second, absolute.c_str()));
	EXPECT_NE(local, key(second, "index.json"));
	const char *remote = "HTTPS://example.invalid/dist?mirror=1";
	EXPECT_EQ(key(first, remote), key(second, remote));
	EXPECT_NE(key(first, remote, "snapshots"),
		key(second, remote, "snapshots"));
}

TEST_F(LauncherInstall, RestoresThreeVersionsFromOneRetainedGroup)
{
	std::array<std::string, 3> ids, sources, keys;
	options.retain_channels = true;
	for (size_t i = 0; i < ids.size(); ++i) {
		keys[i] = std::string(64, (char)('a' + i));
		std::string bytes = "contents-" + std::to_string(i);
		ids[i] = capture("game.bin", bytes);
		options.retained_key = keys[i].c_str();
		publish(bytes.c_str(), {{nullptr, ids[i].c_str(),
			PUBLISHER_LOOSE, nullptr}});
		sources[i] = source;
		ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
			<< error.message;
	}
	const auto cache = sidecar() / "retained";
	const auto group = cache / ("versions-" + ids[0].substr(0, 1) +
		".pack");
	for (const auto &id : ids)
		EXPECT_FALSE(fs::exists(cache / id));
	ASSERT_TRUE(fs::exists(group));
	options.offline = true;
	options.repositories = nullptr;
	options.repository_count = 0;
	auto select = [&](size_t i) {
		options.retained_key = keys[i].c_str();
		options.source = sources[i].c_str();
		return pl_install(&options, &result, &error);
	};
	for (size_t i : {0, 1}) {
		ASSERT_EQ(select(i), PUBLISHER_OK) << error.message;
		EXPECT_EQ(publisher_test::read(install / "game.bin"),
			"contents-" + std::to_string(i));
	}
	auto bytes = publisher_test::read(group);
	size_t offset = bytes.find(ids[2]);
	ASSERT_NE(offset, std::string::npos);
	offset += ids[2].size() + 4;
	ASSERT_LT(offset, bytes.size());
	bytes[offset] ^= 1;
	publisher_test::write(group, bytes);
	EXPECT_EQ(select(2), PUBLISHER_INTEGRITY) << error.message;
	EXPECT_EQ(publisher_test::read(install / "game.bin"), "contents-1");

	ASSERT_TRUE(fs::remove(group));
	publisher_buffer *legacy = nullptr;
	ASSERT_EQ(px_version_serialize(versions[2], &legacy, &error),
		PUBLISHER_OK) << error.message;
	publisher_test::write(cache / ids[2], std::string((const char *)
		publisher_buffer_data(legacy), publisher_buffer_size(legacy)));
	publisher_buffer_free(&legacy);
	ASSERT_EQ(select(2), PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_test::read(install / "game.bin"), "contents-2");
}

TEST_F(LauncherInstall, ResumesRetainedArchiveSwitchWithoutProviders)
{
	const char *archive = "piggs/assets.hogg";
	const char *startup = "piggs/startup.hogg";
	auto a = capture("data/map", "first map", PUBLISHER_ASSET);
	auto b = capture("data/map", "changed map", PUBLISHER_ASSET);
	auto c = capture("data/start", "startup bytes", PUBLISHER_ASSET);
	auto d = capture("data/common", "common bytes", PUBLISHER_ASSET);
	const std::string key_one(64, 'a'), key_two(64, 'b');
	options.retain_channels = true;
	options.retained_key = key_one.c_str();
	publish("one", {{nullptr, a.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, c.c_str(), PUBLISHER_ASSET, startup},
		{nullptr, d.c_str(), PUBLISHER_ASSET, archive}});
	auto first = source;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	options.retained_key = key_two.c_str();
	publish("two", {{nullptr, b.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, d.c_str(), PUBLISHER_ASSET, archive}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_FALSE(fs::exists(install / startup));
	verify_archive(archive, {1, 3});
	fs::rename(repository, temporary.path / "unavailable");
	options.repository_count = 0;
	options.repositories = nullptr;
	options.source = first.c_str();
	options.retained_key = key_one.c_str();
	options.offline = true;
	fs::remove(first);
	options.progress = [](const publisher_progress *event, void *) -> int {
		return strcmp(event->phase, "archive-view") != 0;
	};
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	expect_pending("one", false);
	verify_archive(archive, {1, 3});
	InstallInterruption verify;
	verify.phase = "verify";
	verify.path = "data/map";
	verify.cancel = false;
	options.progress = interrupt_install;
	options.state = &verify;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_TRUE(verify.triggered);
	verify_archive(archive, {0, 3});
	verify_archive(startup, {2});
}

TEST_F(LauncherInstall, ReusesOnlyUnchangedRetainedPayloads)
{
	const char *archive = "assets.hogg";
	const auto a = capture("map.bin", "first map", PUBLISHER_ASSET);
	const auto b = capture("map.bin", "second map", PUBLISHER_ASSET);
	const publisher_header_recipe full{PUBLISHER_HEADER_FULL, 0, 0};
	const publisher_header_recipe prefix{PUBLISHER_HEADER_PREFIX, 6, 0};
	const auto common_one = capture("shared.bin", "shared",
		PUBLISHER_ASSET, &full);
	const auto common_two = capture("shared.bin", "shared",
		PUBLISHER_ASSET, &prefix);
	ASSERT_NE(common_one, common_two);
	const std::string key_one(64, 'a'), key_two(64, 'b');
	options.retain_channels = true;
	options.retained_key = key_one.c_str();
	publish("one", {{nullptr, a.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, common_one.c_str(), PUBLISHER_ASSET, archive}});
	const auto first = source;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	options.retained_key = key_two.c_str();
	publish("two", {{nullptr, b.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, common_two.c_str(), PUBLISHER_ASSET, archive}});
	const auto second = source;
	InstallInterruption verify;
	verify.phase = "verify";
	verify.path = "shared.bin";
	verify.cancel = false;
	options.progress = interrupt_install;
	options.state = &verify;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;

	EXPECT_TRUE(verify.triggered);
	verify.triggered = false;
	verify.cancel = true;
	options.offline = true;
	options.repository_count = 0;
	options.repositories = nullptr;
	options.source = first.c_str();
	options.retained_key = key_one.c_str();
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_FALSE(verify.triggered);
	verify_archive(archive, {0, 2});

	ArchiveTamper tamper{install / archive, "second map",
		"archive-view", archive};
	options.progress = tamper_at_progress;
	options.state = &tamper;
	options.source = second.c_str();
	options.retained_key = key_two.c_str();
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CONFLICT)
		<< error.message;
	EXPECT_TRUE(tamper.changed);
	verify_archive(archive, {0, 2});
	expect_pending("two", false);
}

TEST_F(LauncherInstall, RejectsAnotherReleasesViewOfTheSameArchive)
{
	const char *archive = "assets.hogg";
	const auto cache = sidecar() / "hogg-cache";
	const std::string key_one(64, 'a'), key_two(64, 'b');
	const auto a = capture("map.bin", "first map", PUBLISHER_ASSET);
	const auto b = capture("map.bin", "second map", PUBLISHER_ASSET);
	options.retain_channels = true;
	options.retained_key = key_one.c_str();
	publish("one", {{nullptr, a.c_str(), PUBLISHER_ASSET, archive}});
	const auto first = source;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	options.retained_key = key_two.c_str();
	publish("two", {{nullptr, b.c_str(), PUBLISHER_ASSET, archive}});
	const auto second = source;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	fs::path first_view, second_view;
	for (const auto &entry : fs::directory_iterator(cache))
		if (entry.path().extension() == ".view")
			first_view = entry.path();
	ASSERT_FALSE(first_view.empty());
	options.offline = true;
	options.repositories = nullptr;
	options.repository_count = 0;
	options.source = first.c_str();
	options.retained_key = key_one.c_str();
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	for (const auto &entry : fs::directory_iterator(cache))
		if (entry.path().extension() == ".view" &&
		    entry.path() != first_view)
			second_view = entry.path();
	ASSERT_FALSE(second_view.empty());
	for (const auto *suffix : {"", ".sha256"})
		fs::copy_file(fs::u8path(first_view.u8string() + suffix),
			fs::u8path(second_view.u8string() + suffix),
			fs::copy_options::overwrite_existing);
	options.source = second.c_str();
	options.retained_key = key_two.c_str();
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_NOT_FOUND)
		<< error.message;
	verify_archive(archive, {0});
	expect_pending("two", false);
}

TEST_F(LauncherInstall, RevokesInactiveViewsOnExternalEditAndOrdinaryRepair)
{
	const char *archive = "assets.hogg";
	const auto a = capture("map.bin", "Old-map-37", PUBLISHER_ASSET);
	const auto b = capture("map.bin", "New-map-92", PUBLISHER_ASSET);
	const std::string key_one(64, 'a'), key_two(64, 'b');
	options.retain_channels = true;
	options.retained_key = key_one.c_str();
	publish("one", {{nullptr, a.c_str(), PUBLISHER_ASSET, archive}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	auto first = source;
	options.retained_key = key_two.c_str();
	publish("two", {{nullptr, b.c_str(), PUBLISHER_ASSET, archive}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;

	auto bytes = publisher_test::read(install / archive);
	auto offset = bytes.find("Old-map-37");
	ASSERT_NE(offset, std::string::npos);
	bytes[offset] ^= 0x20;
	publisher_test::write(install / archive, bytes);
	auto changed = fs::last_write_time(install / archive);
	fs::last_write_time(install / archive,
		changed + std::chrono::seconds(1));
	options.retain_channels = false;
	options.repair = true;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_FALSE(fs::exists(install / "assets.hogg.piggle-views"));

	options.repair = false;
	options.offline = options.retain_channels = true;
	options.retained_key = key_one.c_str();
	options.source = first.c_str();
	options.repositories = nullptr;
	options.repository_count = 0;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_NOT_FOUND)
		<< error.message;
	verify_archive(archive, {1});
	expect_pending("one", false);
}

TEST_F(LauncherInstall, RestoresCurrentViewAfterPartialNonceWrite)
{
	const char *archive = "assets.hogg";
	const auto a = capture("map.bin", "first map", PUBLISHER_ASSET);
	const auto b = capture("map.bin", "second map", PUBLISHER_ASSET);
	const std::string key_one(64, 'a'), key_two(64, 'b');
	options.retain_channels = true;
	options.retained_key = key_one.c_str();
	publish("one", {{nullptr, a.c_str(), PUBLISHER_ASSET, archive}});
	const auto first = source;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	options.retained_key = key_two.c_str();
	publish("two", {{nullptr, b.c_str(), PUBLISHER_ASSET, archive}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;

	/* A partial nonce leaves the previously accepted epoch intact. */
	auto marker = install / "assets.hogg.piggle-views";
	fs::resize_file(marker, 103);
	options.offline = true;
	options.repositories = nullptr;
	options.repository_count = 0;
	options.source = first.c_str();
	options.retained_key = key_one.c_str();
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	verify_archive(archive, {0});
}

class StaleHoggView : public LauncherInstall {
protected:
	const char *archive = "piggs/assets.hogg";
	const fs::path path = install / archive;
	const fs::path marker = install / "piggs/assets.hogg.piggle-views";
	const fs::path cache = sidecar() / "hogg-cache";
	const std::string key = std::string(64, 'b');
	fs::path binding, quarantine;
	std::string epoch, stamp, restored;

	void SetUp() override
	{
		LauncherInstall::SetUp();
		options.retain_channels = true;
		const std::string first(64, 'a');
		options.retained_key = first.c_str();
		const auto a = capture("map.bin", "old map", PUBLISHER_ASSET);
		const auto b = capture("map.bin", "new map", PUBLISHER_ASSET);
		publish("one", {{nullptr, a.c_str(), PUBLISHER_ASSET,
			archive}});
		ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
			<< error.message;
		const auto backup = temporary.path / "backup.hogg";
		ASSERT_TRUE(fs::copy_file(path, backup));
		options.retained_key = key.c_str();
		publish("two", {{nullptr, b.c_str(), PUBLISHER_ASSET,
			archive}});
		ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
			<< error.message;
		epoch = publisher_test::read(marker);
		ASSERT_FALSE(epoch.empty());
		for (const auto &item : fs::directory_iterator(cache))
			if (item.path().extension() == ".sha256")
				binding = item.path();
		ASSERT_FALSE(binding.empty());
		stamp = publisher_test::read(binding);
		ASSERT_EQ(stamp.size(), 32u);
		char digest[65];
		ASSERT_EQ(px_hash(epoch.data(), epoch.size(), digest, &error),
			PUBLISHER_OK) << error.message;
		quarantine = cache / (std::string(digest) + ".piggle-views");
		const auto identity = archive_identity(path);
		/* Keep the original file ID allocated across later rebuilds. */
		fs::rename(path, temporary.path / "original.hogg");
		fs::rename(backup, path);
		ASSERT_NE(archive_identity(path), identity);
		restored = publisher_test::read(path);
	}

	publisher_status update(const char *level, const char *reason)
	{
		struct Record {
			const char *level, *reason, *path;
			unsigned count;
		} record{level, reason, archive, 0};
		auto previous = publisher_set_thread_logger({
			[](const publisher_diagnostic *event, void *opaque) {
				if (strcmp(event->operation,
				    "recover_hogg_view"))
					return;
				auto *r = static_cast<Record *>(opaque);
				EXPECT_STREQ(event->level, r->level);
				EXPECT_STREQ(event->reason, r->reason);
				EXPECT_STREQ(event->location, r->path);
				++r->count;
			}, &record});
		auto status = pl_install(&options, &result, &error);
		publisher_set_thread_logger(previous);
		EXPECT_EQ(record.count, 1u);
		return status;
	}

	void expect_untouched()
	{
		EXPECT_TRUE(publisher_test::read(path) == restored)
			<< "Restored archive changed";
		EXPECT_EQ(publisher_test::read(marker), epoch);
		EXPECT_EQ(publisher_test::read(binding), stamp);
		EXPECT_FALSE(fs::exists(quarantine));
	}
};

TEST_F(StaleHoggView, QuarantinesOnlyTheStaleMarker)
{
	const auto unrelated = cache / "unrelated.view.sha256";
	publisher_test::write(unrelated, "unrelated binding");
	ASSERT_EQ(update("warning", "stale_view_quarantined"), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(quarantine), epoch);
	EXPECT_FALSE(fs::exists(binding));
	EXPECT_EQ(publisher_test::read(unrelated), "unrelated binding");
	EXPECT_FALSE(fs::exists(sidecar() / "transaction"));
	verify_archive(archive, {1});
}

TEST_F(StaleHoggView, RepairRebuildsMissingArchiveWithSurvivingMarker)
{
	ASSERT_TRUE(fs::remove(path));
	options.repair = true;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	verify_archive(archive, {1});
	EXPECT_FALSE(fs::exists(sidecar() / "transaction"));
	EXPECT_EQ(publisher_test::read(marker), epoch);
	EXPECT_EQ(publisher_test::read(binding), stamp);
	EXPECT_FALSE(fs::exists(quarantine));
}

TEST_F(StaleHoggView, ResumesAfterActivatingARebuiltArchive)
{
	ASSERT_TRUE(fs::remove(path));
	const auto tail = capture("z.exe", "next file");
	const auto *asset = publisher_version_info(versions[1]);
	publish("three", {{nullptr, asset->version, PUBLISHER_ASSET, archive},
		{nullptr, tail.c_str(), PUBLISHER_LOOSE, nullptr}});
	InstallInterruption stop;
	stop.path = "z.exe";
	options.progress = interrupt_install;
	options.state = &stop;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	ASSERT_TRUE(stop.triggered);
	expect_pending("three", true);
	verify_archive(archive, {1});
	options.progress = nullptr;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	verify_archive(archive, {1});
	EXPECT_EQ(publisher_test::read(install / "z.exe"), "next file");
	EXPECT_FALSE(fs::exists(sidecar() / "transaction"));
	EXPECT_EQ(publisher_test::read(marker), epoch);
}

TEST_F(StaleHoggView, ResumesAfterCancellationOnEitherSideOfQuarantine)
{
	uint64_t stop = 0;
	options.state = &stop;
	options.progress = [](const publisher_progress *p, void *data) -> int {
		return strcmp(p->phase, "recover-view") ||
			p->completed != *static_cast<uint64_t *>(data);
	};
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	expect_untouched();
	/* Resume a crash between retiring a binding and moving the marker. */
	const auto release = binding.filename().string().substr(0, 64);
	const auto retired = cache / (release + "-" +
		quarantine.stem().string() + ".retired");
	fs::rename(binding, retired);
	stop = 1;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	EXPECT_EQ(publisher_test::read(path), restored);
	EXPECT_EQ(publisher_test::read(quarantine), epoch);
	EXPECT_EQ(publisher_test::read(retired), stamp);
	EXPECT_FALSE(fs::exists(marker));
	EXPECT_FALSE(fs::exists(binding));
	options.progress = nullptr;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	verify_archive(archive, {1});
	EXPECT_FALSE(fs::exists(sidecar() / "transaction"));
}

TEST_F(StaleHoggView, PreservesArchiveJournal)
{
	const auto redo = install / "piggs/assets.hogg.piggle-redo";
	publisher_test::write(redo, "unfinished archive edit");
	EXPECT_NE(pl_install(&options, &result, &error), PUBLISHER_OK);
	EXPECT_EQ(publisher_test::read(redo), "unfinished archive edit");
	expect_untouched();
}

TEST_F(StaleHoggView, PreservesPendingInstallation)
{
	pl_fs *game = nullptr, *saved = nullptr;
	char identity[128]{};
	ASSERT_EQ(pl_fs_open(destination.c_str(), 0, &game, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_EQ(pl_fs_identity(game, identity, &error), PUBLISHER_OK);
	pl_fs_close(&game);
	auto state = inventory();
	ASSERT_EQ(pl_fs_open(sidecar().u8string().c_str(), 0, &saved,
		&error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(pl_fs_lock(saved, &error), PUBLISHER_OK);
	pl_transaction *pending = nullptr;
	ASSERT_EQ(pl_transaction_begin(saved, identity, state.release, &pending,
		&error), PUBLISHER_OK) << error.message;
	pl_transaction_close(&pending);
	pl_fs_close(&saved);
	pl_inventory_free(&state);

	EXPECT_NE(pl_install(&options, &result, &error), PUBLISHER_OK);
	expect_pending("two", false);
	expect_untouched();
}

TEST_F(StaleHoggView, PreservesForeignMarker)
{
	epoch = std::string(epoch.size(), 'x');
	publisher_test::write(marker, epoch);
	EXPECT_NE(update("error", "view_recovery_failed"), PUBLISHER_OK);
	EXPECT_NE(strstr(error.message, archive), nullptr) << error.message;
	expect_untouched();
}

TEST_F(StaleHoggView, RequiresAnIntactViewBinding)
{
	stamp[0] ^= 1;
	publisher_test::write(binding, stamp);
	EXPECT_EQ(update("error", "view_recovery_failed"), PUBLISHER_CONFLICT)
		<< error.message;
	expect_untouched();
}

TEST_F(StaleHoggView, PreservesLinkedMarker)
{
	const auto alias = temporary.path / "marker";
	std::error_code failed;
	fs::create_hard_link(marker, alias, failed);
	if (failed == std::errc::operation_not_supported)
		GTEST_SKIP() << failed.message();
	ASSERT_FALSE(failed) << failed.message();
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CONFLICT)
		<< error.message;
	EXPECT_EQ(publisher_test::read(alias), epoch);
	expect_untouched();
}

TEST_F(StaleHoggView, DoesNotOverwriteAnOccupiedQuarantine)
{
	publisher_test::write(quarantine, "other bytes");
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CONFLICT)
		<< error.message;
	EXPECT_EQ(publisher_test::read(quarantine), "other bytes");
	EXPECT_EQ(publisher_test::read(path), restored);
	EXPECT_EQ(publisher_test::read(marker), epoch);
	EXPECT_EQ(publisher_test::read(binding), stamp);
}

TEST_F(StaleHoggView, DoesNotRecoverOverADamagedArchive)
{
	ASSERT_TRUE(corrupt_archive_payload(path, "old map"));
	restored = publisher_test::read(path);
	EXPECT_EQ(update("error", "view_recovery_failed"), PUBLISHER_INTEGRITY)
		<< error.message;
	EXPECT_NE(strstr(error.message, archive), nullptr) << error.message;
	expect_untouched();
}

TEST_F(LauncherInstall, OrdinaryRepairPreservesUnrelatedViewMarkerNames)
{
	const char *a = "first.hogg";
	const char *b = "second.hogg";
	const char *c = "third.hogg";
	const char *owned = "second.hogg.piggle-views";
	const char *unowned = "third.hogg.piggle-views";
	const auto one = capture("map.bin", "one", PUBLISHER_ASSET);
	const auto two = capture("map.bin", "two", PUBLISHER_ASSET);
	const auto sky = capture("sky.bin", "sky", PUBLISHER_ASSET);
	const auto sea = capture("sea.bin", "sea", PUBLISHER_ASSET);
	const auto loose = capture(owned, "release-owned bytes");
	const std::string key(64, 'a');
	options.retain_channels = true;
	options.retained_key = key.c_str();
	publish("one", {{nullptr, one.c_str(), PUBLISHER_ASSET, a}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	publish("two", {{nullptr, two.c_str(), PUBLISHER_ASSET, a}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	ASSERT_TRUE(fs::exists(install / "first.hogg.piggle-views"));

	options.retain_channels = false;
	publish("three", {{nullptr, two.c_str(), PUBLISHER_ASSET, a},
		{nullptr, sky.c_str(), PUBLISHER_ASSET, b},
		{nullptr, sea.c_str(), PUBLISHER_ASSET, c},
		{nullptr, loose.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	publisher_test::write(install / unowned, "user bytes");
	for (const auto *archive : {b, c}) {
		const auto path = install / archive;
		fs::last_write_time(path, fs::last_write_time(path) +
			std::chrono::seconds(1));
	}
	options.repair = true;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(install / owned), "release-owned bytes");
	EXPECT_EQ(publisher_test::read(install / unowned), "user bytes");
}

#endif

TEST_F(LauncherInstall, MovesOnlyExactArchiveRelocations)
{
	const auto a = capture("a.bin", "first payload", PUBLISHER_ASSET);
	const auto b = capture("b.bin", "second payload", PUBLISHER_ASSET);
	publish("first", {{nullptr, a.c_str(), PUBLISHER_ASSET, "old.hogg"},
		{nullptr, b.c_str(), PUBLISHER_ASSET, "old.hogg"}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	const auto bytes = publisher_test::read(install / "old.hogg");
	const auto original = archive_identity(install / "old.hogg");
	publish("moved", {{nullptr, a.c_str(), PUBLISHER_ASSET, "new.hogg"},
		{nullptr, b.c_str(), PUBLISHER_ASSET, "new.hogg"}});
	InstallInterruption relocation;
	relocation.phase = "relocate";
	relocation.path = "new.hogg";
	relocation.cancel = false;
	options.progress = interrupt_install;
	options.state = &relocation;
	options.repository_count = 0;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_TRUE(relocation.triggered);
	EXPECT_FALSE(fs::exists(install / "old.hogg"));
	EXPECT_EQ(publisher_test::read(install / "new.hogg"), bytes);
	EXPECT_EQ(archive_identity(install / "new.hogg"), original);
	verify_archive("new.hogg", {0, 1});

	const auto c = capture("b.bin", "revised payload", PUBLISHER_ASSET);
	publish("changed", {{nullptr, a.c_str(), PUBLISHER_ASSET, "old.hogg"},
		{nullptr, c.c_str(), PUBLISHER_ASSET, "old.hogg"}});
	relocation.path = "old.hogg";
	relocation.triggered = false;
	options.repository_count = 1;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_FALSE(relocation.triggered);
	verify_archive("old.hogg", {0, 2});
}

TEST_F(LauncherInstall, RetriesInterruptedArchiveRelocationOffline)
{
	const auto a = capture("a.bin", std::string(1024 * 1024, 'r'));
	publish("first", {{nullptr, a.c_str(), PUBLISHER_ASSET, "old.hogg"}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	publish("moved", {{nullptr, a.c_str(), PUBLISHER_ASSET, "new.hogg"}});
	InstallInterruption relocation;
	relocation.phase = "relocate";
	relocation.path = "new.hogg";
	options.progress = interrupt_install;
	options.state = &relocation;
	options.repository_count = 0;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED);
	EXPECT_TRUE(relocation.triggered);
	EXPECT_FALSE(fs::exists(install / "new.hogg"));
	EXPECT_GT(fs::file_size(install / "old.hogg"), PX_CHUNK_SIZE);
	verify_archive("old.hogg", {0});
	const auto original = archive_identity(install / "old.hogg");

	/* After commit the same archive is held under its private name. */
	relocation.phase = "remove";
	relocation.path = "old.hogg";
	relocation.triggered = false;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED);
	ASSERT_TRUE(relocation.triggered);
	EXPECT_FALSE(fs::exists(install / "old.hogg"));
	EXPECT_FALSE(fs::exists(install / "new.hogg"));
	ActivationVerification verification;
	options.progress = observe_activation;
	options.state = &verification;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_TRUE(verification.reread);
	verify_archive("new.hogg", {0});
	EXPECT_EQ(archive_identity(install / "new.hogg"), original);
}

TEST_F(LauncherInstall, RejectsSourceChangesDuringArchiveRelocation)
{
	const auto a = capture("a.bin", "retained payload", PUBLISHER_ASSET);
	publish("first", {{nullptr, a.c_str(), PUBLISHER_ASSET, "old.hogg"}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	publish("moved", {{nullptr, a.c_str(), PUBLISHER_ASSET, "new.hogg"}});
	InstallInterruption change;
	change.phase = "relocate";
	change.path = "new.hogg";
	change.cancel = false;
	change.changed_path = install / "old.hogg";
	change.changed_bytes = "source changed while staging";
	options.progress = interrupt_install;
	options.state = &change;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CONFLICT);
	ASSERT_TRUE(change.triggered);
	EXPECT_FALSE(fs::exists(install / "new.hogg"));
	expect_pending("moved", false);

	InstallInterruption stop{"remove", "old.hogg"};
	options.state = &stop;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	ASSERT_TRUE(stop.triggered);
	expect_pending("moved", true);
	EXPECT_EQ(publisher_test::read(install / "old.hogg"),
		change.changed_bytes);
	options.progress = nullptr;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_FALSE(fs::exists(install / "old.hogg"));
	verify_archive("new.hogg", {0});
}

class LauncherRelocation : public LauncherInstall {
protected:
	fs::path held;

	void SetUp() override
	{
		LauncherInstall::SetUp();
		const auto asset = capture("a.bin", "asset", PUBLISHER_ASSET);
		publish("first", {{nullptr, asset.c_str(), PUBLISHER_ASSET,
			"old.hogg"}});
		ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
			<< error.message;
		publish("moved", {{nullptr, asset.c_str(), PUBLISHER_ASSET,
			"new.hogg"}});
		held = sidecar() / "stage/0.hogg";
	}

	void stop_before_activation()
	{
		InstallInterruption stop{"install", "new.hogg"};
		options.progress = interrupt_install;
		options.state = &stop;
		ASSERT_EQ(pl_install(&options, &result, &error),
			PUBLISHER_CANCELLED) << error.message;
		ASSERT_TRUE(stop.triggered);
		expect_pending("moved", true);
		ASSERT_TRUE(fs::is_regular_file(held));
		EXPECT_FALSE(fs::exists(install / "old.hogg"));
		EXPECT_FALSE(fs::exists(install / "new.hogg"));
	}

	void retry_online()
	{
		options.progress = nullptr;
		options.state = nullptr;
		ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
			<< error.message;
		EXPECT_STREQ(result.release, "moved");
		EXPECT_FALSE(fs::exists(install / "old.hogg"));
		EXPECT_FALSE(fs::exists(sidecar() / "transaction"));
		verify_archive("new.hogg", {0});
	}
};

TEST_F(LauncherRelocation, ReusesPayloadsOnlyAcrossWriteGuardedRenames)
{
	ActivationVerification verification;
	options.progress = observe_activation;
	options.state = &verification;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	ASSERT_TRUE(verification.activated);
#ifdef _WIN32
	EXPECT_FALSE(verification.reread);
#else
	EXPECT_TRUE(verification.reread);
#endif
	verify_archive("new.hogg", {0});
}

TEST_F(LauncherRelocation, ProtectsVerifiedPayloadBetweenRenames)
{
	struct Change {
		fs::path held;
		bool changed;
	} change{held, false};
	options.progress = [](const publisher_progress *event, void *opaque) {
		auto *change = static_cast<Change *>(opaque);
		if (strcmp(event->phase, "install") ||
		    strcmp(event->path, "new.hogg"))
			return 1;
#ifdef _WIN32
		/* Preserve all 100 ns ticks across the content change. */
		WIN32_FILE_ATTRIBUTE_DATA attr = {};
		if (!GetFileAttributesExW(change->held.c_str(),
				GetFileExInfoStandard, &attr))
			return 0;
#else
		const auto stamp = fs::last_write_time(change->held);
#endif
		change->changed = corrupt_archive_payload(change->held,
			"asset");
#ifdef _WIN32
		if (!change->changed)
			return 1;
		HANDLE file = CreateFileW(change->held.c_str(),
			FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ |
			FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
			OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
		if (file == INVALID_HANDLE_VALUE)
			return 0;
		bool restored = SetFileTime(file, NULL, NULL,
			&attr.ftLastWriteTime);
		CloseHandle(file);
		if (!restored)
			return 0;
#else
		fs::last_write_time(change->held, stamp);
#endif
		return 1;
	};
	options.state = &change;
	const auto status = pl_install(&options, &result, &error);
#ifdef _WIN32
	ASSERT_EQ(status, PUBLISHER_OK) << error.message;
	EXPECT_FALSE(change.changed);
	verify_archive("new.hogg", {0});
#else
	EXPECT_EQ(status, PUBLISHER_INTEGRITY) << error.message;
	ASSERT_TRUE(change.changed);
	expect_pending("moved", true);
	retry_online();
#endif
}

#ifdef _WIN32
TEST_F(LauncherRelocation, BlocksWritersThroughBothRenames)
{
	struct Writer {
		fs::path held;
		HANDLE handle;
		ActivationVerification verification;
	} writer{held, INVALID_HANDLE_VALUE, {}};
	options.progress = [](const publisher_progress *event, void *opaque) {
		auto *writer = static_cast<Writer *>(opaque);
		if (!strcmp(event->phase, "install") &&
		    !strcmp(event->path, "new.hogg"))
			writer->handle = CreateFileW(writer->held.c_str(),
				GENERIC_WRITE, FILE_SHARE_READ |
				FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
				OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
		return observe_activation(event, &writer->verification);
	};
	options.state = &writer;
	auto status = pl_install(&options, &result, &error);
	if (writer.handle != INVALID_HANDLE_VALUE)
		CloseHandle(writer.handle);
	ASSERT_EQ(status, PUBLISHER_OK) << error.message;
	EXPECT_TRUE(writer.verification.activated);
	EXPECT_EQ(writer.handle, INVALID_HANDLE_VALUE);
	EXPECT_FALSE(writer.verification.reread);
	verify_archive("new.hogg", {0});
}
#endif

TEST_F(LauncherRelocation, RebuildsMissingStageAfterCommit)
{
	ASSERT_NO_FATAL_FAILURE(stop_before_activation());
	ASSERT_TRUE(fs::remove(held));
	retry_online();
}

TEST_F(LauncherRelocation, RebuildsDamagedStageAfterCommit)
{
	ASSERT_NO_FATAL_FAILURE(stop_before_activation());
	ASSERT_TRUE(corrupt_archive_payload(held, "asset"));
	retry_online();
}

TEST_F(LauncherRelocation, RejectsReplacementStageBeforeActivation)
{
	const auto original = temporary.path / "original.hogg";
	struct Swap {
		fs::path held, original;
		bool changed;
	} swap{held, original, false};
	options.progress = [](const publisher_progress *event, void *opaque) {
		auto *swap = static_cast<Swap *>(opaque);
		if (strcmp(event->phase, "install") ||
		    strcmp(event->path, "new.hogg"))
			return 1;
		fs::rename(swap->held, swap->original);
		fs::copy_file(swap->original, swap->held);
		fs::last_write_time(swap->held,
			fs::last_write_time(swap->original));
		swap->changed = true;
		return 1;
	};
	options.state = &swap;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CONFLICT)
		<< error.message;
	ASSERT_TRUE(swap.changed);
	EXPECT_FALSE(fs::exists(install / "new.hogg"));
	expect_pending("moved", true);
	retry_online();
}

TEST_F(LauncherInstall, RestagesOversizedArchiveWithOneWorker)
{
	const char *archive = "assets.hogg";
	const auto packed = temporary.path / "packed";
	const auto packed_root = packed.u8string();
	{
		const publisher_header_recipe prefix{PUBLISHER_HEADER_PREFIX,
			3, 0};
		std::vector<std::string> payloads;
		payloads.emplace_back(64 * 1024 * 1024 + 1, 'x');
		payloads.emplace_back("hdr");
		payloads.emplace_back("ordinary member");
		ASSERT_FALSE(capture("large.bin", payloads[0],
			PUBLISHER_LOOSE, &prefix).empty());
		ASSERT_FALSE(capture("header.bin", payloads[1]).empty());
		const auto small_version = capture("small.bin", payloads[2]);
		const auto *header = publisher_version_info(versions[1]);
		ASSERT_NO_FATAL_FAILURE(opaque_header(0, header->sha256));
		const auto *large = publisher_version_info(versions[0]);
		ASSERT_EQ(large->stored_size, payloads[0].size());
		publish("large", {{nullptr, large->version, PUBLISHER_ASSET,
			archive}, {nullptr, small_version.c_str(),
			PUBLISHER_ASSET, archive}});
		ASSERT_NO_FATAL_FAILURE(pack(packed, payloads, {1, 0, 0}));
	}
	roots[0] = packed_root.c_str();
	options.jobs = 2;
	InstallInterruption stop{"install", archive};
	options.state = &stop;
	options.progress = interrupt_install;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	ASSERT_TRUE(stop.triggered);
	ASSERT_TRUE(fs::remove(sidecar() / "stage/0.hogg"));

	/* Losing the committed stage selects the replacement writer even
	 * when the first install could stream into a Piggle session. */
	options.jobs = 1;
	options.progress = nullptr;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	verify_archive(archive, {0, 2});
}

TEST_F(LauncherInstall, InstallsBulkAdditionsReusingSeedBytes)
{
	const char *archive = "piggs/assets.hogg";
	const auto path = install / archive;
	const auto seed = capture("data/seed.bin", "original bytes",
		PUBLISHER_ASSET);
	const publisher_release_entry first{nullptr, seed.c_str(),
		PUBLISHER_ASSET, archive};
	publish("seed", {first});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	const auto identity = archive_identity(path);
	ASSERT_FALSE(identity.empty());

	constexpr size_t additions = 1024;
	std::vector<std::string> ids;
	ids.reserve(additions);
	std::vector<publisher_release_entry> entries{first};
	uint64_t stored = 0;
	for (size_t i = 0; i < additions; ++i) {
		const auto suffix = std::to_string(i);
		const auto name = "data/added" + suffix + ".bin";
		ids.push_back(capture(name.c_str(),
			std::string(1024, 'x') + suffix, PUBLISHER_ASSET));
		ASSERT_FALSE(ids.back().empty());
		stored += publisher_version_info(versions.back())->stored_size;
		entries.push_back({nullptr, ids.back().c_str(), PUBLISHER_ASSET,
			archive});
	}
	ASSERT_GT(stored, fs::file_size(path));
	publish("extended", entries);

	// Only the installed archive has the seed payload during the update.
	const auto *info = publisher_version_info(versions.front());
	const auto seed_object = repository / "objects" / info->sha256;
	ASSERT_TRUE(fs::remove(seed_object));

	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
#ifdef PL_PIGGLE_SESSION
	EXPECT_EQ(archive_identity(path), identity);
#else
	EXPECT_NE(archive_identity(path), identity);
#endif
	EXPECT_EQ(result.files, entries.size());
}

TEST_F(LauncherInstall, RetriesAfterAnInterruptedInPlaceAddition)
{
	const char *archive = "piggs/assets.hogg";
	const auto path = install / archive;
	const auto seed = capture("seed.bin", "original bytes",
		PUBLISHER_ASSET);
	const publisher_release_entry first{nullptr, seed.c_str(),
		PUBLISHER_ASSET, archive};
	publish("seed", {first});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	const auto identity = archive_identity(path);
	ASSERT_FALSE(identity.empty());
	const auto a = capture("a.bin", "first addition", PUBLISHER_ASSET);
	const auto b = capture("b.bin", "second addition", PUBLISHER_ASSET);
	publish("extended", {first,
		{nullptr, a.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, b.c_str(), PUBLISHER_ASSET, archive}});

#ifdef PL_PIGGLE_SESSION
	InstallInterruption stop;
	stop.path = archive;
	options.progress = interrupt_install;
	options.state = &stop;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	ASSERT_TRUE(stop.triggered);
	EXPECT_EQ(archive_identity(path), identity);
	expect_pending("extended", true);
	verify_archive(archive, {0});
	options.repository_count = 0;
#else
	std::string committed;
	options.state = &committed;
	options.progress = [](const publisher_progress *event, void *state) {
		if (!event->phase || strcmp(event->phase, "add") ||
			!event->path)
			return 1;
		if (event->completed)
			return 0;
		*static_cast<std::string *>(state) = event->path;
		return 1;
	};
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	ASSERT_TRUE(committed == "a.bin" || committed == "b.bin");
	EXPECT_EQ(archive_identity(path), identity);
	expect_pending("extended", true);
	auto saved = inventory();
	EXPECT_EQ(saved.incomplete, 0);
	pl_inventory_free(&saved);

	const auto *info = publisher_version_info(
		versions[committed == "a.bin" ? 1 : 2]);
	pl_fs *installed = nullptr;
	ASSERT_EQ(pl_fs_open(destination.c_str(), 0, &installed, &error),
		PUBLISHER_OK) << error.message;
	const pl_archive_file retained[] = {
		{publisher_version_info(versions[0])}, {info},
	};
	EXPECT_EQ(pl_archive_verify(installed, archive, retained, 2,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	pl_fs_close(&installed);
	ASSERT_TRUE(fs::remove(repository / "objects" / info->sha256));
#endif

	options.progress = nullptr;
	options.state = nullptr;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(archive_identity(path), identity);
	EXPECT_STREQ(result.release, "extended");
	auto completed = inventory();
	EXPECT_EQ(completed.incomplete, 0);
	pl_inventory_free(&completed);
	verify_archive(archive, {0, 1, 2});
}

TEST_F(LauncherInstall, StagesOnlyNewAndReplacedEntriesForMixedArchiveEdits)
{
	const char *archive = "piggs/assets.hogg";
	const auto path = install / archive;
	const auto kept = capture("data/keep.bin", "keep bytes",
		PUBLISHER_ASSET);
	const auto old = capture("data/edit.bin", "original bytes",
		PUBLISHER_ASSET);
	const auto removed = capture("data/retired.bin", "obsolete bytes",
		PUBLISHER_ASSET);
	const publisher_release_entry retained{nullptr, kept.c_str(),
		PUBLISHER_ASSET, archive};
	publish("first", {retained,
		{nullptr, old.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, removed.c_str(), PUBLISHER_ASSET, archive}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	const auto identity = archive_identity(path);
	ASSERT_FALSE(identity.empty());

	const publisher_header_recipe prefix{PUBLISHER_HEADER_PREFIX, 4096, 0};
	const auto replacement = capture("data/edit.bin",
		std::string(20000, 'r'), PUBLISHER_ASSET, &prefix);
	const auto added = capture("data/add.bin", "new bytes",
		PUBLISHER_ASSET);
	ASSERT_EQ(publisher_version_info(versions[3])->encoding,
		PUBLISHER_ZLIB);
	ASSERT_EQ(publisher_version_info(versions[3])->header_size, 4096u);
	ASSERT_EQ(publisher_version_info(versions[4])->encoding, PUBLISHER_RAW);
	publish("second", {retained,
		{nullptr, replacement.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, added.c_str(), PUBLISHER_ASSET, archive}});

	std::set<std::string> packed;
	options.state = &packed;
	options.progress = [](const publisher_progress *event, void *state) {
		if (event->phase && event->path &&
			!strcmp(event->phase, "pack"))
			static_cast<std::set<std::string> *>(state)->insert(
				event->path);
		return 1;
	};
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(archive_identity(path), identity);
	const std::set<std::string> expected{"data/add.bin", "data/edit.bin"};
	EXPECT_EQ(packed, expected);
	verify_archive(archive, {0, 3, 4});
}

TEST_F(LauncherInstall, TransitionsArchiveEntriesBetweenFileAndDirectory)
{
	const char *archive = "piggs/assets.hogg";
	const auto path = install / archive;
	const auto parent = capture("data/entry", "parent bytes",
		PUBLISHER_ASSET);
	const auto child = capture("data/entry/child", "child bytes",
		PUBLISHER_ASSET);
	publish("parent", {{nullptr, parent.c_str(), PUBLISHER_ASSET,
		archive}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	const auto identity = archive_identity(path);
	ASSERT_FALSE(identity.empty());

	publish("child", {{nullptr, child.c_str(), PUBLISHER_ASSET, archive}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(archive_identity(path), identity);
	verify_archive(archive, {1});

	source = (releases / "snapshots/parent.bin").u8string();
	options.source = source.c_str();
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(archive_identity(path), identity);
	verify_archive(archive, {0});
}

TEST_F(LauncherInstall, EmptiesDeclaredHoggAndRemovesUndeclaredHogg)
{
	const char *archive = "piggs/assets.hogg";
	const auto path = install / archive;
	const auto member = capture("data/asset.bin", "original bytes",
		PUBLISHER_ASSET);
	publish("first", {{nullptr, member.c_str(), PUBLISHER_ASSET, archive}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	const auto identity = archive_identity(path);
	ASSERT_FALSE(identity.empty());

	options.repository_count = 0;
	publish("empty", {}, {archive});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(archive_identity(path), identity);
	verify_archive(archive, {});

	publish("dropped", {});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_FALSE(fs::exists(path));
}

TEST_F(LauncherInstall, DiscardsAndResumesInterruptedInPlaceArchiveEdits)
{
	const char *archive = "piggs/assets.hogg";
	const auto path = install / archive;
	const auto old = capture("data/edit.bin", "original bytes",
		PUBLISHER_ASSET);
	const auto removed = capture("data/retired.bin", "obsolete bytes",
		PUBLISHER_ASSET);
	publish("first", {{nullptr, old.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, removed.c_str(), PUBLISHER_ASSET, archive}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	const auto identity = archive_identity(path);
	ASSERT_FALSE(identity.empty());
	const auto ready_state = publisher_test::read(sidecar() / "state.json");
	const auto original = publisher_test::read(path);

	const auto replacement = capture("data/edit.bin", "new bytes",
		PUBLISHER_ASSET);
	publish("second", {{nullptr, replacement.c_str(), PUBLISHER_ASSET,
		archive}});
	InstallInterruption stop;
	stop.phase = "pack";
	stop.path = "data/edit.bin";
	options.progress = interrupt_install;
	options.state = &stop;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	EXPECT_TRUE(stop.triggered);
	expect_pending("second", false);
	EXPECT_EQ(publisher_test::read(accepted_state_path()), ready_state);
	EXPECT_EQ(publisher_test::read(path), original);
	ASSERT_EQ(pl_discard_pending(&options, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_FALSE(fs::exists(sidecar() / "transaction"));
	const auto stage = sidecar() / "stage";
	EXPECT_TRUE(!fs::exists(stage) || fs::is_empty(stage));
	EXPECT_EQ(publisher_test::read(sidecar() / "state.json"), ready_state);
	EXPECT_EQ(publisher_test::read(path), original);

#ifdef PL_PIGGLE_SESSION
	stop.phase = "install";
	stop.path = archive;
#else
	stop.phase = "replace";
#endif
	stop.triggered = false;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	EXPECT_TRUE(stop.triggered);
	EXPECT_EQ(archive_identity(path), identity);
#ifdef PL_PIGGLE_SESSION
	verify_archive(archive, {0, 1});
	options.repository_count = 0;
#else
	verify_archive(archive, {0});
#endif
	expect_pending("second", true);
	auto saved = inventory();
	EXPECT_EQ(saved.incomplete, 0);
	pl_inventory_free(&saved);

	options.progress = nullptr;
	options.state = nullptr;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(archive_identity(path), identity);
	verify_archive(archive, {2});
	saved = inventory();
	EXPECT_EQ(saved.incomplete, 0);
	pl_inventory_free(&saved);
}

TEST_F(LauncherInstall, RejectsChangesToOriginalHoggDuringReplacement)
{
	const char *archive = "piggs/assets.hogg";
	const auto path = install / archive;
	const auto old = capture("edit.bin", "original bytes", PUBLISHER_ASSET);
	publish("first", {{nullptr, old.c_str(), PUBLISHER_ASSET, archive}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	const auto identity = archive_identity(path);
	const auto bytes = publisher_test::read(path);
	std::error_code link_error;
	fs::create_hard_link(path, temporary.path / "alias.hogg", link_error);
	if (link_error == std::errc::operation_not_supported)
		GTEST_SKIP() << link_error.message();
	ASSERT_FALSE(link_error) << link_error.message();
	const auto replacement = capture("edit.bin", "new bytes",
		PUBLISHER_ASSET);
	publish("second", {{nullptr, replacement.c_str(), PUBLISHER_ASSET,
		archive}});
	InstallInterruption stop;
	stop.path = archive;
	options.progress = interrupt_install;
	options.state = &stop;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	ASSERT_TRUE(stop.triggered);
	expect_pending("second", true);
	ASSERT_EQ(publisher_test::read(path), bytes);

	fs::last_write_time(path,
		fs::last_write_time(path) + std::chrono::seconds(5));
	ASSERT_EQ(archive_identity(path), identity);
	options.progress = nullptr;
	options.state = nullptr;
	options.repository_count = 0;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CONFLICT)
		<< error.message;
	EXPECT_EQ(archive_identity(path), identity);
	EXPECT_EQ(publisher_test::read(path), bytes);
	verify_archive(archive, {0});
}

TEST_F(LauncherInstall, RebuildsAnArchiveWithAHardLink)
{
	const char *archive = "piggs/assets.hogg";
	const auto path = install / archive;
	const auto initial = capture("a.bin", "original bytes",
		PUBLISHER_ASSET);
	const publisher_release_entry first{nullptr, initial.c_str(),
		PUBLISHER_ASSET, archive};
	publish("first", {first});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	const auto identity = archive_identity(path);
	ASSERT_FALSE(identity.empty());
	const auto original = publisher_test::read(path);
	const auto alias = temporary.path / "outside.hogg";
	std::error_code link_error;
	fs::create_hard_link(path, alias, link_error);
	if (link_error == std::errc::operation_not_supported)
		GTEST_SKIP() << link_error.message();
	ASSERT_FALSE(link_error) << link_error.message();
	ASSERT_EQ(archive_identity(alias), identity);

	const auto added = capture("b.bin", "new bytes", PUBLISHER_ASSET);
	publish("extended", {first,
		{nullptr, added.c_str(), PUBLISHER_ASSET, archive}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_NE(archive_identity(path), identity);
	EXPECT_EQ(archive_identity(alias), identity);
	EXPECT_EQ(publisher_test::read(alias), original);
}

TEST_F(LauncherInstall, BindsOfflinePlayToTheExactInventoryGeneration)
{
	pl_play_record playable{};
	EXPECT_EQ(pl_read_play(destination.c_str(), &playable, &error),
		PUBLISHER_NOT_FOUND);
	EXPECT_FALSE(fs::exists(install));
	EXPECT_FALSE(fs::exists(sidecar()));
	std::string game = capture("game", "original game");
	publish("first", {{nullptr, game.c_str(), PUBLISHER_LOOSE, nullptr}},
		{}, "game");
	channel("live", "first");
	pl_play_record updated{};
	ASSERT_EQ(pl_update(&options, "catalog-alias", "Test channel", &result,
		&error, &updated), PUBLISHER_OK) << error.message;
	ASSERT_EQ(pl_read_play(destination.c_str(), &playable, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_STREQ(updated.generation, playable.generation);
	EXPECT_STREQ(updated.release, playable.release);
	EXPECT_STREQ(updated.channel, playable.channel);
	EXPECT_STREQ(updated.display_name, playable.display_name);
	EXPECT_STREQ(updated.source_digest, playable.source_digest);
	EXPECT_EQ(updated.has_entrypoint, playable.has_entrypoint);
	pl_play_record_free(&updated);
	EXPECT_STREQ(playable.channel, "catalog-alias");
	EXPECT_STREQ(playable.display_name, "Test channel");
	EXPECT_STREQ(playable.release, "first");
	EXPECT_TRUE(playable.has_entrypoint);
	char digest[65]{};
	ASSERT_EQ(pl_play_source_digest(options.source, digest, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_STREQ(playable.source_digest, digest);
	EXPECT_EQ(publisher_test::read(sidecar() / "play.json").find(source),
		std::string::npos);
	pl_play_record_free(&playable);
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(pl_read_play(destination.c_str(), &playable, &error),
		PUBLISHER_NOT_FOUND);
}

TEST_F(LauncherInstall, RejectsStaleOrChangedEntrypointsWhileOffline)
{
	std::string game = capture("game", "original game");
	publish("first", {{nullptr, game.c_str(), PUBLISHER_LOOSE, nullptr}},
		{}, "game");
	channel("live", "first");
	ASSERT_EQ(pl_update(&options, "test", nullptr, &result, &error),
		PUBLISHER_OK) << error.message;
	pl_play_record stale{};
	ASSERT_EQ(pl_read_play(destination.c_str(), &stale, &error),
		PUBLISHER_OK) << error.message;
	channel("other", "first");
	ASSERT_EQ(pl_update(&options, "test", nullptr, &result, &error),
		PUBLISHER_OK) << error.message;
	fs::remove_all(releases);
	fs::remove_all(repository);
	EXPECT_EQ(pl_play(destination.c_str(), &stale, nullptr, 0, nullptr,
		nullptr, nullptr, &error), PUBLISHER_CONFLICT);
	pl_play_record_free(&stale);
	pl_play_record current{};
	ASSERT_EQ(pl_read_play(destination.c_str(), &current, &error),
		PUBLISHER_OK) << error.message;
	InstallInterruption cancel{"play", "game"};
	EXPECT_EQ(pl_play(destination.c_str(), &current, nullptr, 0, nullptr,
		interrupt_install, &cancel, &error), PUBLISHER_CANCELLED);
	EXPECT_TRUE(cancel.triggered);
	InstallInterruption replace{"play", "game", install / "game",
		"modified game", false, false};
	EXPECT_EQ(pl_play(destination.c_str(), &current, nullptr, 0, nullptr,
		interrupt_install, &replace, &error), PUBLISHER_INTEGRITY);
	EXPECT_TRUE(replace.triggered);
	pl_play_record_free(&current);
}

TEST_F(LauncherInstall, IncompleteInstallCannotBePlayed)
{
	std::string game = capture("game", "first game");
	publish("first", {{nullptr, game.c_str(), PUBLISHER_LOOSE, nullptr}},
		{}, "game");
	channel("live", "first");
	ASSERT_EQ(pl_update(&options, "live", nullptr, &result, &error),
		PUBLISHER_OK) << error.message;
	pl_play_record previous{};
	ASSERT_EQ(pl_read_play(destination.c_str(), &previous, &error),
		PUBLISHER_OK) << error.message;
	game = capture("game", "second game");
	publish("second", {{nullptr, game.c_str(), PUBLISHER_LOOSE, nullptr}},
		{}, "game");
	channel("live", "second");
	InstallInterruption cancel{"install", "game"};
	options.progress = interrupt_install;
	options.state = &cancel;
	ASSERT_EQ(pl_update(&options, "live", nullptr, &result, &error),
		PUBLISHER_CANCELLED) << error.message;
	EXPECT_TRUE(cancel.triggered);
	EXPECT_EQ(pl_play(destination.c_str(), &previous, nullptr, 0, nullptr,
		nullptr, nullptr, &error), PUBLISHER_NOT_FOUND);
	pl_play_record_free(&previous);
}

TEST_F(LauncherInstall, CancellingOverlayDiscoveryIsNotAnError)
{
	publish("base", {});
	char url[] = "https://example.org/index.json?secret";
	char *location = url;
	pl_overlay_set overlays{&location, 1, nullptr, 0};
	options.overlays = &overlays;
	InstallInterruption cancel{"metadata", url};
	options.progress = interrupt_install;
	options.state = &cancel;
	bool failed = false;
	auto old = publisher_set_thread_logger({
		[](const publisher_diagnostic *event, void *state) {
			if (!strcmp(event->level, "error"))
				*(bool *)state = true;
			EXPECT_EQ(strstr(event->location, "secret"), nullptr);
		}, &failed});
	auto status = pl_install(&options, &result, &error);
	publisher_set_thread_logger(old);
	EXPECT_EQ(status, PUBLISHER_CANCELLED);
	EXPECT_TRUE(cancel.triggered);
	EXPECT_FALSE(failed);
	EXPECT_FALSE(fs::exists(install));
}

TEST_F(LauncherInstall, ResumesPinnedOverlayBeforeBindingTheNewSelection)
{
	auto game = capture("game", "base game");
	auto old = capture("art", "old");
	auto next = capture("art", "new");
	publish("base", {{nullptr, game.c_str(), PUBLISHER_LOOSE, nullptr}},
		{}, "game");
	publish("one", {{nullptr, old.c_str(), PUBLISHER_LOOSE, nullptr}});
	publish("two", {{nullptr, next.c_str(), PUBLISHER_LOOSE, nullptr}});
	channel("overlay", "one");
	pl_overlay item{PL_SOURCE_CHANNEL, 1, "live"};
	auto index = (releases / "index.json").u8string();
	publisher_test::write(fs::u8path(index),
		R"({"schema":"publisher.launcher-index/2",)"
		R"("channels":{"live":"channels/overlay.json"}})");
	char *location = index.data();
	pl_index catalog{};
	ASSERT_EQ(pl_read_indexes(&location, 1, nullptr, nullptr, &catalog,
		&error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(catalog.channel_count, 1u);
	auto status = pl_play_source_digest(catalog.channels[0].location,
		item.source_digest, &error);
	pl_index_free(&catalog);
	ASSERT_EQ(status, PUBLISHER_OK) << error.message;
	pl_overlay_set overlays{&location, 1, &item, 1};
	options.overlays = &overlays;
	channel("live", "base");
	InstallInterruption cancel{"install", "art"};
	options.progress = interrupt_install;
	options.state = &cancel;
	ASSERT_EQ(pl_update(&options, "live", nullptr, &result, &error),
		PUBLISHER_CANCELLED) << error.message;
	ASSERT_TRUE(cancel.triggered);
	options.progress = nullptr;
	options.state = nullptr;
	channel("overlay", "two");
	channel("live", "base");
	ASSERT_EQ(pl_update(&options, "live", nullptr, &result, &error),
		PUBLISHER_CONFLICT) << error.message;
	EXPECT_EQ(publisher_test::read(install / "art"), "old");
	pl_play_record playable{};
	EXPECT_EQ(pl_read_play(destination.c_str(), &playable, &error),
		PUBLISHER_NOT_FOUND);
	ASSERT_EQ(pl_update(&options, "live", nullptr, &result, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_test::read(install / "art"), "new");
	ASSERT_EQ(pl_read_play(destination.c_str(), &playable, &error),
		PUBLISHER_OK);
	EXPECT_NE(*playable.overlay_digest, 0);
	pl_play_record_free(&playable);
	publisher_test::write(fs::u8path(index),
		R"({"schema":"publisher.launcher-index/2",)"
		R"("channels":{"live":"channels/live.json"}})");
	EXPECT_EQ(pl_update(&options, "live", nullptr, &result, &error),
		PUBLISHER_CONFLICT);
	EXPECT_EQ(publisher_test::read(install / "art"), "new");
}

TEST_F(LauncherInstall, PinnedUpdateCannotBindAnotherChannelsPlayRecord)
{
	const auto first = capture("game", "first game");
	publish("first", {{nullptr, first.c_str(), PUBLISHER_LOOSE, nullptr}},
		{}, "game");
	channel("live", "first");
	InstallInterruption cancel{"install", "game"};
	options.progress = interrupt_install;
	options.state = &cancel;
	ASSERT_EQ(pl_update(&options, "live", nullptr, &result, &error),
		PUBLISHER_CANCELLED);
	ASSERT_TRUE(cancel.triggered);
	options.progress = nullptr;
	options.state = nullptr;
	const auto second = capture("game", "second game");
	publish("second", {{nullptr, second.c_str(), PUBLISHER_LOOSE, nullptr}},
		{}, "game");
	channel("other", "second");
	EXPECT_EQ(pl_update(&options, "other", nullptr, &result, &error),
		PUBLISHER_CONFLICT) << error.message;
	EXPECT_EQ(publisher_test::read(install / "game"), "first game");
	pl_play_record playable{};
	EXPECT_EQ(pl_read_play(destination.c_str(), &playable, &error),
		PUBLISHER_NOT_FOUND);
	ASSERT_EQ(pl_update(&options, "other", nullptr, &result, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_test::read(install / "game"), "second game");
	ASSERT_EQ(pl_read_play(destination.c_str(), &playable, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_STREQ(playable.channel, "other");
	pl_play_record_free(&playable);
}

#ifdef __linux__
TEST_F(LauncherInstall, StartsAnExplicitWineRunnerWithTheVerifiedGamePath)
{
	std::string executable = capture("game.exe", "Windows release bytes");
	publish("first", {{nullptr, executable.c_str(), PUBLISHER_LOOSE,
		nullptr}}, {}, "game.exe");
	channel("live", "first");
	ASSERT_EQ(pl_update(&options, "live", nullptr, &result, &error),
		PUBLISHER_OK) << error.message;
	pl_play_record installed{};
	ASSERT_EQ(pl_read_play(destination.c_str(), &installed, &error),
		PUBLISHER_OK) << error.message;
	const auto runner_path = temporary.path / "runner with spaces";
	publisher_test::write(runner_path, "#!/bin/sh\n"
		"printf '%s\\n' \"$PWD\" \"$@\" > playing.tmp\n"
		"mv playing.tmp playing\n");
	fs::permissions(runner_path, fs::perms::owner_exec,
		fs::perm_options::add);
	const auto runner = runner_path.u8string();
	const char *arguments[] = {"extra argument", ""};
	EXPECT_EQ(pl_play(destination.c_str(), &installed, arguments, 2,
		runner.c_str(), nullptr, nullptr, &error), PUBLISHER_OK)
		<< error.message;
	pl_play_record_free(&installed);
	const auto output = install / "playing";
	const auto timeout = std::chrono::steady_clock::now() +
		std::chrono::seconds(5);
	while (!fs::exists(output) &&
	       std::chrono::steady_clock::now() < timeout)
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	ASSERT_TRUE(fs::exists(output));
	EXPECT_EQ(publisher_test::read(output), destination + "\n" +
		(install / "game.exe").u8string() + "\nextra argument\n\n");
	EXPECT_EQ(fs::status(install / "game.exe").permissions() &
		fs::perms::owner_exec, fs::perms::none);
}
#endif

TEST_F(LauncherInstall, InstallsUpdatesAndRemovesOwnedLooseFiles)
{
	std::string first = capture("bin/game.exe", "first");
	publish("first", {{nullptr, first.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(install / "bin/game.exe"), "first");
	publisher_test::write(install / "unmanaged", "preserved");
	std::string next = capture("bin/new.exe", "second");
	publish("second", {{nullptr, next.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_FALSE(fs::exists(install / "bin/game.exe"));
	EXPECT_EQ(publisher_test::read(install / "bin/new.exe"), "second");
	EXPECT_EQ(publisher_test::read(install / "unmanaged"), "preserved");
}

TEST_F(LauncherInstall, ReplacesUnmanagedDestinationsAndResumes)
{
	const auto loose = capture("game.exe", "target");
	const auto asset = capture("data/example.bin", "asset",
		PUBLISHER_ASSET);
	publish("first", {{nullptr, loose.c_str(), PUBLISHER_LOOSE},
		{nullptr, asset.c_str(), PUBLISHER_ASSET,
		 "piggs/assets.hogg"}});
	publisher_test::write(install / "game.exe", "unmanaged");
	publisher_test::write(install / "piggs/assets.hogg", "old archive");
	publisher_test::write(install / "notes.txt", "preserved");
	InstallInterruption stop{"install", "game.exe"};
	options.progress = interrupt_install;
	options.state = &stop;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	EXPECT_EQ(publisher_test::read(install / "game.exe"), "unmanaged");
	options.progress = nullptr;
	options.state = nullptr;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(install / "game.exe"), "target");
	EXPECT_EQ(publisher_test::read(install / "notes.txt"), "preserved");
	pl_fs *installed = nullptr;
	ASSERT_EQ(pl_fs_open(destination.c_str(), 0, &installed, &error),
		PUBLISHER_OK) << error.message;
	const pl_archive_file files[] = {
		{publisher_version_info(versions.back())}
	};
	EXPECT_EQ(pl_archive_verify(installed, "piggs/assets.hogg", files, 1,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	pl_fs_close(&installed);
}

TEST_F(LauncherInstall, AdoptsMatchingUnmanagedFilesWithoutDownloading)
{
	const auto loose = capture("game.exe", "target");
	const auto asset = capture("data/example.bin", "asset",
		PUBLISHER_ASSET);
	publish("first", {{nullptr, loose.c_str(), PUBLISHER_LOOSE},
		{nullptr, asset.c_str(), PUBLISHER_ASSET,
		 "piggs/assets.hogg"}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	fs::remove_all(sidecar());
	for (const auto *version : versions)
		ASSERT_TRUE(fs::remove(repository / "objects" /
			publisher_version_info(version)->sha256));
	const auto loose_time = fs::last_write_time(install / "game.exe");
	const auto archive_time = fs::last_write_time(install /
		"piggs/assets.hogg");
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(fs::last_write_time(install / "game.exe"), loose_time);
	EXPECT_EQ(fs::last_write_time(install / "piggs/assets.hogg"),
		archive_time);
	publish("empty", {});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_FALSE(fs::exists(install / "game.exe"));
	EXPECT_FALSE(fs::exists(install / "piggs/assets.hogg"));
}

TEST_F(LauncherInstall, NormalInstallOverwritesWithoutLegacyMigration)
{
	const auto cg = capture("cg.dll", "current DLL");
	publish("game", {{nullptr, cg.c_str(), PUBLISHER_LOOSE}});
	publisher_test::write(install / "cg.dll", "old DLL");
	publisher_test::write(install / "Thunderspy.exe", "legacy client");
	options.legacy_install = options.install;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(install / "cg.dll"), "current DLL");
	EXPECT_EQ(publisher_test::read(install / "Thunderspy.exe"),
		"legacy client");
	EXPECT_FALSE(fs::exists(sidecar() / "sweet-tea"));
}

TEST_F(LauncherInstall, MigrationKeepsOriginalsUntilReadyAndResumesMoves)
{
	const auto cg = capture("cg.dll", "new DLL");
	const auto ini = capture("version.ini", "same version");
	const auto *info = publisher_version_info(versions.back());
	publish("first", {{nullptr, cg.c_str(), PUBLISHER_LOOSE},
		{nullptr, ini.c_str(), PUBLISHER_LOOSE}});
	const auto alias = (install / ".").u8string();
	options.legacy_install = alias.c_str();
	options.adopt_legacy = true;
	options.skip_install_piggs = true;
	const auto backup = sidecar() / "sweet-tea";
	publisher_test::write(install / "cg.dll", "old DLL");
	publisher_test::write(install / "version.ini", "same version");
	publisher_test::write(install / "Thunderspy.exe", "older client");
	publisher_test::write(install / "piggs/base.PIGG", "old archive");
	publisher_test::write(install / "piggs/notes.txt", "my notes");
	/* Exact matches must be adopted without a download. */
	ASSERT_TRUE(fs::remove(repository / "objects" / info->sha256));
	const auto object = repository / "objects" /
		publisher_version_info(versions.front())->sha256;
	const auto missing = temporary.path / "parked";
	fs::rename(object, missing);
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_NOT_FOUND)
		<< error.message;
	expect_pending("first", false);
	ASSERT_EQ(pl_discard_pending(&options, &error), PUBLISHER_OK);
	EXPECT_FALSE(fs::exists(backup));
	EXPECT_EQ(publisher_test::read(install / "cg.dll"), "old DLL");
	EXPECT_TRUE(fs::exists(install / "piggs/base.PIGG"));
	fs::rename(missing, object);

	/* Interrupt once during backup, then again between the last
	 * backup and the publication of the new DLL. */
	InstallInterruption stop{"migrate", "piggs/base.PIGG"};
	options.progress = interrupt_install;
	options.state = &stop;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	expect_pending("first", true);
	EXPECT_EQ(publisher_test::read(backup / "cg.dll"), "old DLL");
	EXPECT_FALSE(fs::exists(install / "cg.dll"));
	EXPECT_TRUE(fs::exists(install / "piggs/base.PIGG"));
	options.legacy_install = nullptr;
	options.adopt_legacy = false;
	stop = {"install", "cg.dll"};
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	EXPECT_FALSE(fs::exists(install / "piggs/base.PIGG"));
	EXPECT_EQ(publisher_test::read(backup / "piggs/base.PIGG"),
		"old archive");
	options.progress = nullptr;
	options.state = nullptr;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(install / "cg.dll"), "new DLL");
	EXPECT_EQ(publisher_test::read(install / "version.ini"),
		"same version");
	EXPECT_FALSE(fs::exists(backup / "version.ini"));
	EXPECT_EQ(publisher_test::read(install / "piggs/notes.txt"),
		"my notes");

	const auto game = capture("thunderspy.exe", "new client");
	publish("second", {{nullptr, game.c_str(), PUBLISHER_LOOSE}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(install / "thunderspy.exe"),
		"new client");
	EXPECT_EQ(publisher_test::read(backup / "Thunderspy.exe"),
		"older client");
	EXPECT_FALSE(fs::exists(install / "version.ini"));
	EXPECT_FALSE(fs::exists(install / "cg.dll"));
}

TEST_F(LauncherInstall, IdentifiesPendingReleaseWithMissingVersions)
{
	publish("empty", {});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;

	/* Older launchers pinned the snapshot before checking for files
	 * left by a previous installer, without saving a target inventory. */
	const auto first = capture("first.exe", "first game");
	publish("first", {{nullptr, first.c_str(), PUBLISHER_LOOSE, nullptr}});
	publisher_release *target = nullptr;
	ASSERT_EQ(pl_read_source(&options, &target, &error), PUBLISHER_OK)
		<< error.message;
	pl_fs *game = nullptr, *saved = nullptr;
	char identity[128]{};
	ASSERT_EQ(pl_fs_open(destination.c_str(), 0, &game, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_EQ(pl_fs_identity(game, identity, &error), PUBLISHER_OK);
	pl_fs_close(&game);
	ASSERT_EQ(pl_fs_open(sidecar().u8string().c_str(), 0, &saved,
		&error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(pl_fs_lock(saved, &error), PUBLISHER_OK);
	pl_transaction *pending = nullptr;
	ASSERT_EQ(pl_transaction_begin(saved, identity, target, &pending,
		&error), PUBLISHER_OK) << error.message;
	pl_transaction_close(&pending);
	pl_fs_close(&saved);
	publisher_release_free(&target);

	root = (temporary.path / "other-files").u8string();
	roots[0] = root.c_str();
	const auto other = capture("other.exe", "other game");
	publish("second", {{nullptr, other.c_str(), PUBLISHER_LOOSE, nullptr}});
	channel("preview", "second");
	EXPECT_EQ(pl_update(&options, "preview", nullptr, &result, &error),
		PUBLISHER_NOT_FOUND) << error.message;
	EXPECT_NE(strstr(error.message, "pending update for 'first'"), nullptr);
	EXPECT_NE(strstr(error.message, first.c_str()), nullptr);
	expect_pending("first", false);
	ASSERT_EQ(pl_discard_pending(&options, &error), PUBLISHER_OK);
	ASSERT_EQ(pl_update(&options, "preview", nullptr, &result, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_test::read(install / "other.exe"), "other game");
}

TEST_F(LauncherInstall, RejectsUnknownSidecarWithoutCleaningItsContents)
{
	publish("empty", {});
	fs::path saved = sidecar() / "stage" / "user-file";
	publisher_test::write(saved, "unmanaged sidecar content");
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CONFLICT);
	EXPECT_EQ(publisher_test::read(saved), "unmanaged sidecar content");
}

TEST_F(LauncherInstall, LockFailurePreservesAnotherInstallersStaging)
{
	publish("empty", {});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK);
	pl_fs *held = nullptr;
	ASSERT_EQ(pl_fs_open(sidecar().u8string().c_str(), 0, &held, &error),
		PUBLISHER_OK);
	ASSERT_EQ(pl_fs_lock(held, &error), PUBLISHER_OK);
	fs::path staged = sidecar() / "stage" / "active-file";
	publisher_test::write(staged, "another installer's bytes");
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_BUSY);
	EXPECT_EQ(publisher_test::read(staged), "another installer's bytes");
	pl_fs_close(&held);
}

TEST_F(LauncherInstall, RecoversCrossArchiveSwapOffline)
{
	std::string a = capture("data/a.bin", std::string(3000, 'a'),
		PUBLISHER_ASSET);
	std::string b = capture("data/b.bin", std::string(3000, 'b'),
		PUBLISHER_ASSET);
	publish("first", {{nullptr, a.c_str(), PUBLISHER_ASSET, "a.hogg"},
		{nullptr, b.c_str(), PUBLISHER_ASSET, "b.hogg"}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	const auto a_identity = archive_identity(install / "a.hogg");
	const auto b_identity = archive_identity(install / "b.hogg");
	fs::remove_all(repository);
	publish("second", {{nullptr, a.c_str(), PUBLISHER_ASSET, "b.hogg"},
		{nullptr, b.c_str(), PUBLISHER_ASSET, "a.hogg"}});
	options.repository_count = 0;
	InstallInterruption stop;
	stop.path = "b.hogg";
	options.progress = interrupt_install;
	options.state = &stop;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	ASSERT_TRUE(stop.triggered);
	expect_pending("second", true);
	EXPECT_EQ(archive_identity(install / "a.hogg"), a_identity);
	EXPECT_EQ(archive_identity(install / "b.hogg"), b_identity);
	verify_archive("a.hogg", {1});
	verify_archive("b.hogg", {1});
	options.progress = nullptr;
	options.state = nullptr;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_STREQ(result.release, "second");
	EXPECT_EQ(archive_identity(install / "a.hogg"), a_identity);
	EXPECT_EQ(archive_identity(install / "b.hogg"), b_identity);
	verify_archive("a.hogg", {1});
	verify_archive("b.hogg", {0});
}

TEST_F(LauncherInstall, RepairsPublishedHoggBeforeFinishingPinnedUpdate)
{
	const auto b = capture("b.bin", "initial b", PUBLISHER_ASSET);
	publish("first", {{nullptr, b.c_str(), PUBLISHER_ASSET, "b.hogg"}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	const auto path = install / "a.hogg";
	ASSERT_FALSE(fs::exists(path));
	const std::string payload = "updated a payload";
	const auto next_a = capture("a.bin", payload, PUBLISHER_ASSET);
	const auto next_b = capture("b.bin", "updated b", PUBLISHER_ASSET);
	publish("second", {{nullptr, next_a.c_str(), PUBLISHER_ASSET, "a.hogg"},
		{nullptr, next_b.c_str(), PUBLISHER_ASSET, "b.hogg"}});
	InstallInterruption stop;
	stop.path = "b.hogg";
	options.progress = interrupt_install;
	options.state = &stop;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	ASSERT_TRUE(stop.triggered);
	expect_pending("second", true);
	const auto published_identity = archive_identity(path);
	ASSERT_FALSE(published_identity.empty());
	auto bytes = publisher_test::read(path);
	const size_t offset = bytes.find(payload);
	ASSERT_NE(offset, std::string::npos);
	bytes[offset] ^= 1;
	publisher_test::write(path, bytes);
	ASSERT_EQ(archive_identity(path), published_identity);

	publish("later", {});
	options.progress = nullptr;
	options.state = nullptr;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_STREQ(result.release, "second");
	EXPECT_NE(archive_identity(path), published_identity);
	verify_archive("a.hogg", {1});
	verify_archive("b.hogg", {2});
	EXPECT_FALSE(fs::exists(sidecar() / "transaction"));
}

TEST_F(LauncherInstall, ReusesMoreThanSixteenSourceArchivesOffline)
{
	std::array<std::string, 17> names, archives, payloads, fingerprints;
	std::vector<publisher_release_entry> entries;
	for (size_t i = 0; i < names.size(); ++i) {
		const auto suffix = std::to_string(i);
		names[i] = "data/file-" + suffix + ".bin";
		archives[i] = "piggs/source-" + suffix + ".hogg";
		payloads[i] = "content for file " + suffix;
		fingerprints[i] = capture(names[i].c_str(), payloads[i],
			PUBLISHER_ASSET);
		ASSERT_FALSE(fingerprints[i].empty());
		entries.push_back({nullptr, fingerprints[i].c_str(),
			PUBLISHER_ASSET, archives[i].c_str()});
	}
	publish("sources", entries);
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;

	for (auto &entry : entries) {
		entry.kind = PUBLISHER_LOOSE;
		entry.archive = nullptr;
	}
	publish("offline", entries);
	options.repository_count = 0;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_STREQ(result.release, "offline");
	for (size_t i = 0; i < names.size(); ++i) {
		EXPECT_EQ(publisher_test::read(install / names[i]),
			payloads[i]);
		EXPECT_FALSE(fs::exists(install / archives[i]));
	}
}

TEST_F(LauncherInstall, InstallsAndRepairsCompressedVersionLoose)
{
	const std::string logical(150000, 'a');
	const auto version = capture("data/example.bin", logical,
		PUBLISHER_ASSET);
	ASSERT_EQ(publisher_version_info(versions.back())->encoding,
		PUBLISHER_ZLIB);
	publish("loose", {{nullptr, version.c_str(), PUBLISHER_LOOSE}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	const auto path = install / "data/example.bin";
	EXPECT_EQ(publisher_test::read(path), logical);
	options.repository_count = 0;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	auto damaged = logical;
	damaged.back() = 'b';
	publisher_test::write(path, damaged);
	fs::last_write_time(path,
		fs::last_write_time(path) + std::chrono::seconds(1));
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_NOT_FOUND)
		<< error.message;
	EXPECT_EQ(publisher_test::read(path), damaged);
	options.repository_count = 1;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(path), logical);
}

TEST_F(LauncherInstall, MovingCompressedVersionNeedsStoredBytes)
{
	const std::string logical(150000, 'z');
	const publisher_header_recipe header{PUBLISHER_HEADER_PREFIX, 16, 0};
	const auto version = capture("data/example.bin", logical,
		PUBLISHER_ASSET, &header);
	const auto *info = publisher_version_info(versions.back());
	ASSERT_EQ(info->encoding, PUBLISHER_ZLIB);
	publish("archived", {{nullptr, version.c_str(), PUBLISHER_ASSET,
		"piggs/assets.hogg"}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	options.repository_count = 0;
	publish("loose", {{nullptr, version.c_str(), PUBLISHER_LOOSE}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	const auto path = install / "data/example.bin";
	EXPECT_EQ(publisher_test::read(path), logical);
	EXPECT_FALSE(fs::exists(install / "piggs/assets.hogg"));
	publish("archived", {{nullptr, version.c_str(), PUBLISHER_ASSET,
		"piggs/assets.hogg"}});
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_NOT_FOUND)
		<< error.message;
	EXPECT_EQ(publisher_test::read(path), logical);
	options.repository_count = 1;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_FALSE(fs::exists(path));
	pl_fs *installed = nullptr;
	ASSERT_EQ(pl_fs_open(destination.c_str(), 0, &installed, &error),
		PUBLISHER_OK) << error.message;
	const pl_archive_file files[] = {{info}};
	EXPECT_EQ(pl_archive_verify(installed, "piggs/assets.hogg", files, 1,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	pl_fs_close(&installed);
}

TEST_F(LauncherInstall, MovesRawVersionAcrossBothPlacementsOffline)
{
	const auto version = capture("data/example.bin", "raw example");
	publish("loose", {{nullptr, version.c_str(), PUBLISHER_LOOSE}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	options.repository_count = 0;
	publish("archived", {{nullptr, version.c_str(), PUBLISHER_ASSET,
		"piggs/assets.hogg"}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_FALSE(fs::exists(install / "data/example.bin"));
	EXPECT_TRUE(fs::exists(install / "piggs/assets.hogg"));
	publish("loose", {{nullptr, version.c_str(), PUBLISHER_LOOSE}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(install / "data/example.bin"),
		"raw example");
	EXPECT_FALSE(fs::exists(install / "piggs/assets.hogg"));
}

TEST_F(LauncherInstall, RetryReusesActivatedCompressedLooseBytes)
{
	const std::string logical(150000, 'a');
	const auto a = capture("a.bin", logical, PUBLISHER_ASSET);
	const auto *info = publisher_version_info(versions.back());
	ASSERT_EQ(info->encoding, PUBLISHER_ZLIB);
	const auto b = capture("b.exe", "next loose file");
	publish("ready", {{nullptr, a.c_str(), PUBLISHER_LOOSE},
		{nullptr, b.c_str(), PUBLISHER_LOOSE}});
	InstallInterruption stop;
	stop.path = "b.exe";
	options.progress = interrupt_install;
	options.state = &stop;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	ASSERT_TRUE(stop.triggered);
	EXPECT_EQ(publisher_test::read(install / "a.bin"), logical);
	ASSERT_TRUE(fs::remove(repository / "objects" / info->sha256));
	options.progress = nullptr;
	options.state = nullptr;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(install / "a.bin"), logical);
	EXPECT_EQ(publisher_test::read(install / "b.exe"), "next loose file");
}

TEST_F(LauncherInstall, PreservesRawCachedHeaderWhenMovedOffDisk)
{
	const publisher_header_recipe header{PUBLISHER_HEADER_PREFIX, 3, 0};
	const auto version = capture("data/example.bin", "header!",
		PUBLISHER_ASSET, &header);
	const auto *info = publisher_version_info(versions.back());
	ASSERT_EQ(info->encoding, PUBLISHER_RAW);
	ASSERT_TRUE(fs::remove(repository / "objects" / info->header_sha256));
	publish("loose", {{nullptr, version.c_str(), PUBLISHER_LOOSE}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	options.repository_count = 0;
	publish("archived", {{nullptr, version.c_str(), PUBLISHER_ASSET,
		"piggs/assets.hogg"}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	pl_fs *installed = nullptr;
	ASSERT_EQ(pl_fs_open(destination.c_str(), 0, &installed, &error),
		PUBLISHER_OK) << error.message;
	const pl_archive_file files[] = {{info}};
	EXPECT_EQ(pl_archive_verify(installed, "piggs/assets.hogg", files, 1,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	pl_fs_close(&installed);
}

TEST_F(LauncherInstall, FinishesPinnedTargetBeforeChangingOpaquePlacement)
{
	const publisher_header_recipe header{PUBLISHER_HEADER_PREFIX, 3, 0};
	ASSERT_FALSE(capture("a.bin", "payload", PUBLISHER_ASSET,
		&header).empty());
	publisher_file_info info = *publisher_version_info(versions.back());
	ASSERT_EQ(info.encoding, PUBLISHER_RAW);
	const std::string opaque_header = "xyz";
	char digest[65];
	ASSERT_EQ(px_hash(opaque_header.data(), opaque_header.size(), digest,
		&error), PUBLISHER_OK) << error.message;
	info.header_sha256 = digest;
	publisher_test::write(repository / "objects" / digest, opaque_header);
	publisher_buffer *encoded = nullptr;
	ASSERT_EQ(publisher_version_encode(&info, &encoded, &error),
		PUBLISHER_OK) << error.message;
	publisher_version *version = nullptr;
	ASSERT_EQ(publisher_version_decode(publisher_buffer_data(encoded),
		publisher_buffer_size(encoded), nullptr, &version, &error),
		PUBLISHER_OK) << error.message;
	versions.push_back(version);
	const char *a = publisher_version_info(version)->version;
	const std::string metadata((const char *)publisher_buffer_data(encoded),
		publisher_buffer_size(encoded));
	publisher_buffer_free(&encoded);
	publisher_test::write(repository / "versions" /
		(std::string(a) + ".json"), metadata);
	const auto b = capture("b.bin", "second", PUBLISHER_ASSET);
	publish("first", {{nullptr, a, PUBLISHER_ASSET, "z.hogg"},
		{nullptr, b.c_str(), PUBLISHER_ASSET, "z.hogg"}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	publish("second", {{nullptr, a, PUBLISHER_LOOSE},
		{nullptr, b.c_str(), PUBLISHER_ASSET, "z.hogg"}});
	InstallInterruption stop;
	stop.path = "z.hogg";
	options.progress = interrupt_install;
	options.state = &stop;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	ASSERT_TRUE(stop.triggered);
	ASSERT_EQ(publisher_test::read(install / "a.bin"), "payload");
	ASSERT_TRUE(fs::exists(install / "z.hogg"));
	options.progress = nullptr;
	options.state = nullptr;
	options.repository_count = 0;
	publish("third", {{nullptr, a, PUBLISHER_ASSET, "moved.hogg"},
		{nullptr, b.c_str(), PUBLISHER_ASSET, "z.hogg"}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_STREQ(result.release, "second");
	EXPECT_TRUE(fs::exists(install / "a.bin"));
	EXPECT_FALSE(fs::exists(install / "moved.hogg"));
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_NOT_FOUND);
	EXPECT_TRUE(fs::exists(install / "a.bin"));
	options.repository_count = 1;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_STREQ(result.release, "third");
	EXPECT_FALSE(fs::exists(install / "a.bin"));
	verify_archive("moved.hogg", {1});
}

TEST_F(LauncherInstall, UsesPackedVersionInBothPlacements)
{
	const std::string logical(150000, 'u');
	const publisher_header_recipe no_header{PUBLISHER_HEADER_NONE, 0, 0};
	const auto version = capture("game.exe", logical, PUBLISHER_AUTO,
		&no_header);
	const auto *captured = versions.back();
	const auto *info = publisher_version_info(captured);
	ASSERT_NE(info, nullptr);
	ASSERT_EQ(info->encoding, PUBLISHER_ZLIB);
	const auto object = repository / "objects" / info->sha256;
	const auto packed = temporary.path / "packed";
	pack(packed, {publisher_test::read(object)});
	const std::string packed_root = packed.u8string();
	roots[0] = packed_root.c_str();
	publish("loose", {{nullptr, version.c_str(), PUBLISHER_LOOSE}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(install / "game.exe"), logical);
	options.repository_count = 0;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	options.repository_count = 1;
	publish("archived", {{nullptr, version.c_str(), PUBLISHER_ASSET,
		"piggs/assets.hogg"}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_FALSE(fs::exists(install / "game.exe"));
	EXPECT_TRUE(fs::exists(install / "piggs/assets.hogg"));
	options.repository_count = 0;
	publish("loose", {{nullptr, version.c_str(), PUBLISHER_LOOSE}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(install / "game.exe"), logical);
}

TEST_F(LauncherInstall, ValidatesLogicalShaWhenDecodingOrRepairing)
{
	const publisher_header_recipe no_header{PUBLISHER_HEADER_NONE, 0, 0};
	ASSERT_FALSE(capture("game.exe", std::string(6000, 'a'),
		PUBLISHER_AUTO, &no_header).empty());
	const auto *info = publisher_version_info(versions.back());
	ASSERT_EQ(info->encoding, PUBLISHER_ZLIB);
	publisher_buffer *bytes = nullptr;
	const std::string incorrect_sha(64, '3');
	auto invalid = *info;
	invalid.logical_sha256 = incorrect_sha.c_str();
	ASSERT_EQ(publisher_version_encode(&invalid, &bytes, &error),
		PUBLISHER_OK) << error.message;
	publisher_version *wrong = nullptr;
	ASSERT_EQ(publisher_version_decode(publisher_buffer_data(bytes),
		publisher_buffer_size(bytes), nullptr, &wrong, &error),
		PUBLISHER_OK) << error.message;
	versions.push_back(wrong);
	const char *fingerprint = publisher_version_info(wrong)->version;
	const std::string metadata((const char *)publisher_buffer_data(bytes),
		publisher_buffer_size(bytes));
	publisher_test::write(repository / "versions" /
		(std::string(fingerprint) + ".json"), metadata);
	publisher_buffer_free(&bytes);
	publish("loose", {{nullptr, fingerprint, PUBLISHER_LOOSE}});
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_INTEGRITY)
		<< error.message;
	EXPECT_FALSE(fs::exists(install / "game.exe"));
	ASSERT_EQ(pl_discard_pending(&options, &error), PUBLISHER_OK)
		<< error.message;
	publish("archived", {{nullptr, fingerprint, PUBLISHER_ASSET,
		"piggs/assets.hogg"}});
#ifdef PL_PIGGLE_SESSION
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	ASSERT_TRUE(fs::exists(install / "piggs/assets.hogg"));
#endif
	options.repair = true;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_INTEGRITY)
		<< error.message;
}

TEST_F(LauncherInstall, AuthenticatesCompressedCachedHeaders)
{
	const publisher_header_recipe prefix{PUBLISHER_HEADER_PREFIX, 16, 0};
	const auto a = capture("data/a.bin", std::string(100000, 'a'),
		PUBLISHER_ASSET, &prefix);
	ASSERT_FALSE(capture("data/b.bin", std::string(100000, 'b'),
		PUBLISHER_ASSET, &prefix).empty());
	const auto *first = publisher_version_info(versions.front());
	ASSERT_EQ(first->encoding, PUBLISHER_ZLIB);
	const auto *second = publisher_version_info(versions.back());
	ASSERT_EQ(second->encoding, PUBLISHER_ZLIB);
	const auto a_bytes =
		publisher_test::read(repository / "objects" / first->sha256);
	const auto b_bytes =
		publisher_test::read(repository / "objects" / second->sha256);
	const std::string opaque(16, 'x');
	char digest[65];
	ASSERT_EQ(px_hash(opaque.data(), opaque.size(), digest, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_NO_FATAL_FAILURE(opaque_header(1, digest));
	const char *b = publisher_version_info(versions.back())->version;
	ASSERT_FALSE(capture("header.bin", opaque).empty());
	const auto packed = temporary.path / "packed";
	const std::string packed_root = packed.u8string();
	roots[0] = packed_root.c_str();
	const char *archive = "piggs/assets.hogg";
	publish("archive", {{nullptr, a.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, b, PUBLISHER_ASSET, archive}});
	ASSERT_FALSE(a_bytes.empty());
	auto damaged = a_bytes;
	damaged.back() ^= 1;
	ASSERT_NO_FATAL_FAILURE(pack(packed, {damaged, b_bytes, opaque}));
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_INTEGRITY)
		<< error.message;
	EXPECT_FALSE(fs::exists(install / archive));
	ASSERT_EQ(pl_discard_pending(&options, &error), PUBLISHER_OK)
		<< error.message;
	ASSERT_NO_FATAL_FAILURE(pack(packed, {a_bytes, b_bytes, opaque}));
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	verify_archive(archive, {0, 1});
}

TEST_F(LauncherInstall, AllowsEmptyReleaseWithoutRepositories)
{
	publish("empty", {}, {"piggs/empty.hogg"});
	options.repositories = nullptr;
	options.repository_count = 0;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_GT(fs::file_size(install / "piggs/empty.hogg"), 0u);
}

TEST_F(LauncherInstall, ReplacesLooseDestinationWithEmptyArchive)
{
	const char *path = "piggs/empty.hogg";
	const auto loose = capture(path, "loose bytes");
	publish("first", {{nullptr, loose.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;

	publish("second", {}, {path});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	verify_archive(path, {});
}

TEST_F(LauncherInstall, ResumesCompactCheckpointWithoutProviders)
{
	const auto keep = capture("keep.bin", "retained bytes");
	const auto add = capture("new.bin", "new bytes");
	const publisher_release_entry retained{nullptr, keep.c_str(),
		PUBLISHER_LOOSE, nullptr};
	publish("first", {retained});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	publish("second", {retained, {nullptr, add.c_str(), PUBLISHER_LOOSE,
		nullptr}});
	InstallInterruption stop;
	stop.phase = "install";
	stop.path = "new.bin";
	options.progress = interrupt_install;
	options.state = &stop;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	expect_pending("second", true);

	const auto path = sidecar() / "transaction/target/state.json";
	const auto checkpoint = publisher_test::read(path);
	EXPECT_EQ(checkpoint.find(keep), std::string::npos);
	EXPECT_NE(checkpoint.find(add), std::string::npos);
	EXPECT_EQ(checkpoint.find("\"release\""), std::string::npos);

	auto invalid = checkpoint;
	const auto field = invalid.find("\"transaction\":\"");
	ASSERT_NE(field, std::string::npos);
	const auto start = field + strlen("\"transaction\":\"");
	invalid[start] = invalid[start] == '0' ? '1' : '0';
	publisher_test::write(path, invalid);
	options.progress = nullptr;
	options.repository_count = 0;
	ASSERT_TRUE(fs::remove(source));
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_INTEGRITY);
	publisher_test::write(path, checkpoint);

	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(install / "keep.bin"), "retained bytes");
	EXPECT_EQ(publisher_test::read(install / "new.bin"), "new bytes");
	auto completed = inventory();
	EXPECT_EQ(completed.count, 2u);
	EXPECT_EQ(completed.verified_count, 2u);
	pl_inventory_free(&completed);
}

TEST_F(LauncherInstall, TransitionsOwnedFileIntoDirectory)
{
	std::string first = capture("config", "old file");
	publish("first", {{nullptr, first.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	std::string second = capture("config/game.ini", "new nested file");
	publish("second", {{nullptr, second.c_str(),
		PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_TRUE(fs::is_directory(install / "config"));
	EXPECT_EQ(publisher_test::read(install / "config/game.ini"),
		"new nested file");
}

TEST_F(LauncherInstall, ResumesWithAnUnrecordedParentDirectory)
{
	const auto first = capture("config", "old file");
	publish("first", {{nullptr, first.c_str(), PUBLISHER_LOOSE}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	const auto nested = capture("config/game.ini", "new settings");
	publish("second", {{nullptr, nested.c_str(), PUBLISHER_LOOSE}});

	/* Stop after mkdir and before the directory has a journal entry. */
	InstallInterruption stop;
	stop.path = "config/game.ini";
	stop.changed_path = install / "config";
	stop.directory = true;
	options.progress = interrupt_install;
	options.state = &stop;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED);
	ASSERT_TRUE(stop.triggered);
	ASSERT_TRUE(fs::is_directory(install / "config"));
	options.progress = nullptr;
	options.repository_count = 0;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(install / "config/game.ini"),
		"new settings");

	publish("empty", {});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	ASSERT_TRUE(fs::is_directory(install / "config"));
	EXPECT_TRUE(fs::is_empty(install / "config"));
}

TEST_F(LauncherInstall, TransitionsOwnedDirectoryIntoFile)
{
	std::string first = capture("config/game.ini", "old nested file");
	publish("first", {{nullptr, first.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	std::string second = capture("config", "new file");
	publish("second", {{nullptr, second.c_str(),
		PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_TRUE(fs::is_regular_file(install / "config"));
	EXPECT_EQ(publisher_test::read(install / "config"), "new file");
}

TEST_F(LauncherInstall, UnmanagedChildBlocksDirectoryTransitionBeforeRemoval)
{
	std::string first = capture("config/game.ini", "old nested file");
	publish("first", {{nullptr, first.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	publisher_test::write(install / "config/user.ini", "user settings");
	std::string prior = publisher_test::read(sidecar() / "state.json");
	std::string second = capture("config", "new file");
	publish("second", {{nullptr, second.c_str(),
		PUBLISHER_LOOSE, nullptr}});
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CONFLICT);
	EXPECT_EQ(publisher_test::read(install / "config/game.ini"),
		"old nested file");
	EXPECT_EQ(publisher_test::read(install / "config/user.ini"),
		"user settings");
	EXPECT_EQ(publisher_test::read(accepted_state_path()), prior);
}

TEST_F(LauncherInstall, PreflightsEveryTargetBeforeChangingReadyInstallation)
{
	std::string first = capture("old.exe", "ready executable");
	publish("first", {{nullptr, first.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	publisher_test::write(install / "z.exe/user.txt", "user file");
	std::string prior = publisher_test::read(sidecar() / "state.json");
	std::string a = capture("a.exe", "new first executable");
	std::string z = capture("z.exe", "new last executable");
	publish("second", {{nullptr, a.c_str(), PUBLISHER_LOOSE, nullptr},
		{nullptr, z.c_str(), PUBLISHER_LOOSE, nullptr}});
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CONFLICT);
	EXPECT_EQ(publisher_test::read(install / "old.exe"),
		"ready executable");
	EXPECT_EQ(publisher_test::read(install / "z.exe/user.txt"),
		"user file");
	EXPECT_FALSE(fs::exists(install / "a.exe"));
	EXPECT_EQ(publisher_test::read(accepted_state_path()), prior);
}

TEST_F(LauncherInstall, RepairsCorruptInstalledLooseBytes)
{
	std::string version = capture("game.exe", "accepted bytes");
	publish("first", {{nullptr, version.c_str(),
		PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	publisher_test::write(install / "game.exe", "corrupt bytes");
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(install / "game.exe"), "accepted bytes");
	auto saved = inventory();
	EXPECT_EQ(saved.incomplete, 0);
	pl_inventory_free(&saved);
}

TEST_F(LauncherInstall, ReconsidersALocalFileRestoredDuringPreflight)
{
	const auto first = capture("a.bin", "restored data");
	const auto last = capture("z.bin", "healthy data");
	publish("seed", {{nullptr, first.c_str(), PUBLISHER_LOOSE, nullptr},
		{nullptr, last.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;

	InstallInterruption restore;
	restore.phase = "verify";
	restore.path = "z.bin";
	restore.changed_path = install / "a.bin";
	restore.changed_bytes = "restored data";
	restore.cancel = false;
	options.progress = interrupt_install;
	options.state = &restore;
	options.repair = true;
	const auto packed = temporary.path / "packed";
	ASSERT_NO_FATAL_FAILURE(pack(packed,
		{"restored data", "healthy data"}));
	const auto packed_root = packed.u8string();
	roots[0] = packed_root.c_str();
	ASSERT_TRUE(fs::remove(packed / "packs" /
		(std::string(64, 'a') + ".hogg")));
	for (size_t count : {0u, 1u}) {
		options.repository_count = count;
		restore.triggered = false;
		publisher_test::write(install / "a.bin",
			count ? "damaged" : "damaged bytes");
		ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
			<< error.message;
		EXPECT_TRUE(restore.triggered);
		EXPECT_EQ(publisher_test::read(install / "a.bin"),
			"restored data");
	}
}

TEST_F(LauncherInstall, RepairsCorruptInstalledArchive)
{
	std::string version = capture("data/example.bin",
		std::string(10000, 'a'), PUBLISHER_ASSET);
	publish("first", {{nullptr, version.c_str(), PUBLISHER_ASSET,
		"piggs/assets.hogg"}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	publisher_test::write(install / "piggs/assets.hogg", "damaged archive");
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	pl_fs *installed = nullptr;
	ASSERT_EQ(pl_fs_open(destination.c_str(), 0, &installed, &error),
		PUBLISHER_OK) << error.message;
	const pl_archive_file files[] = {
		{publisher_version_info(versions.back())}
	};
	EXPECT_EQ(pl_archive_verify(installed, "piggs/assets.hogg", files, 1,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	pl_fs_close(&installed);
}

TEST_F(LauncherInstall, ReplacesDamagedPayloadWhileAddingAnArchiveEntry)
{
	const char *archive = "piggs/assets.hogg";
	const auto path = install / archive;
	const std::string old_bytes = "unique payload for the existing entry";
	const auto old = capture("a.bin", old_bytes, PUBLISHER_ASSET);
	ASSERT_EQ(publisher_version_info(versions[0])->encoding, PUBLISHER_RAW);
	const publisher_release_entry first{nullptr, old.c_str(),
		PUBLISHER_ASSET, archive};
	publish("first", {first});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	const auto identity = archive_identity(path);
	ASSERT_FALSE(identity.empty());
	auto archive_bytes = publisher_test::read(path);
	const auto start = archive_bytes.find(old_bytes);
	ASSERT_NE(start, std::string::npos);
	archive_bytes[start] ^= 1;
	publisher_test::write(path, archive_bytes);
	fs::last_write_time(path,
		fs::last_write_time(path) + std::chrono::seconds(1));

	const auto addition = capture("b.bin", "added bytes", PUBLISHER_ASSET);
	publish("repaired", {first,
		{nullptr, addition.c_str(), PUBLISHER_ASSET, archive}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(archive_identity(path), identity);
	verify_archive(archive, {0, 1});
	EXPECT_STREQ(result.release, "repaired");
}

TEST_F(LauncherInstall, RepairsDamagedCompressedEntryInPlace)
{
	const char *archive = "piggs/assets.hogg";
	const auto bad = capture("bad.bin", std::string(16384, 'a'),
		PUBLISHER_ASSET);
	const auto healthy = capture("healthy.bin", "retained",
		PUBLISHER_ASSET);
	publish("first", {{nullptr, bad.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, healthy.c_str(), PUBLISHER_ASSET, archive}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	const auto path = install / archive;
	const auto identity = archive_identity(path);
	ASSERT_FALSE(identity.empty());
	const auto *info = publisher_version_info(versions[0]);
	ASSERT_EQ(info->encoding, PUBLISHER_ZLIB);
	auto bytes = publisher_test::read(path);
	const auto object = repository / "objects" / info->sha256;
	const auto offset = bytes.find(publisher_test::read(object));
	ASSERT_NE(offset, std::string::npos);
	bytes[offset] ^= 1;
	publisher_test::write(path, bytes);
	ASSERT_TRUE(fs::remove(repository / "objects" /
		publisher_version_info(versions[1])->sha256));

	struct RepairReads {
		bool activating = false;
		int healthy_before_activation = 0;
		int healthy_after_activation = 0;
		int replaced_after_activation = 0;
	} reads;
	options.progress = [](const publisher_progress *event, void *state) {
		auto *reads = static_cast<RepairReads *>(state);
		if (!strcmp(event->phase, "install"))
			reads->activating = true;
		if (strcmp(event->phase, "verify") || event->completed)
			return 1;
		if (!strcmp(event->path, "healthy.bin")) {
			if (reads->activating)
				++reads->healthy_after_activation;
			else
				++reads->healthy_before_activation;
		}
		if (reads->activating && !strcmp(event->path, "bad.bin"))
			++reads->replaced_after_activation;
		return 1;
	};
	options.state = &reads;
	options.repair = true;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(reads.healthy_before_activation, 1);
#ifdef PL_PIGGLE_SESSION
	EXPECT_EQ(reads.healthy_after_activation, 0);
#endif
	EXPECT_EQ(reads.replaced_after_activation, 1);
	EXPECT_EQ(archive_identity(path), identity);
	verify_archive(archive, {0, 1});
}

TEST_F(LauncherInstall, HeaderOnlyVersionChangeReusesInstalledPayloadObject)
{
	std::string logical(10000, 'a');
	publisher_header_recipe short_header{PUBLISHER_HEADER_PREFIX, 8, 0};
	std::string first = capture("data/example.bin", logical,
		PUBLISHER_ASSET, &short_header);
	auto *old = publisher_version_info(versions.back());
	std::string payload_sha256 = old->sha256;
	publish("first", {{nullptr, first.c_str(), PUBLISHER_ASSET,
		"piggs/assets.hogg"}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	const auto path = install / "piggs/assets.hogg";
	const auto identity = archive_identity(path);
	ASSERT_FALSE(identity.empty());
	publisher_header_recipe long_header{PUBLISHER_HEADER_PREFIX, 16, 0};
	std::string second = capture("data/example.bin", logical,
		PUBLISHER_ASSET, &long_header);
	auto *next = publisher_version_info(versions.back());
	ASSERT_NE(first, second);
	ASSERT_EQ(payload_sha256, next->sha256);
	ASSERT_EQ(next->header_size, 16u);
	ASSERT_TRUE(fs::remove(repository / "objects" / payload_sha256));
	publish("second", {{nullptr, second.c_str(), PUBLISHER_ASSET,
		"piggs/assets.hogg"}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(archive_identity(path), identity);
	EXPECT_STREQ(result.release, "second");
	verify_archive("piggs/assets.hogg", {1});
}

TEST_F(LauncherInstall, CancellationDuringStagingPreservesReadyState)
{
	std::string first = capture("old.exe", "ready executable");
	publish("first", {{nullptr, first.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	std::string prior = publisher_test::read(sidecar() / "state.json");
	std::string second = capture("new.exe", "next executable");
	publish("second", {{nullptr, second.c_str(),
		PUBLISHER_LOOSE, nullptr}});
	InstallInterruption stop;
	stop.phase = "copy";
	stop.path = "new.exe";
	options.progress = interrupt_install;
	options.state = &stop;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED);
	EXPECT_TRUE(stop.triggered);
	EXPECT_EQ(result.release[0], 0);
	EXPECT_EQ(publisher_test::read(install / "old.exe"),
		"ready executable");
	EXPECT_FALSE(fs::exists(install / "new.exe"));
	expect_pending("second", false);
	EXPECT_EQ(publisher_test::read(accepted_state_path()), prior);
	ASSERT_EQ(pl_discard_pending(&options, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_FALSE(fs::exists(sidecar() / "transaction"));
	EXPECT_EQ(publisher_test::read(sidecar() / "state.json"), prior);
}

TEST_F(LauncherInstall, RetryCompletesInterruptedApplyAndDropsObsoletePaths)
{
	std::string first = capture("old.exe", "ready executable");
	publish("first", {{nullptr, first.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	std::string a = capture("a.exe", "new first executable");
	std::string b = capture("b.exe", "new last executable");
	publish("second", {{nullptr, a.c_str(), PUBLISHER_LOOSE, nullptr},
		{nullptr, b.c_str(), PUBLISHER_LOOSE, nullptr}});
	InstallInterruption stop;
	stop.path = "b.exe";
	options.progress = interrupt_install;
	options.state = &stop;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED);
	ASSERT_TRUE(stop.triggered);
	EXPECT_FALSE(fs::exists(install / "old.exe"));
	EXPECT_EQ(publisher_test::read(install / "a.exe"),
		"new first executable");
	EXPECT_FALSE(fs::exists(install / "b.exe"));
	expect_pending("second", true);
	EXPECT_EQ(pl_discard_pending(&options, &error), PUBLISHER_CONFLICT);
	auto saved = inventory();
	EXPECT_EQ(saved.incomplete, 0);
	EXPECT_TRUE(tracks_path(saved, "old.exe"));
	ASSERT_NE(saved.release, nullptr);
	EXPECT_STREQ(publisher_release_info_get(saved.release)->name, "first");
	pl_inventory_free(&saved);
	options.progress = nullptr;
	options.state = nullptr;
	options.repository_count = 0;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_STREQ(result.release, "second");
	EXPECT_EQ(publisher_test::read(install / "b.exe"),
		"new last executable");
	EXPECT_FALSE(fs::exists(install / "old.exe"));
	saved = inventory();
	EXPECT_EQ(saved.incomplete, 0);
	EXPECT_EQ(saved.owned.count, 2u);
	pl_inventory_free(&saved);
}

TEST_F(LauncherInstall, ResumesAfterSavingFinalVerificationObservations)
{
	const auto version = capture("game.exe", "installed executable");
	publish("ready", {{nullptr, version.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	auto state = inventory();
	ASSERT_EQ(state.verified_count, 1u);

	/* Recreate a committed update with a verified target awaiting acceptance. */
	pl_fs *installed = nullptr, *private_fs = nullptr;
	pl_transaction *pending = nullptr;
	char identity[128]{};
	ASSERT_EQ(pl_fs_open(destination.c_str(), 0, &installed, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(pl_fs_identity(installed, identity, &error), PUBLISHER_OK)
		<< error.message;
	pl_fs_close(&installed);
	ASSERT_EQ(pl_fs_open(sidecar().u8string().c_str(), 0, &private_fs,
		&error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(pl_fs_lock(private_fs, &error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(pl_transaction_begin(private_fs, identity, state.release,
		&pending, &error), PUBLISHER_OK) << error.message;
	pl_transaction_operation keep{};
	keep.kind = PL_TXN_KEEP;
	keep.phase = PL_TXN_READY;
	keep.path = state.verified[0].path;
	keep.old_identity = state.verified[0].file.identity;
	ASSERT_EQ(pl_transaction_add(pending, &keep, &error), PUBLISHER_OK)
		<< error.message;
	ASSERT_EQ(pl_state_save(pl_transaction_target(pending), identity, &state,
		&error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(pl_transaction_commit(pending, &error), PUBLISHER_OK)
		<< error.message;
	pl_transaction_close(&pending);
	pl_fs_close(&private_fs);
	pl_inventory_free(&state);

	source = (releases / "missing.json").u8string();
	options.source = source.c_str();
	options.repository_count = 0;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_STREQ(result.release, "ready");
	EXPECT_FALSE(fs::exists(sidecar() / "transaction"));
	EXPECT_EQ(publisher_test::read(install / "game.exe"),
		"installed executable");
	state = inventory();
	EXPECT_EQ(state.verified_count, 1u);
	pl_inventory_free(&state);
}

TEST_F(LauncherInstall, RepeatedInterruptionsFinishEachPinnedTargetFirst)
{
	std::string first = capture("old.exe", "original");
	publish("first", {{nullptr, first.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	std::string a = capture("a.exe", "first a");
	std::string b = capture("b.exe", "first b");
	publish("second", {{nullptr, a.c_str(), PUBLISHER_LOOSE, nullptr},
		{nullptr, b.c_str(), PUBLISHER_LOOSE, nullptr}});
	InstallInterruption stop;
	stop.path = "b.exe";
	options.progress = interrupt_install;
	options.state = &stop;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED);
	ASSERT_TRUE(stop.triggered);
	std::string c = capture("c.exe", "second c");
	std::string d = capture("d.exe", "second d");
	publish("third", {{nullptr, c.c_str(), PUBLISHER_LOOSE, nullptr},
		{nullptr, d.c_str(), PUBLISHER_LOOSE, nullptr}});
	stop.path = "d.exe";
	stop.triggered = false;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_STREQ(result.release, "second");
	EXPECT_FALSE(stop.triggered);
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED);
	ASSERT_TRUE(stop.triggered);
	expect_pending("third", true);
	auto saved = inventory();
	EXPECT_EQ(saved.incomplete, 0);
	for (const char *name : {"a.exe", "b.exe"})
		EXPECT_TRUE(tracks_path(saved, name)) << name;
	EXPECT_EQ(saved.count, 2u);
	pl_inventory_free(&saved);
	publish("empty", {});
	options.progress = nullptr;
	options.state = nullptr;
	options.repositories = nullptr;
	options.repository_count = 0;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_STREQ(result.release, "third");
	EXPECT_EQ(publisher_test::read(install / "c.exe"), "second c");
	EXPECT_EQ(publisher_test::read(install / "d.exe"), "second d");
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_STREQ(result.release, "empty");
	for (const char *name : {"old.exe", "a.exe", "b.exe", "c.exe", "d.exe"})
		EXPECT_FALSE(fs::exists(install / name)) << name;
	saved = inventory();
	EXPECT_EQ(saved.incomplete, 0);
	EXPECT_EQ(saved.owned.count, 0u);
	EXPECT_EQ(saved.count, 0u);
	pl_inventory_free(&saved);
}

TEST_F(LauncherInstall, FailedFinalVerificationNeverPromotesReadyState)
{
	std::string a = capture("a.exe", "valid a");
	std::string b = capture("b.exe", "valid b");
	publish("first", {{nullptr, a.c_str(), PUBLISHER_LOOSE, nullptr},
		{nullptr, b.c_str(), PUBLISHER_LOOSE, nullptr}});
	InstallInterruption tamper;
	tamper.path = "b.exe";
	tamper.cancel = false;
	tamper.changed_path = install / "a.exe";
	tamper.changed_bytes = "changed after activation";
	options.progress = interrupt_install;
	options.state = &tamper;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_INTEGRITY);
	ASSERT_TRUE(tamper.triggered);
	EXPECT_EQ(result.release[0], 0);
	expect_pending("first", true);
	auto saved = inventory();
	EXPECT_EQ(saved.incomplete, 0);
	EXPECT_EQ(saved.release, nullptr);
	pl_inventory_free(&saved);
	options.progress = nullptr;
	options.state = nullptr;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(install / "a.exe"), "valid a");
	saved = inventory();
	EXPECT_EQ(saved.incomplete, 0);
	ASSERT_NE(saved.release, nullptr);
	EXPECT_STREQ(publisher_release_info_get(saved.release)->name, "first");
	pl_inventory_free(&saved);
}

TEST_F(LauncherInstall, TamperedStagingBytesAreNeverReportedReady)
{
	std::string version = capture("game.exe", "accepted executable");
	publish("first", {{nullptr, version.c_str(),
		PUBLISHER_LOOSE, nullptr}});
	InstallInterruption tamper;
	tamper.path = "game.exe";
	tamper.cancel = false;
	tamper.changed_path = sidecar() / "stage/0.loose";
	tamper.changed_bytes = "changed staged executable";
	options.progress = interrupt_install;
	options.state = &tamper;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_INTEGRITY);
	ASSERT_TRUE(tamper.triggered);
	EXPECT_EQ(result.release[0], 0);
	expect_pending("first", true);
	auto saved = inventory();
	EXPECT_EQ(saved.incomplete, 0);
	EXPECT_EQ(saved.release, nullptr);
	pl_inventory_free(&saved);
	options.progress = nullptr;
	options.state = nullptr;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(install / "game.exe"),
		"accepted executable");
}

TEST_F(LauncherInstall, ReplacementRootCannotReuseAnotherDirectorysSidecar)
{
	std::string version = capture("game.exe", "installed executable");
	publish("first", {{nullptr, version.c_str(),
		PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	std::string prior = publisher_test::read(sidecar() / "state.json");
	fs::rename(install, temporary.path / "original-game");
	publisher_test::write(install / "game.exe", "replacement user file");
	fs::rename(temporary.path / "original-game/.launcher", sidecar());
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CONFLICT);
	EXPECT_EQ(publisher_test::read(install / "game.exe"),
		"replacement user file");
	EXPECT_EQ(publisher_test::read(sidecar() / "state.json"), prior);
}

TEST_F(LauncherInstall, DestinationLinkCannotWriteLauncherState)
{
	std::string version = capture("data/extra", "release bytes");
	publish("first", {{nullptr, version.c_str(),
		PUBLISHER_LOOSE, nullptr}});
	fs::create_directories(sidecar());
	std::error_code failed;
	fs::create_directory_symlink(sidecar(), install / "data", failed);
	if (failed)
		GTEST_SKIP() << "Cannot create directory symlink: " << failed;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CONFLICT);
	EXPECT_FALSE(fs::exists(sidecar() / "extra"));
}

TEST_F(LauncherInstall, SymlinkedSidecarDoesNotEscapeToAnotherDirectory)
{
	std::string version = capture("game.exe", "installed executable");
	publish("first", {{nullptr, version.c_str(),
		PUBLISHER_LOOSE, nullptr}});
	auto outside = temporary.path / "outside";
	fs::create_directories(outside);
	std::error_code failed;
	fs::create_directory(install);
	fs::create_directory_symlink(outside, sidecar(), failed);
	if (failed)
		GTEST_SKIP() << "Cannot create directory symlink: " << failed;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CONFLICT);
	EXPECT_TRUE(fs::is_empty(outside));
	EXPECT_FALSE(fs::exists(install / "game.exe"));
}

TEST_F(LauncherInstall, SelectedDirectoryLinkSharesInstallationState)
{
	std::string version = capture("game.exe", "installed executable");
	publish("first", {{nullptr, version.c_str(),
		PUBLISHER_LOOSE, nullptr}});
	fs::create_directory(install);
	auto alias = temporary.path / "chosen-game";
	std::error_code failed;
	fs::create_directory_symlink(install, alias, failed);
	if (failed)
		GTEST_SKIP() << "Cannot create directory symlink: " << failed;
	std::string chosen = alias.u8string();
	options.install = chosen.c_str();
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(install / "game.exe"),
		"installed executable");
	EXPECT_TRUE(fs::exists(accepted_state_path()));
	EXPECT_FALSE(fs::exists(chosen + ".publisher-launcher"));
	options.install = destination.c_str();
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
}

TEST_F(LauncherInstall, SymlinkedTargetParentPreservesOutsideFiles)
{
	std::string first = capture("old.exe", "ready executable");
	publish("first", {{nullptr, first.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	auto outside = temporary.path / "outside";
	publisher_test::write(outside / "game.exe", "outside user file");
	std::error_code failed;
	fs::create_directory_symlink(outside, install / "bin", failed);
	if (failed)
		GTEST_SKIP() << "Cannot create directory symlink: " << failed;
	std::string second = capture("bin/game.exe", "new executable");
	publish("second", {{nullptr, second.c_str(),
		PUBLISHER_LOOSE, nullptr}});
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CONFLICT);
	EXPECT_EQ(publisher_test::read(outside / "game.exe"),
		"outside user file");
	EXPECT_EQ(publisher_test::read(install / "old.exe"),
		"ready executable");
}

TEST_F(LauncherInstall, ConfinedLinkPreservesPhysicalOwnership)
{
	std::string first = capture("physical/game.exe", "old executable");
	publish("first", {{nullptr, first.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	std::error_code failed;
	fs::create_directory_symlink(install / "physical", install / "bin",
		failed);
	if (failed)
		GTEST_SKIP() << "Cannot create directory symlink: " << failed;
	std::string second = capture("bin/game.exe", "new executable");
	publish("second", {{nullptr, second.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(install / "physical/game.exe"),
		"new executable");
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	ASSERT_TRUE(fs::remove(install / "bin"));
	publisher_test::write(install / "other/game.exe", "unmanaged");
	fs::create_directory_symlink(install / "other", install / "bin");
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(install / "other/game.exe"),
		"new executable");
	EXPECT_FALSE(fs::exists(install / "physical/game.exe"));
}

TEST_F(LauncherInstall, ConfinedFileLinkCannotDuplicateAPhysicalDestination)
{
	std::string first = capture("game.exe", "old executable");
	publish("first", {{nullptr, first.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	std::error_code failed;
	fs::create_symlink("game.exe", install / "alias.exe", failed);
	if (failed)
		GTEST_SKIP() << "Cannot create file symlink: " << failed;
	std::string second = capture("alias.exe", "new executable");
	publish("second", {{nullptr, second.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_TRUE(fs::is_symlink(install / "alias.exe"));
	EXPECT_EQ(publisher_test::read(install / "game.exe"), "new executable");
	publish("third", {{nullptr, first.c_str(), PUBLISHER_LOOSE, nullptr},
		{nullptr, second.c_str(), PUBLISHER_LOOSE, nullptr}});
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CONFLICT);
	EXPECT_EQ(publisher_test::read(install / "game.exe"), "new executable");
}

TEST_F(LauncherInstall, ConfinedLinkCannotRedirectAPendingUpdate)
{
	std::string version = capture("bin/game.exe", "installed executable");
	publish("first", {{nullptr, version.c_str(), PUBLISHER_LOOSE, nullptr}});
	fs::create_directories(install / "physical");
	fs::create_directory(install / "other");
	std::error_code failed;
	fs::create_directory_symlink(install / "physical", install / "bin",
		failed);
	if (failed)
		GTEST_SKIP() << "Cannot create directory symlink: " << failed;
	InstallInterruption stop;
	stop.path = "physical/game.exe";
	options.progress = interrupt_install;
	options.state = &stop;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	ASSERT_TRUE(stop.triggered);
	options.progress = nullptr;
	options.state = nullptr;
	ASSERT_TRUE(fs::remove(install / "bin"));
	fs::create_directory_symlink(install / "other", install / "bin");
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CONFLICT);
	EXPECT_TRUE(fs::is_empty(install / "other"));
	EXPECT_TRUE(fs::is_empty(install / "physical"));
	ASSERT_TRUE(fs::remove(install / "bin"));
	fs::create_directory_symlink(install / "physical", install / "bin");
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(install / "physical/game.exe"),
		"installed executable");
}

TEST_F(LauncherInstall, UnmanagedFileAppearingDuringApplyRemainsUnowned)
{
	std::string version = capture("game.exe", "selected executable");
	publish("first", {{nullptr, version.c_str(),
		PUBLISHER_LOOSE, nullptr}});
	InstallInterruption race;
	race.path = "game.exe";
	race.cancel = false;
	race.changed_path = install / "game.exe";
	race.changed_bytes = "new user file";
	options.progress = interrupt_install;
	options.state = &race;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CONFLICT);
	ASSERT_TRUE(race.triggered);
	EXPECT_EQ(publisher_test::read(install / "game.exe"), "new user file");
	options.progress = nullptr;
	options.state = nullptr;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CONFLICT);
	EXPECT_EQ(publisher_test::read(install / "game.exe"), "new user file");
}

TEST_F(LauncherInstall, ParentCreatedDuringApplyRemainsUnowned)
{
	std::string version = capture("bin/game.exe", "selected executable");
	publish("first", {{nullptr, version.c_str(),
		PUBLISHER_LOOSE, nullptr}});
	InstallInterruption race;
	race.path = "bin/game.exe";
	race.cancel = false;
	race.directory = true;
	race.changed_path = install / "bin";
	options.progress = interrupt_install;
	options.state = &race;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	ASSERT_TRUE(race.triggered);
	EXPECT_EQ(publisher_test::read(install / "bin/game.exe"),
		"selected executable");
	options.progress = nullptr;
	options.state = nullptr;
	publish("empty", {});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	ASSERT_TRUE(fs::is_directory(install / "bin"));
	EXPECT_TRUE(fs::is_empty(install / "bin"));
}

TEST_F(LauncherInstall, ObsoleteOwnedSymlinkCannotLeaveAReadyInstallation)
{
	std::string version = capture("game.exe", "installed executable");
	publish("first", {{nullptr, version.c_str(),
		PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	auto outside = temporary.path / "outside.exe";
	publisher_test::write(outside, "outside user file");
	fs::remove(install / "game.exe");
	std::error_code failed;
	fs::create_symlink(outside, install / "game.exe", failed);
	if (failed)
		GTEST_SKIP() << "Cannot create file symlink: " << failed;
	publish("empty", {});
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CONFLICT);
	EXPECT_EQ(result.release[0], 0);
	EXPECT_TRUE(fs::is_symlink(install / "game.exe"));
	EXPECT_EQ(publisher_test::read(outside), "outside user file");
	expect_pending("empty", true);
	auto saved = inventory();
	EXPECT_EQ(saved.incomplete, 0);
	EXPECT_EQ(saved.owned.count, 1u);
	pl_inventory_free(&saved);
	fs::remove(install / "game.exe");
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	saved = inventory();
	EXPECT_EQ(saved.incomplete, 0);
	EXPECT_EQ(saved.owned.count, 0u);
	pl_inventory_free(&saved);
}

#ifdef PL_PIGGLE_SESSION
TEST_F(LauncherInstall, UpdatesAndRepairsFromNestedPigg)
{
	const char *name = "data/old.bin";
	const char *hogg = "piggs/assets.hogg";
	const auto pigg = install / "legacy" / "base.PIGG";
	const std::string logical = "Test-PIGG-asset-" + std::string(4096, 'a');
	const auto version = capture(name, logical);
	const auto *info = publisher_version_info(versions.back());
	ASSERT_EQ(info->encoding, PUBLISHER_RAW);
	const auto base = capture(name, "Initial installed content");
	publish("first", {{nullptr, base.c_str(), PUBLISHER_ASSET, hogg}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	ASSERT_NO_FATAL_FAILURE(write_pigg(pigg, name, logical));
	const auto original = publisher_test::read(pigg);
	publish("next", {{nullptr, version.c_str(), PUBLISHER_ASSET, hogg}});
	ASSERT_TRUE(fs::remove(repository / "objects" / info->sha256));
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	verify_archive(hogg, {0});

	auto bytes = publisher_test::read(install / hogg);
	auto offset = bytes.find(logical);
	ASSERT_NE(offset, std::string::npos);
	bytes[offset] ^= 0x20;
	publisher_test::write(install / hogg, bytes);
	options.repair = true;
	options.repository_count = 0;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	verify_archive(hogg, {0});
	EXPECT_EQ(publisher_test::read(pigg), original);
}

TEST_F(LauncherInstall, UsesExternalPiggAndFallsBackAfterRemoval)
{
	const char *name = "data/old.bin";
	const char *hogg = "piggs/assets.hogg";
	const auto legacy = temporary.path / "old install";
	const auto pigg = legacy / "piggs" / "base.pigg";
	const auto legacy_path = legacy.u8string();
	const std::string logical = "legacy asset " + std::string(4096, 'a');
	const auto version = capture(name, logical, PUBLISHER_ASSET);
	const auto *info = publisher_version_info(versions.back());
	ASSERT_EQ(info->encoding, PUBLISHER_ZLIB);
	ASSERT_NO_FATAL_FAILURE(write_pigg(pigg, name, logical));
	publish("first", {{nullptr, version.c_str(), PUBLISHER_ASSET, hogg}});
	const auto object = repository / "objects" / info->sha256;
	const auto parked = temporary.path / "parked";
	fs::rename(object, parked);
	options.legacy_install = legacy_path.c_str();
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	verify_archive(hogg, {0});
	EXPECT_TRUE(fs::is_regular_file(pigg));
	EXPECT_FALSE(fs::exists(legacy / pl_private_directory));

	const auto backup = install / "legacy piggs" / "base.pigg";
	fs::create_directory(backup.parent_path());
	ASSERT_TRUE(fs::copy_file(pigg, backup));
	auto damaged = publisher_test::read(pigg);
	ASSERT_FALSE(damaged.empty());
	damaged.back() ^= 1;
	publisher_test::write(pigg, damaged);
	options.repair = true;
	ASSERT_TRUE(fs::remove(install / hogg));
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	verify_archive(hogg, {0});

	const char *donor_path = "legacy piggs/base.pigg";
	const auto donor = capture(donor_path, publisher_test::read(backup));
	ASSERT_TRUE(fs::remove(backup));
	publish("managed-donor", {
		{nullptr, version.c_str(), PUBLISHER_ASSET, hogg},
		{nullptr, donor.c_str(), PUBLISHER_LOOSE}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	const auto same_root = (install / ".").u8string();
	fs::remove_all(legacy);
	ASSERT_TRUE(fs::remove(install / hogg));
	const auto replacement = capture(donor_path, "new file");
	publish("same-root", {
		{nullptr, version.c_str(), PUBLISHER_ASSET, hogg},
		{nullptr, replacement.c_str(), PUBLISHER_LOOSE}});
	options.legacy_install = same_root.c_str();
	int scans = 0;
	options.state = &scans;
	options.progress = [](const publisher_progress *event, void *state) {
		if (!strcmp(event->phase, "legacy") && !*event->path)
			++*(int *)state;
		return 1;
	};
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(scans, 1);
	verify_archive(hogg, {0});
	EXPECT_EQ(publisher_test::read(backup), "new file");

	fs::remove_all(install / "legacy piggs");
	ASSERT_TRUE(fs::remove(install / hogg));
	fs::rename(parked, object);
	options.legacy_install = legacy_path.c_str();
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	verify_archive(hogg, {0});
}
#endif

TEST_F(LauncherInstall, PackedProviderResolvesExactVersionsAndRanges)
{
	const std::string first = capture("a", "abc");
	const std::string second = capture("b", "def");
	publish("packed", {{nullptr, first.c_str(), PUBLISHER_LOOSE},
		{nullptr, second.c_str(), PUBLISHER_LOOSE}});
	const auto packed = temporary.path / "packed";
	pack(packed, {"abc", "def"});
	const std::string packed_root = packed.u8string();
	roots[0] = packed_root.c_str();
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(install / "a"), "abc");
	EXPECT_EQ(publisher_test::read(install / "b"), "def");
}

TEST_F(LauncherInstall, PackedCorruptionDoesNotFallBackToAnotherProvider)
{
	const std::string version = capture("a", "abc");
	publish("packed", {{nullptr, version.c_str(), PUBLISHER_LOOSE}});
	const auto packed = temporary.path / "packed";
	pack(packed, {"bad"});
	const std::string packed_root = packed.u8string();
	const char *providers[] = {packed_root.c_str(), root.c_str()};
	options.repositories = providers;
	options.repository_count = 2;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_INTEGRITY)
		<< error.message;
	EXPECT_FALSE(fs::exists(install / "a"));
}

struct ParallelProgress {
	std::mutex mutex;
	std::condition_variable changed;
	std::thread::id owner;
	const char *first;
	bool packed_first = false;
	bool on_owner = true;
	bool cancel = false;
};

static int parallel_progress(const publisher_progress *progress, void *opaque)
{
	auto *state = static_cast<ParallelProgress *>(opaque);
	std::lock_guard<std::mutex> lock(state->mutex);
	state->on_owner &= std::this_thread::get_id() == state->owner;
	if (progress->phase && progress->path &&
		!strcmp(progress->phase, "pack") &&
		!strcmp(progress->path, state->first)) {
		state->packed_first = true;
		state->changed.notify_all();
		return !state->cancel;
	}
	return 1;
}

static void serve_pack_range(publisher_test::HttpServer &server,
	const fs::path &root, const std::string &path, size_t offset = 6,
	bool corrupt = false)
{
	const auto bytes = publisher_test::read(root / path.substr(1));
	const auto start = std::to_string(offset);
	const auto end = std::to_string(bytes.size() - 1);
	auto body = bytes.substr(offset);
	if (corrupt)
		body.front() ^= 1;
	server.respond(path, 206, body, "",
		"Content-Range: bytes " + start + "-" + end + "/" +
		std::to_string(bytes.size()) + "\r\n",
		"Range: bytes=" + start + "-" + end + "\r\n");
}

enum class EarlyRangeAction { release, cancel, replace_corrupt_response };

struct EarlyRangeProgress {
	publisher_test::HttpServer *server;
	const fs::path &repository;
	const std::string &path;
	size_t offset;
	EarlyRangeAction action;
	bool checked = false;
	bool received_headers = false;
};

static int check_early_range(const publisher_progress *event, void *opaque)
{
	auto *state = static_cast<EarlyRangeProgress *>(opaque);
	if (state->checked || !event->phase || !event->path ||
	    strcmp(event->phase, "verify") || strcmp(event->path, "a.bin"))
		return 1;
	state->checked = true;
	state->received_headers = state->server->wait_for_headers(state->path);
	if (state->action == EarlyRangeAction::cancel)
		return 0;
	if (state->action == EarlyRangeAction::replace_corrupt_response)
		serve_pack_range(*state->server, state->repository, state->path,
			state->offset);
	state->server->release(state->path);
	return 1;
}

TEST_F(LauncherInstall, StartsRangesDuringPreflightAndRecoversIfNeeded)
{
	const std::string loose = "retained loose asset";
	const std::string initial = "retained archive asset";
	const std::string update = "added archive asset";
	const auto retained = capture("a.bin", loose);
	const auto old = capture("b.bin", initial, PUBLISHER_ASSET);
	const auto added = capture("c.bin", update, PUBLISHER_ASSET);
	const char *archive = "piggs/assets.hogg";
	const publisher_release_entry keep{nullptr, retained.c_str(),
		PUBLISHER_LOOSE};
	const publisher_release_entry base{nullptr, old.c_str(),
		PUBLISHER_ASSET, archive};
	const publisher_release_entry patch{nullptr, added.c_str(),
		PUBLISHER_ASSET, archive};
	const auto packed = temporary.path / "packed";
	ASSERT_NO_FATAL_FAILURE(pack(packed, {loose, initial, update}));
	const std::string path = "/packs/" + std::string(64, 'a') + ".hogg";
	const size_t offset = 6 + loose.size() + initial.size();

	for (auto action : {EarlyRangeAction::release, EarlyRangeAction::cancel,
	     EarlyRangeAction::replace_corrupt_response}) {
		SCOPED_TRACE(static_cast<int>(action));
		const bool cancel = action == EarlyRangeAction::cancel;
		const bool corrupt =
			action == EarlyRangeAction::replace_corrupt_response;
		install = temporary.path /
			std::to_string(static_cast<int>(action));
		destination = install.u8string();
		options.install = destination.c_str();
		roots[0] = root.c_str();
		options.progress = nullptr;
		publish("before", {keep, base});
		ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
			<< error.message;
		const auto before = publisher_test::read(install / archive);
		const auto time = fs::last_write_time(install / "a.bin");
		fs::last_write_time(install / "a.bin",
			time - std::chrono::seconds(15));

		publish("after", {keep, base, patch});
		publisher_test::HttpServer server(packed);
		serve_pack_range(server, packed, path, offset, corrupt);
		server.gate(path, true);
		roots[0] = server.url.c_str();
			EarlyRangeProgress progress{&server, packed, path,
				offset, action};
		options.progress = check_early_range;
		options.state = &progress;
		options.jobs = 1;
		EXPECT_EQ(pl_install(&options, &result, &error),
			cancel ? PUBLISHER_CANCELLED : PUBLISHER_OK)
			<< error.message;
		EXPECT_TRUE(progress.checked);
		EXPECT_TRUE(progress.received_headers);
		EXPECT_EQ(server.requests(path), corrupt ? 2u : 1u);
		const auto stage = sidecar() / "stage";
		EXPECT_TRUE(!fs::exists(stage) || fs::is_empty(stage));
		if (cancel) {
				const auto current =
					publisher_test::read(install / archive);
				EXPECT_EQ(current, before);
			expect_pending("after", false);
			server.release(path);
			options.progress = nullptr;
			ASSERT_EQ(pl_install(&options, &result, &error),
				PUBLISHER_OK) << error.message;
			EXPECT_EQ(server.requests(path), 2u);
		}
		verify_archive(archive, {1, 2});
		EXPECT_EQ(publisher_test::read(install / "a.bin"), loose);
		EXPECT_FALSE(fs::exists(sidecar() / "transaction"));
	}
}

TEST_F(LauncherInstall, DoesNotDownloadAdoptedPayloadInBulkGap)
{
	const std::string prefetched = "early payload";
	const std::string missing = "missing donor";
	const std::string bulk = "bulk payload";
	const std::string padding = "gap";
	const auto donor = capture("b.bin", missing, PUBLISHER_ASSET);
	const auto early = capture("a.bin", prefetched, PUBLISHER_ASSET);
	capture("padding.bin", padding, PUBLISHER_ASSET);
	const auto later = capture("c.bin", bulk, PUBLISHER_ASSET);
	const char *archive = "piggs/current.hogg";
	publish("before", {{nullptr, donor.c_str(), PUBLISHER_ASSET,
		"piggs/old.hogg"}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	/* Earlier in the pack, but absent from speculative selection because
	 * the accepted inventory still claims its bytes.
	 */
	ASSERT_TRUE(fs::remove(install / "piggs/old.hogg"));
	publish("after", {{nullptr, early.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, donor.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, later.c_str(), PUBLISHER_ASSET, archive}});

	const auto packed = temporary.path / "packed";
	ASSERT_NO_FATAL_FAILURE(pack(packed, {missing, prefetched, padding,
		bulk}));
	const auto path = "/packs/" + std::string(64, 'a') + ".hogg";
	publisher_test::HttpServer server(packed);
	const size_t left = 6, middle = left + missing.size();
	const size_t right = middle + prefetched.size() + padding.size();
	const size_t total = right + bulk.size();
	auto respond = [&](size_t start, const std::string &body) {
		const auto range = std::to_string(start) + "-" +
			std::to_string(start + body.size() - 1);
		server.respond_variant(path, 206, body,
			"Content-Range: bytes " + range + "/" +
			std::to_string(total) + "\r\n",
			"Range: bytes=" + range + "\r\n");
	};
	respond(middle, prefetched);
	respond(left, missing);
	respond(right, bulk);
	options.jobs = 1;
	roots[0] = server.url.c_str();
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(server.requests(path), 3u);
	verify_archive(archive, {0, 1, 3});
}

TEST_F(LauncherInstall, RestoresSharedPayloadsFromAnotherArchiveOffline)
{
	publisher_header_recipe header{PUBLISHER_HEADER_PREFIX, 4, 0};
	const char *data = "shared bytes with header";
	const auto a = capture("a.bin", data, PUBLISHER_ASSET, &header);
	const auto b = capture("b.bin", data, PUBLISHER_ASSET, &header);
	const auto donor = capture("c.bin", data, PUBLISHER_ASSET, &header);
	publish("first", {{nullptr, a.c_str(), PUBLISHER_ASSET, "gone.hogg"},
		{nullptr, b.c_str(), PUBLISHER_ASSET, "gone.hogg"},
		{nullptr, donor.c_str(), PUBLISHER_ASSET, "keep.hogg"}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	ASSERT_TRUE(fs::remove(install / "gone.hogg"));
	options.repository_count = 0;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	verify_archive("gone.hogg", {0, 1});
	verify_archive("keep.hogg", {2});
}

TEST_F(LauncherInstall, BatchesRangesForMissingRecordedArchiveEntries)
{
	const std::string a = "retained asset", b = "first missing asset",
		c = "second missing asset";
	const auto retained = capture("a.bin", a, PUBLISHER_ASSET);
	const auto first = capture("b.bin", b, PUBLISHER_ASSET);
	const auto second = capture("c.bin", c, PUBLISHER_ASSET);
	const char *archive = "piggs/assets.hogg";
	const publisher_release_entry keep{nullptr, retained.c_str(),
		PUBLISHER_ASSET, archive};
	publish("partial", {keep});
	const auto partial = temporary.path / "partial";
	const auto partial_root = partial.u8string();
	options.install = partial_root.c_str();
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;

	options.install = destination.c_str();
	publish("complete", {keep,
		{nullptr, first.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, second.c_str(), PUBLISHER_ASSET, archive}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	ASSERT_TRUE(fs::copy_file(partial / archive, install / archive,
		fs::copy_options::overwrite_existing));

	const auto packed = temporary.path / "packed";
	ASSERT_NO_FATAL_FAILURE(pack(packed, {a, b, c}));
	publisher_test::HttpServer server(packed);
	const std::string path = "/packs/" + std::string(64, 'a') + ".hogg";
	serve_pack_range(server, packed, path, 6 + a.size());
	roots[0] = server.url.c_str();
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(server.requests(path), 1u);
	EXPECT_EQ(server.requests(), 2u);

	pl_fs *installed = nullptr;
	ASSERT_EQ(pl_fs_open(destination.c_str(), 0, &installed, &error),
		PUBLISHER_OK) << error.message;
	const pl_archive_file files[] = {
		{publisher_version_info(versions[0])},
		{publisher_version_info(versions[1])},
		{publisher_version_info(versions[2])}};
	EXPECT_EQ(pl_archive_verify(installed, archive, files, 3,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	pl_fs_close(&installed);
}

TEST_F(LauncherInstall, BatchesDamagedPayloadsAndUsesAHealthyLocalCopy)
{
	const char *archive = "piggs/assets.hogg";
	const char *donor = "piggs/other.hogg";
	const std::string a = "duplicated asset", b = "damaged archived asset";
	const std::string c = "damaged loose file", d = "missing loose file";
	const auto first = capture("a.bin", a, PUBLISHER_ASSET);
	const auto copy = capture("copy.bin", a, PUBLISHER_ASSET);
	const auto second = capture("b.bin", b, PUBLISHER_ASSET);
	const auto third = capture("c.bin", c);
	const auto fourth = capture("d.bin", d);
	publish("seed", {{nullptr, first.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, copy.c_str(), PUBLISHER_ASSET, donor},
		{nullptr, second.c_str(), PUBLISHER_ASSET, archive},
		{nullptr, third.c_str(), PUBLISHER_LOOSE, nullptr},
		{nullptr, fourth.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	ASSERT_TRUE(corrupt_archive_payload(install / archive, a.c_str()));
	ASSERT_TRUE(corrupt_archive_payload(install / archive, b.c_str()));
	publisher_test::write(install / "c.bin", "damaged");
	ASSERT_TRUE(fs::remove(install / "d.bin"));

	const auto packed = temporary.path / "packed";
	ASSERT_NO_FATAL_FAILURE(pack(packed, {a, a, b, c, d}));
	publisher_test::HttpServer server(packed);
	const std::string path = "/packs/" + std::string(64, 'a') + ".hogg";
	serve_pack_range(server, packed, path, 6 + a.size());
	roots[0] = server.url.c_str();
	options.repair = true;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(server.requests(path), 1u);
	verify_archive(archive, {0, 2});
	verify_archive(donor, {1});
	EXPECT_EQ(publisher_test::read(install / "c.bin"), c);
	EXPECT_EQ(publisher_test::read(install / "d.bin"), d);
}

TEST_F(LauncherInstall, PackedRangesOverlapAndFeedOneArchiveIncrementally)
{
	const publisher_header_recipe prefix{PUBLISHER_HEADER_PREFIX, 3, 0};
	const std::string a = "alpha payload", b = "beta payload";
	const std::string header = "xyz";
	ASSERT_FALSE(capture("data/a.bin", a, PUBLISHER_ASSET,
		&prefix).empty());
	ASSERT_FALSE(capture("data/b.bin", b, PUBLISHER_ASSET,
		&prefix).empty());
	const auto header_version = capture("header.bin", header);
	ASSERT_FALSE(header_version.empty());
	const auto *digest = publisher_version_info(versions[2])->sha256;
	ASSERT_NO_FATAL_FAILURE(opaque_header(0, digest));
	ASSERT_NO_FATAL_FAILURE(opaque_header(1, digest));
	const auto *first = publisher_version_info(versions[0]);
	const auto *second = publisher_version_info(versions[1]);
#ifdef PL_PIGGLE_SESSION
	bool a_first = strcmp(first->name, second->name) < 0;
#else
	bool a_first = strcmp(first->version, second->version) < 0;
#endif
	if (!a_first)
		std::swap(first, second);
	const auto &repeated = a_first ? a : b;
	ASSERT_FALSE(capture("data/shared.bin", repeated, PUBLISHER_ASSET,
		&prefix).empty());
	ASSERT_NO_FATAL_FAILURE(opaque_header(3, digest));
	const auto *shared = publisher_version_info(versions[3]);
	publish("parallel", {{nullptr, first->version, PUBLISHER_ASSET,
			"piggs/main.hogg"},
		{nullptr, second->version, PUBLISHER_ASSET, "piggs/main.hogg"},
		{nullptr, shared->version, PUBLISHER_ASSET,
			"piggs/shared.hogg"},
		{nullptr, header_version.c_str(), PUBLISHER_LOOSE}});
	const auto packed = temporary.path / "packed";
	ASSERT_NO_FATAL_FAILURE(pack(packed, {a, b, header, repeated},
		{a_first ? 0u : 1u, a_first ? 1u : 0u, 0u, 0u}));
	publisher_test::HttpServer server(packed, 2);
	server.respond("/catalog.bin", 200, publisher_test::gzip(
		publisher_test::read(packed / "catalog.bin")), "gzip");
	const std::string paths[] = {
		"/packs/" + std::string(64, 'a') + ".hogg",
		"/packs/" + std::string(64, 'b') + ".hogg"
	};
	for (const auto &path : paths) {
		serve_pack_range(server, packed, path);
		server.gate(path, true, std::chrono::seconds(15));
	}
	roots[0] = server.url.c_str();
	ParallelProgress progress{};
	progress.first = first->name;
	options.progress = parallel_progress;
	options.state = &progress;
	options.jobs = 2;
	auto pending = std::async(std::launch::async, [&] {
		progress.owner = std::this_thread::get_id();
		return pl_install(&options, &result, &error);
	});
	bool first_started = server.wait_for_headers(paths[0]);
	bool second_started = server.wait_for_headers(paths[1]);
	server.release(paths[0]);
	bool packed_while_downloading = false;
	if (first_started && second_started) {
		std::unique_lock<std::mutex> lock(progress.mutex);
		packed_while_downloading = progress.changed.wait_for(lock,
			std::chrono::seconds(5), [&] {
				return progress.packed_first;
			});
	}
	EXPECT_FALSE(fs::exists(install / "piggs/main.hogg"));
	server.release(paths[1]);
	ASSERT_EQ(pending.get(), PUBLISHER_OK) << error.message;
	EXPECT_TRUE(first_started);
	EXPECT_TRUE(second_started);
	EXPECT_TRUE(packed_while_downloading);
	EXPECT_TRUE(progress.on_owner);
	EXPECT_EQ(server.requests(paths[0]), 1u);
	EXPECT_EQ(server.requests(paths[1]), 1u);
	EXPECT_EQ(server.requests("/catalog.bin"), 1u);
	EXPECT_EQ(publisher_test::read(install / "header.bin"), header);

	pl_fs *installed = nullptr;
	ASSERT_EQ(pl_fs_open(destination.c_str(), 0, &installed, &error),
		PUBLISHER_OK) << error.message;
	const pl_archive_file expected[] = {
		{first}, {second}};
	EXPECT_EQ(pl_archive_verify(installed, "piggs/main.hogg", expected, 2,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	const pl_archive_file alias[] = {{shared}};
	EXPECT_EQ(pl_archive_verify(installed, "piggs/shared.hogg", alias, 1,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	pl_fs_close(&installed);

	options.progress = nullptr;
	options.state = nullptr;
	const size_t requests = server.requests();
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(server.requests(), requests);

	publisher_test::HttpServer serial(packed, 2);
	for (const auto &path : paths) {
		serve_pack_range(serial, packed, path);
		serial.gate(path, true);
	}
	roots[0] = serial.url.c_str();
	const auto serial_root = temporary.path / "serial";
	const auto serial_path = serial_root.u8string();
	options.install = serial_path.c_str();
	options.jobs = 1;
	auto serial_pending = std::async(std::launch::async, [&] {
		return pl_install(&options, &result, &error);
	});
	const auto check_delay = std::chrono::milliseconds(250);
	size_t active = serial.wait_for_headers(paths[0],
		std::chrono::seconds(2)) ? 0 : 1;
	EXPECT_TRUE(serial.wait_for_headers(paths[active], check_delay));
	EXPECT_FALSE(serial.wait_for_headers(paths[1 - active], check_delay));
	serial.release(paths[0]);
	serial.release(paths[1]);
	ASSERT_EQ(serial_pending.get(), PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_test::read(serial_root / "header.bin"), header);
	ASSERT_EQ(pl_fs_open(serial_path.c_str(), 0, &installed, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(pl_archive_verify(installed, "piggs/main.hogg", expected, 2,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(pl_archive_verify(installed, "piggs/shared.hogg", alias, 1,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	pl_fs_close(&installed);
}

TEST(ArchiveSpace, LogsShortfallAndAllowsExactFit)
{
	publisher_diagnostic event{};
	auto old = publisher_set_thread_logger({
		[](const publisher_diagnostic *e, void *state) {
			*(publisher_diagnostic *)state = *e;
		}, &event});
	EXPECT_EQ(pl_check_archive_space("game.hogg", 5, 7, 3, 15, false,
		nullptr), PUBLISHER_OK);
	EXPECT_EQ(event.reason, nullptr);
	EXPECT_EQ(pl_check_archive_space("game.hogg", 5, 7, 3, 14, true,
		nullptr), PUBLISHER_CAPACITY);
	EXPECT_STREQ(event.reason, "insufficient_space");
	EXPECT_STREQ(event.level, "warning");
	EXPECT_EQ(event.required_bytes, 15u);
	EXPECT_EQ(event.available_bytes, 14u);
	EXPECT_EQ(pl_check_archive_space("game.hogg", UINT64_MAX, 1, 0,
		UINT64_MAX, false, nullptr), PUBLISHER_CAPACITY);
	EXPECT_STREQ(event.level, "error");
	EXPECT_EQ(event.required_bytes, UINT64_MAX);
	publisher_set_thread_logger(old);
}

TEST_F(LauncherInstall, OrderedLooseProviderDefersLowerPackedRange)
{
	const std::string present = "available in the first provider";
	const std::string missing = "available in the packed provider only";
	const auto a = capture("a.bin", present), b = capture("b.bin", missing);
	publish("mixed", {{nullptr, a.c_str(), PUBLISHER_LOOSE},
		{nullptr, b.c_str(), PUBLISHER_LOOSE}});
	const auto packed = temporary.path / "packed";
	ASSERT_NO_FATAL_FAILURE(pack(packed, {present, missing}));
	const auto *absent = publisher_version_info(versions[1]);
	ASSERT_TRUE(fs::remove(repository / "objects" / absent->sha256));
	publisher_test::HttpServer earlier(repository, 2), later(packed);
	const std::string path = "/packs/" + std::string(64, 'a') + ".hogg";
	serve_pack_range(later, packed, path, 6 + present.size());
	const char *providers[] = {earlier.url.c_str(), later.url.c_str()};
	options.repositories = providers;
	options.repository_count = 2;
	options.jobs = 4;
	struct Trace {
		std::thread::id caller = std::this_thread::get_id();
		bool object_miss = false;
		bool completed = false;
	} trace;
	auto old = publisher_set_thread_logger({
		[](const publisher_diagnostic *e, void *state) {
			auto *trace = static_cast<Trace *>(state);
			EXPECT_EQ(trace->caller, std::this_thread::get_id());
			if (e->http_status == 404 &&
			    strstr(e->location, "/objects/")) {
				EXPECT_STREQ(e->level, "debug");
				trace->object_miss = true;
			}
			if (!strcmp(e->reason, "completed"))
				trace->completed = true;
		}, &trace});
	auto status = pl_install(&options, &result, &error);
	publisher_set_thread_logger(old);
	ASSERT_EQ(status, PUBLISHER_OK) << error.message;
	EXPECT_TRUE(trace.object_miss);
	EXPECT_TRUE(trace.completed);
	EXPECT_EQ(publisher_test::read(install / "a.bin"), present);
	EXPECT_EQ(publisher_test::read(install / "b.bin"), missing);
	EXPECT_EQ(earlier.requests(std::string("/objects/") + absent->sha256),
		1u);
	EXPECT_EQ(later.requests("/catalog.bin"), 1u);
	EXPECT_EQ(later.requests(path), 1u);
	EXPECT_EQ(later.requests(), 2u);
}

#ifdef PL_PIGGLE_SESSION
TEST_F(LauncherInstall, ResumesCompletedArchiveEntriesAfterPackCancellation)
{
	const auto a = capture("a.bin", "first payload", PUBLISHER_ASSET);
	const auto b = capture("b.bin", "second payload", PUBLISHER_ASSET);
	publish("both", {{nullptr, a.c_str(), PUBLISHER_ASSET, "a.hogg"},
		{nullptr, b.c_str(), PUBLISHER_ASSET, "b.hogg"}});
	InstallInterruption stop;
	stop.phase = "pack";
	stop.path = "b.bin";
	options.jobs = 1;
	options.progress = interrupt_install;
	options.state = &stop;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	ASSERT_TRUE(stop.triggered);

	const auto *first = publisher_version_info(versions.front());
	ASSERT_TRUE(fs::remove(repository / "objects" / first->sha256));
	options.progress = nullptr;
	options.state = nullptr;
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	verify_archive("a.hogg", {0});
	verify_archive("b.hogg", {1});
}
#endif

TEST_F(LauncherInstall, PackingCancellationUsesCallerAndKeepsReadyInstall)
{
	const auto first = capture("game.exe", "original executable");
	publish("first", {{nullptr, first.c_str(), PUBLISHER_LOOSE}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	const auto next = capture("game.exe", "updated executable");
	const auto asset = capture("data/asset.bin", "archived asset",
		PUBLISHER_ASSET);
	publish("second", {{nullptr, next.c_str(), PUBLISHER_LOOSE},
		{nullptr, asset.c_str(), PUBLISHER_ASSET,
			"piggs/assets.hogg"}});
	ParallelProgress progress{};
	progress.owner = std::this_thread::get_id();
	progress.first = "data/asset.bin";
	progress.cancel = true;
	options.progress = parallel_progress;
	options.state = &progress;
	options.jobs = 4;
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CANCELLED)
		<< error.message;
	EXPECT_TRUE(progress.packed_first);
	EXPECT_TRUE(progress.on_owner);
	EXPECT_FALSE(fs::exists(install / "piggs/assets.hogg"));
	EXPECT_EQ(publisher_test::read(install / "game.exe"),
		"original executable");
	auto saved = inventory();
	EXPECT_EQ(saved.incomplete, 0);
	pl_inventory_free(&saved);
}

#ifndef _WIN32
TEST_F(LauncherInstall, ReplacedReuseSourceAbortsBeforeActivation)
{
	const auto a = capture("a.bin", "first archived file", PUBLISHER_ASSET);
	const auto b = capture("b.bin", "second archived file",
		PUBLISHER_ASSET);
	const char *archive_path = "piggs/assets.hogg";
	publish("first", {{nullptr, a.c_str(), PUBLISHER_ASSET, archive_path},
		{nullptr, b.c_str(), PUBLISHER_ASSET, archive_path}});
	ASSERT_EQ(pl_install(&options, &result, &error), PUBLISHER_OK)
		<< error.message;
	const auto state_path = sidecar() / "state.json";
	const auto prior_state = publisher_test::read(state_path);
	struct replacement {
		fs::path source;
		fs::path original;
		std::error_code error;
		bool triggered;
	} mutation{install / archive_path, temporary.path / "original.hogg",
		{}, false};
	const auto prior_bytes = publisher_test::read(mutation.source);
	publish("second", {{nullptr, a.c_str(), PUBLISHER_LOOSE, nullptr},
		{nullptr, b.c_str(), PUBLISHER_LOOSE, nullptr}});
	options.jobs = 1;
	options.state = &mutation;
	options.progress = [](const publisher_progress *event, void *state) {
		auto *change = static_cast<replacement *>(state);
		if (!change->triggered && event->phase && event->path &&
			!strcmp(event->phase, "copy") &&
			!strcmp(event->path, "a.bin")) {
			change->triggered = true;
			fs::rename(change->source, change->original,
				change->error);
			if (!change->error)
				fs::copy_file(change->original, change->source,
					change->error);
		}
		return 1;
	};
	EXPECT_EQ(pl_install(&options, &result, &error), PUBLISHER_CONFLICT)
		<< error.message;
	ASSERT_TRUE(mutation.triggered);
	ASSERT_FALSE(mutation.error) << mutation.error.message();
	EXPECT_FALSE(fs::exists(install / "a.bin"));
	EXPECT_FALSE(fs::exists(install / "b.bin"));
	EXPECT_EQ(publisher_test::read(mutation.source), prior_bytes);
	EXPECT_EQ(publisher_test::read(accepted_state_path()), prior_state);
}
#endif

int main(int argc, char **argv)
{
	testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}
