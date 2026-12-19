#include "../support.hpp"
#include "../../cli/log.h"
#include "../../launcher/catalog.h"
#include "../../launcher/internal.h"
#include "../../launcher/pool.h"
#include "../../src/internal.h"
#include "../../src/low_level.hpp"
#include <gtest/gtest.h>
#include <chrono>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <future>

namespace {

TEST(LauncherLogging, EmitsOnlyErrorsToStderrWithoutAFile)
{
	const char *configured = getenv("PUBLISHER_LOG");
	std::string saved = configured ? configured : "";
#ifdef _WIN32
	_putenv_s("PUBLISHER_LOG", "");
#else
	unsetenv("PUBLISHER_LOG");
#endif
	auto previous = publisher_set_thread_logger({});
	int boundaries = 0;
	cli_log_output output = {[](void *state) {
		++*(int *)state;
	}, &boundaries};
	testing::internal::CaptureStderr();
	cli_enable_logging(&output);
	px_log("debug", "example", "expected_miss", PUBLISHER_NOT_FOUND);
	px_log("error", "example", "permission_denied", PUBLISHER_IO,
		"test-path", "errno", EACCES);
	cli_enable_logging();
	px_log("error", "example", "timeout", PUBLISHER_NETWORK,
		"https://example.invalid", "curl", 28);
	auto captured = testing::internal::GetCapturedStderr();
	publisher_set_thread_logger(previous);
#ifdef _WIN32
	_putenv_s("PUBLISHER_LOG", saved.c_str());
#else
	if (!saved.empty())
		setenv("PUBLISHER_LOG", saved.c_str(), 1);
#endif
	EXPECT_EQ(boundaries, 1);
	EXPECT_NE(captured.find("\"reason\":\"permission_denied\""),
		std::string::npos);
	EXPECT_NE(captured.find("\"reason\":\"timeout\""), std::string::npos);
	EXPECT_EQ(captured.find("expected_miss"), std::string::npos);
}

TEST(LauncherPool, KeepsBorrowedProgressPathStableDuringCallback)
{
	struct Probe {
		std::string first_path = std::string(4096, 'a');
		std::string second_path = "other/path";
		std::promise<void> first_delivered;
		std::promise<void> second_reported;
		unsigned count = 0;
	} probe;
	pl_pool *pool = nullptr;
	publisher_error error{};
	ASSERT_EQ(pl_pool_open(1, &pool, &error), PUBLISHER_OK)
		<< error.message;
	pl_pool_submit(pool, 0, [](void *opaque, publisher_progress_fn report,
		void *state, publisher_error *) {
		auto *probe = static_cast<Probe *>(opaque);
		const publisher_progress first = {
			"pack", probe->first_path.c_str(), 1, 2};
		if (!report(&first, state) ||
		    probe->first_delivered.get_future().wait_for(
			    std::chrono::seconds(5)) !=
			    std::future_status::ready)
			return PUBLISHER_CANCELLED;
		const publisher_progress second = {
			"pack", probe->second_path.c_str(), 2, 2};
		const bool proceed = report(&second, state);
		probe->second_reported.set_value();
		return proceed ? PUBLISHER_OK : PUBLISHER_CANCELLED;
	}, &probe);
	publisher_progress_fn inspect = [](const publisher_progress *event,
		void *opaque) {
		auto *probe = static_cast<Probe *>(opaque);
		if (strcmp(event->phase, "pack"))
			return 1;
		++probe->count;
		if (event->completed == 1) {
			probe->first_delivered.set_value();
			auto next = probe->second_reported.get_future();
			EXPECT_EQ(next.wait_for(std::chrono::seconds(5)),
				std::future_status::ready);
			EXPECT_STREQ(event->path, probe->first_path.c_str());
		} else if (event->completed == 2) {
			EXPECT_STREQ(event->path, probe->second_path.c_str());
		} else {
			EXPECT_EQ(event->path, nullptr);
		}
		return 1;
	};
	pl_job_result result{};
	EXPECT_EQ(pl_pool_wait(pool, inspect, &probe, &result, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(result.status, PUBLISHER_OK);
	pl_pool_submit(pool, 0, [](void *, publisher_progress_fn report,
		void *state, publisher_error *) {
		const publisher_progress event = {"pack", nullptr, 3, 3};
		return report(&event, state) ? PUBLISHER_OK :
			PUBLISHER_CANCELLED;
	}, nullptr);
	EXPECT_EQ(pl_pool_wait(pool, inspect, &probe, &result, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(result.status, PUBLISHER_OK);
	EXPECT_EQ(probe.count, 3u);
	pl_pool_close(&pool);
}

TEST(LauncherHttp, NegotiatesGzipOnlyForMetadata)
{
	publisher_test::TemporaryDirectory temporary;
	publisher_test::HttpServer server(temporary.path);
	const std::string channel = "{\"release\":\"test\"}\n";
	const std::string gzip_header = "\r\nAccept-Encoding: gzip\r\n";
	const std::string compressed = publisher_test::gzip(channel);
	server.respond("/channel", 200, compressed, "gzip", "", gzip_header);
	server.respond("/catalog.bin", 200, compressed, "gzip", "",
		gzip_header);
	publisher_buffer *bytes = nullptr;
	publisher_error error{};
	const std::string url = server.url + "/channel";
	ASSERT_EQ(px_read_document(url.c_str(), channel.size(), nullptr,
		nullptr, &bytes, &error), PUBLISHER_OK) << error.message;
	const auto *data = static_cast<const char *>(
		publisher_buffer_data(bytes));
	EXPECT_EQ(std::string(data, publisher_buffer_size(bytes)), channel);
	publisher_buffer_free(&bytes);
	EXPECT_EQ(px_read_location(server.url.c_str(), "catalog.bin",
		channel.size() - 1, nullptr, nullptr, &bytes, &error),
		PUBLISHER_INTEGRITY);
	ASSERT_EQ(px_read_location(server.url.c_str(), "catalog.bin",
		channel.size(), nullptr, nullptr, &bytes, &error),
		PUBLISHER_OK) << error.message;
	publisher_buffer_free(&bytes);

	for (const auto *path : {"/objects/loose", "/name"}) {
		server.respond(path, 400, "unexpected encoding", "", "",
			"\r\nAccept-Encoding:");
		server.respond_variant(path, 200, "plain", "", "");
	}
	FILE *file = tmpfile();
	ASSERT_NE(file, nullptr);
	EXPECT_EQ(px_fetch_stream(server.url.c_str(), "objects/loose", file,
		5, 5, nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	fclose(file);
	const std::string name_url = server.url + "/name";
	EXPECT_EQ(pl_read_display_name(name_url.c_str(), nullptr, nullptr,
		&bytes, &error), PUBLISHER_OK) << error.message;
	publisher_buffer_free(&bytes);
}

TEST(LauncherRange, RequiresExactIdentityPartialResponse)
{
	publisher_test::TemporaryDirectory temporary;
	publisher_test::HttpServer server(temporary.path);
	const char *path = "packs/archive.hogg";
	const std::string request = "\r\nRange: bytes=2-4\r\n";
	const std::string content = "Content-Range: bytes 2-4/9\r\n";
	FILE *output = tmpfile();
	ASSERT_NE(output, nullptr);
	publisher_error error{};
	auto fetch = [&] {
		return px_fetch_range(server.url.c_str(), path, output, 2, 3,
			9, nullptr, nullptr, &error);
	};
	server.respond("/packs/archive.hogg", 206, "abc", "", content,
		request);
	EXPECT_EQ(fetch(), PUBLISHER_OK) << error.message;
	rewind(output);
	char bytes[3]{};
	EXPECT_EQ(fread(bytes, 1, sizeof(bytes), output), sizeof(bytes));
	EXPECT_EQ(std::string(bytes, sizeof(bytes)), "abc");
	rewind(output);
	server.respond("/packs/archive.hogg", 206, "abc", "", content,
		"\r\nAccept-Encoding: identity\r\n");
	EXPECT_EQ(fetch(), PUBLISHER_OK) << error.message;
	server.respond("/packs/archive.hogg", 200, "abc", "", "", request);
	EXPECT_EQ(fetch(), PUBLISHER_INTEGRITY);
	server.respond("/packs/archive.hogg", 206, "abc", "",
		"Content-Range: bytes 3-5/9\r\n", request);
	EXPECT_EQ(fetch(), PUBLISHER_INTEGRITY);
	server.respond("/packs/archive.hogg", 206, "abc", "gzip", content);
	EXPECT_EQ(fetch(), PUBLISHER_INTEGRITY);
	server.respond("/packs/archive.hogg", 206, "ab", "", content);
	EXPECT_EQ(fetch(), PUBLISHER_INTEGRITY);
	server.respond("/packs/archive.hogg", 404, "missing", "");
	EXPECT_EQ(fetch(), PUBLISHER_NOT_FOUND);
	fclose(output);
}

TEST(LauncherFilesystemConstruction, CreatesAndRetainsDirectory)
{
	publisher_test::TemporaryDirectory temporary;
	std::string path = (temporary.path / "retained").u8string();
	pl_fs *root = nullptr;
	publisher_error error{};
	EXPECT_EQ(pl_fs_open(path.c_str(), 1, &root, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_NE(root, nullptr);
	pl_fs_close(&root);
	EXPECT_EQ(root, nullptr);
}

class LauncherFilesystem : public testing::Test {
protected:
	publisher_test::TemporaryDirectory temporary;
	pl_fs *root = nullptr;
	publisher_error error{};

	void SetUp() override
	{
		ASSERT_EQ(pl_fs_open(temporary.path.u8string().c_str(), 0,
			&root, &error), PUBLISHER_OK) << error.message;
	}

	void TearDown() override
	{
		pl_fs_close(&root);
	}

	void put(const char *path, const std::string &data)
	{
		FILE *file = nullptr;
		ASSERT_EQ(pl_fs_write(root, path, 1, &file, &error),
			PUBLISHER_OK) << error.message;
		ASSERT_NE(file, nullptr);
		EXPECT_EQ(fwrite(data.data(), 1, data.size(), file),
			data.size());
		EXPECT_EQ(pl_file_flush(file, &error), PUBLISHER_OK)
			<< error.message;
		EXPECT_EQ(fclose(file), 0);
	}
};

TEST_F(LauncherFilesystem, ReportsMissingFilesWithoutOpeningThem)
{
	int kind = -1;
	uint64_t size = 123;
	EXPECT_EQ(pl_fs_stat(root, "missing/child", &kind, &size, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(kind, 0);
	EXPECT_EQ(size, 0u);
	FILE *file = nullptr;
	EXPECT_EQ(pl_fs_read(root, "missing/child", &file, &error),
		PUBLISHER_NOT_FOUND);
	EXPECT_EQ(file, nullptr);
}

TEST_F(LauncherFilesystem, ReservedUpdateRejectsWrongFileIdentity)
{
	put("file", "private payload");
	FILE *file = nullptr;
	uint64_t length = 0;
	EXPECT_EQ(pl_fs_update(root, "file", "file:unrelated", &file,
		&length, &error), PUBLISHER_CONFLICT);
	EXPECT_EQ(file, nullptr);
	EXPECT_EQ(length, 0u);
	EXPECT_EQ(publisher_test::read(temporary.path / "file"),
		"private payload");
}

TEST_F(LauncherFilesystem, ReadsAndPublishesBinaryFiles)
{
	ASSERT_EQ(pl_fs_mkdirs(root, "nested/other", &error), PUBLISHER_OK)
		<< error.message;
	std::string data("binary\0payload", 14);
	put("nested/source", data);
	put("nested/other/dest", "old");
	EXPECT_EQ(pl_fs_move(root, "nested/source", root,
		"nested/other/dest", &error), PUBLISHER_CONFLICT);
	EXPECT_EQ(publisher_test::read(temporary.path / "nested/source"),
		data);
	ASSERT_EQ(pl_fs_replace(root, "nested/source", root,
		"nested/other/dest", &error), PUBLISHER_OK) << error.message;
	FILE *file = nullptr;
	ASSERT_EQ(pl_fs_read(root, "nested/other/dest", &file, &error),
		PUBLISHER_OK) << error.message;
	char bytes[32] = {};
	EXPECT_EQ(fread(bytes, 1, sizeof(bytes), file), data.size());
	EXPECT_EQ(std::string(bytes, data.size()), data);
	EXPECT_EQ(fclose(file), 0);
	ASSERT_EQ(pl_fs_move(root, "nested/other/dest", root,
		"nested/final", &error), PUBLISHER_OK) << error.message;
	EXPECT_FALSE(publisher_test::fs::exists(
		temporary.path / "nested/other/dest"));
	EXPECT_EQ(publisher_test::read(temporary.path / "nested/final"),
		data);
}

TEST_F(LauncherFilesystem, RejectsUnsafeRelativePaths)
{
	const char *paths[] = {"/absolute", "../escape", "nested/../escape",
		"./escape", "nested//escape", "nested\\escape", "x:y",
		".launcher", ".Launcher/state.json"};
	for (const char *path : paths) {
		FILE *file = nullptr;
		EXPECT_EQ(pl_fs_read(root, path, &file, &error),
			PUBLISHER_INVALID) << path;
		EXPECT_EQ(file, nullptr);
	}
}

TEST_F(LauncherFilesystem, LockExcludesIndependentHandles)
{
	pl_fs *second = nullptr;
	ASSERT_EQ(pl_fs_open(temporary.path.u8string().c_str(), 0,
		&second, &error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(pl_fs_lock(root, &error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(pl_fs_lock(second, &error), PUBLISHER_BUSY)
		<< error.message;
	pl_fs_close(&root);
	EXPECT_EQ(pl_fs_lock(second, &error), PUBLISHER_OK) << error.message;
	pl_fs_close(&second);
}

TEST_F(LauncherFilesystem, PinsParentsAndDistinguishesDirectories)
{
	ASSERT_EQ(pl_fs_mkdirs(root, "nested/empty", &error), PUBLISHER_OK)
		<< error.message;
	int empty = 0;
	EXPECT_EQ(pl_fs_empty(root, "nested/empty", &empty, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(empty, 1);
	pl_fs *parent = nullptr;
	char *absolute = nullptr;
	ASSERT_EQ(pl_fs_pin(root, "nested/empty/file", 0, &parent,
		&absolute, &error), PUBLISHER_OK) << error.message;
	ASSERT_NE(absolute, nullptr);
	EXPECT_NE(strstr(absolute, "nested/empty/file"), nullptr);
	EXPECT_EQ(pl_fs_validate(parent, &error), PUBLISHER_OK)
		<< error.message;
	pl_fs_close(&parent);
	free(absolute);
	absolute = nullptr;
	EXPECT_EQ(pl_fs_pin(root, "nested/empty", 0, &parent,
		&absolute, &error), PUBLISHER_CONFLICT);
	EXPECT_EQ(parent, nullptr);
	EXPECT_EQ(absolute, nullptr);
	EXPECT_EQ(pl_fs_remove(root, "nested/empty", 0, &error),
		PUBLISHER_CONFLICT);
	EXPECT_EQ(pl_fs_remove(root, "nested/empty", 1, &error),
		PUBLISHER_OK) << error.message;
}

TEST_F(LauncherFilesystem, SingleCreationDistinguishesExistingDirectories)
{
	publisher_test::fs::create_directory(temporary.path / "unmanaged");
	int created = -1;
	EXPECT_EQ(pl_fs_mkdir(root, "unmanaged", &created, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(created, 0);
	EXPECT_EQ(pl_fs_mkdir(root, "created", &created, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(created, 1);
	EXPECT_EQ(pl_fs_mkdir(root, "created", &created, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(created, 0);
	put("file", "retained");
	EXPECT_EQ(pl_fs_mkdir(root, "file", &created, &error),
		PUBLISHER_CONFLICT);
	EXPECT_EQ(created, 0);
	EXPECT_EQ(pl_fs_mkdir(root, "missing/child", &created, &error),
		PUBLISHER_NOT_FOUND);
	EXPECT_EQ(created, 0);
	EXPECT_FALSE(publisher_test::fs::exists(temporary.path / "missing"));
}

#ifndef _WIN32
TEST_F(LauncherFilesystem, RejectsSymlinkFilesAndAncestors)
{
	publisher_test::TemporaryDirectory outside;
	publisher_test::write(outside.path / "file", "outside");
	publisher_test::fs::create_directory_symlink(outside.path,
		temporary.path / "link");
	publisher_test::fs::create_symlink(outside.path / "file",
		temporary.path / "file");
	FILE *file = nullptr;
	EXPECT_EQ(pl_fs_read(root, "link/file", &file, &error),
		PUBLISHER_CONFLICT);
	EXPECT_EQ(pl_fs_write(root, "file", 0, &file, &error),
		PUBLISHER_CONFLICT);
	EXPECT_EQ(pl_fs_remove(root, "file", 0, &error), PUBLISHER_CONFLICT);
	EXPECT_EQ(publisher_test::read(outside.path / "file"), "outside");
	pl_fs *linked = nullptr;
	EXPECT_EQ(pl_fs_open((temporary.path / "link").u8string().c_str(),
		0, &linked, &error), PUBLISHER_CONFLICT);
	EXPECT_EQ(linked, nullptr);
}

TEST_F(LauncherFilesystem, DetectsSubstitutedRoot)
{
	std::string moved = temporary.path.u8string() + "-moved";
	publisher_test::fs::rename(temporary.path, moved);
	publisher_test::fs::create_directory(temporary.path);
	EXPECT_EQ(pl_fs_validate(root, &error), PUBLISHER_CONFLICT);
	pl_fs_close(&root);
	publisher_test::fs::remove_all(moved);
}
#endif

} /* namespace */
