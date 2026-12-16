#include "../../launcher/archive_layout.h"
#include "../../launcher/internal.h"
#include "../../src/internal.h"
#include <gtest/gtest.h>
#include <mbedtls/md5.h>
#include <zlib-ng.h>
#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string.h>
#include <thread>
#include <vector>

static std::string sha256(const std::string &bytes)
{
	char digest[65];
	EXPECT_EQ(px_hash(bytes.data(), bytes.size(), digest, nullptr),
		PUBLISHER_OK);
	return digest;
}

static std::string md5(const std::string &bytes)
{
	unsigned char digest[16];
	EXPECT_EQ(mbedtls_md5((const unsigned char *)bytes.data(),
		bytes.size(), digest), 0);
	char text[33];
	for (size_t i = 0; i < sizeof(digest); ++i)
		snprintf(text + i * 2, 3, "%02x", digest[i]);
	return text;
}

struct ArchiveItem {
	std::string name;
	std::string stored;
	std::string header;
	std::string sha;
	std::string logical_md5;
	std::string logical_sha;
	std::string header_sha;
	publisher_file_info info{};

	ArchiveItem(const char *path, const std::string &logical,
		bool compressed = false, const std::string &prefix = "")
		: name(path), stored(logical), header(prefix),
		  logical_md5(md5(logical)), logical_sha(sha256(logical)),
		  header_sha(sha256(prefix))
	{
		if (compressed) {
			stored.resize(zng_compressBound(logical.size()));
			size_t size = stored.size();
			EXPECT_EQ(zng_compress2((unsigned char *)stored.data(),
				&size, (const unsigned char *)logical.data(),
				logical.size(), 6), Z_OK);
			stored.resize(size);
		}
		sha = sha256(stored);
		info.name = name.c_str();
		info.encoding = compressed ? PUBLISHER_ZLIB : PUBLISHER_RAW;
		info.size = logical.size();
		info.stored_size = stored.size();
		info.sha256 = sha.c_str();
		info.logical_md5 = logical_md5.c_str();
		info.logical_sha256 = logical_sha.c_str();
		info.header_size = header.size();
		info.header_sha256 = header.empty() ? nullptr :
			header_sha.c_str();
		info.header_recipe.mode = header.empty() ?
			PUBLISHER_HEADER_NONE : PUBLISHER_HEADER_PREFIX;
		info.header_recipe.prefix_size = header.size();
	}
};

static FILE *bytes_file(const std::string &bytes)
{
	FILE *file = tmpfile();
	EXPECT_NE(file, nullptr);
	if (file) {
		EXPECT_EQ(fwrite(bytes.data(), 1, bytes.size(), file),
			bytes.size());
		rewind(file);
	}
	return file;
}

static std::string read_file(FILE *file)
{
	std::string result;
	char bytes[4096];
	while (size_t count = fread(bytes, 1, sizeof(bytes), file))
		result.append(bytes, count);
	return result;
}

class LauncherArchive : public testing::Test {
protected:
	void SetUp() override
	{
		auto id = std::chrono::steady_clock::now()
			.time_since_epoch().count();
		root = std::filesystem::temp_directory_path() /
			("publisher-archive-" + std::to_string(id));
		ASSERT_EQ(pl_fs_open(root.u8string().c_str(), 1, &fs,
			&error), PUBLISHER_OK) << error.message;
	}

	void TearDown() override
	{
		pl_fs_close(&fs);
		std::error_code ignored;
		std::filesystem::remove_all(root, ignored);
	}

	static publisher_status acquire(const pl_archive_file *file,
		FILE **payload, FILE **header, void *state,
		publisher_error *)
	{
		ArchiveItem *item = (ArchiveItem *)state;
		EXPECT_STREQ(file->info->name, item->info.name);
		*payload = bytes_file(item->stored);
		*header = item->header.empty() ? nullptr :
			bytes_file(item->header);
		return *payload ? PUBLISHER_OK : PUBLISHER_IO;
	}

	publisher_status build(const char *path, ArchiveItem &item)
	{
		const pl_archive_file files[] = {{&item.info}};
		return pl_archive_build(fs, path, files, 1, acquire, &item,
			nullptr, nullptr, &error);
	}

	std::filesystem::path root;
	pl_fs *fs = nullptr;
	publisher_error error{};
};

TEST_F(LauncherArchive, CreatesAndVerifiesEmptyArchive)
{
	ASSERT_EQ(pl_archive_build(fs, "piggs/empty.hogg", nullptr, 0,
		nullptr, nullptr, nullptr, nullptr, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_GT(std::filesystem::file_size(root / "piggs/empty.hogg"), 0u);
	EXPECT_EQ(pl_archive_verify(fs, "piggs/empty.hogg", nullptr, 0,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
}

TEST_F(LauncherArchive, AppendsPrivateArchivesInSeparateBatches)
{
	ArchiveItem first("first.bin", std::string(5000, 'a'), true, "header");
	ArchiveItem second("second.bin", "uncompressed data");
	const pl_archive_file files[] = {{&first.info},
		{&second.info}};
	pl_archive_stage *left = nullptr, *right = nullptr;
	ASSERT_EQ(pl_archive_stage_begin(fs, "left.hogg", 2, &left, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_EQ(pl_archive_stage_append(left, files, acquire, &first,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(pl_archive_stage_begin(fs, "right.hogg", 1, &right, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_EQ(pl_archive_stage_append(right, files + 1, acquire, &second,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	EXPECT_FALSE(std::filesystem::exists(root / "left.hogg"));
	EXPECT_FALSE(std::filesystem::exists(root / "right.hogg"));
	ASSERT_EQ(pl_archive_stage_finish(&right, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(right, nullptr);
	EXPECT_FALSE(std::filesystem::exists(root / "left.hogg"));
	ASSERT_EQ(pl_archive_stage_append(left, files + 1, acquire, &second,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(pl_archive_stage_finish(&left, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(left, nullptr);
	EXPECT_EQ(pl_archive_verify(fs, "left.hogg", files, 2, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(pl_archive_verify(fs, "right.hogg", files + 1, 1, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
}

TEST_F(LauncherArchive, IncompleteStageAndAbortDiscardPrivateOutput)
{
	ArchiveItem item("file.bin", "payload");
	const pl_archive_file file = {&item.info};
	pl_archive_stage *stage = nullptr;
	ASSERT_EQ(pl_archive_stage_begin(fs, "partial.hogg", 2, &stage, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_EQ(pl_archive_stage_append(stage, &file, acquire, &item,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(pl_archive_stage_finish(&stage, &error), PUBLISHER_INVALID);
	EXPECT_EQ(stage, nullptr);
	EXPECT_FALSE(std::filesystem::exists(root / "partial.hogg"));
	ASSERT_EQ(pl_archive_stage_begin(fs, "abort.hogg", 1, &stage, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_EQ(pl_archive_stage_append(stage, &file, acquire, &item,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	pl_archive_stage_abort(&stage);
	EXPECT_EQ(stage, nullptr);
	EXPECT_FALSE(std::filesystem::exists(root / "abort.hogg"));
}

TEST_F(LauncherArchive, PreservesCompressedPayloadAndOpaqueHeader)
{
	ArchiveItem item("data/test.bin", std::string(5000, 'x'), true,
		"opaque header unrelated to payload");
	ASSERT_EQ(build("piggs/source.hogg", item), PUBLISHER_OK)
		<< error.message;
	const pl_archive_file files[] = {{&item.info}};
	ASSERT_EQ(pl_archive_verify(fs, "piggs/source.hogg", files, 1,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	FILE *payload = nullptr, *header = nullptr;
	ASSERT_EQ(pl_archive_extract(fs, "piggs/source.hogg", &item.info,
		&payload, &header, nullptr, nullptr, &error), PUBLISHER_OK)
		<< error.message;
	ASSERT_NE(payload, nullptr);
	ASSERT_NE(header, nullptr);
	EXPECT_EQ(read_file(payload), item.stored);
	EXPECT_EQ(read_file(header), item.header);
	fclose(payload);
	fclose(header);
}

TEST_F(LauncherArchive, VerifiesStoredDigestAndCompressedStreamBoundary)
{
	ArchiveItem item("file.bin", std::string(PX_CHUNK_SIZE + 1, 'a'),
		true);
	ASSERT_EQ(build("compressed.hogg", item), PUBLISHER_OK)
		<< error.message;
	const pl_archive_file files[] = {{&item.info}};
	ASSERT_EQ(pl_archive_verify(fs, "compressed.hogg", files, 1, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	const std::string wrong = sha256("wrong stored digest");
	item.info.sha256 = wrong.c_str();
	EXPECT_EQ(pl_archive_verify(fs, "compressed.hogg", files, 1, nullptr,
		nullptr, &error), PUBLISHER_INTEGRITY);

	item.stored += "trailing bytes";
	item.sha = sha256(item.stored);
	item.info.sha256 = item.sha.c_str();
	item.info.stored_size = item.stored.size();
	ASSERT_EQ(build("trailing.hogg", item), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(pl_archive_verify(fs, "trailing.hogg", files, 1, nullptr,
		nullptr, &error), PUBLISHER_INTEGRITY);
}

TEST_F(LauncherArchive, KeepsUncachedTextureHeaderEmpty)
{
	ArchiveItem item("data/test.texture", std::string(100, '\0'));
	ASSERT_EQ(build("raw.hogg", item), PUBLISHER_OK) << error.message;
	FILE *payload = nullptr, *header = nullptr;
	ASSERT_EQ(pl_archive_extract(fs, "raw.hogg", &item.info, &payload,
		&header, nullptr, nullptr, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(read_file(payload), item.stored);
	EXPECT_EQ(header, nullptr);
	fclose(payload);
}

TEST_F(LauncherArchive, RejectsUnexpectedArchiveMember)
{
	ArchiveItem item("file.bin", "abc");
	ASSERT_EQ(build("extra.hogg", item), PUBLISHER_OK) << error.message;
	EXPECT_EQ(pl_archive_verify(fs, "extra.hogg", nullptr, 0, nullptr,
		nullptr, &error), PUBLISHER_INTEGRITY);
}

TEST_F(LauncherArchive, HiddenDuplicateMakesArchiveIneligibleForInPlaceEdits)
{
	ArchiveItem item("file.bin", "duplicate payload");
	const char *name = "duplicate.hogg";
	ASSERT_EQ(build(name, item), PUBLISHER_OK) << error.message;
	ASSERT_EQ(pl_archive_check_edit_layout(fs, name, 1, true, true, &error),
		PUBLISHER_OK) << error.message;

	std::fstream disk(root / name, std::ios::binary | std::ios::in |
		std::ios::out);
	unsigned char header[24];
	ASSERT_TRUE(disk.read(reinterpret_cast<char *>(header), sizeof(header)));
	const size_t table = sizeof(header) + pl_hogg_le16(header + 6) +
		pl_hogg_le16(header + 20);
	const uint32_t shadow = pl_hogg_le32(header + 16) + 1;
	ASSERT_LT(shadow, pl_hogg_le32(header + 8) / 32);
	char record[32];
	ASSERT_TRUE(disk.seekg(table));
	ASSERT_TRUE(disk.read(record, sizeof(record)));
	ASSERT_TRUE(disk.seekp(table + shadow * sizeof(record)));
	ASSERT_TRUE(disk.write(record, sizeof(record)));
	disk.close();
	ASSERT_TRUE(disk);

	const pl_archive_file files[] = {{&item.info}};
	ASSERT_EQ(pl_archive_verify(fs, name, files, 1, nullptr, nullptr,
		&error), PUBLISHER_OK) << error.message;
	pl_archive_edits edits = {};
	const publisher_status status = pl_archive_plan_edits(fs, name,
		nullptr, 0, &edits, false, nullptr, nullptr, nullptr, &error);
	pl_archive_edits_free(&edits);
	EXPECT_EQ(status, PUBLISHER_INTEGRITY);
	EXPECT_STREQ(error.message, "HOGG contains hidden archive entries");
}

TEST_F(LauncherArchive, ChecksFullLogicalMd5BeyondArchiveChecksum)
{
	ArchiveItem item("file.bin", "abc");
	ASSERT_EQ(build("checksum.hogg", item), PUBLISHER_OK)
		<< error.message;
	std::string wrong = item.logical_md5;
	wrong[31] = wrong[31] == '0' ? '1' : '0';
	item.info.logical_md5 = wrong.c_str();
	FILE *payload = nullptr, *header = nullptr;
	EXPECT_EQ(pl_archive_extract(fs, "checksum.hogg", &item.info,
		&payload, &header, nullptr, nullptr, &error),
		PUBLISHER_INTEGRITY);
	EXPECT_EQ(payload, nullptr);
	EXPECT_EQ(header, nullptr);
}

TEST_F(LauncherArchive, RejectsChangedOpaqueHeader)
{
	ArchiveItem item("file.bin", "abc", false, "header");
	ASSERT_EQ(build("header.hogg", item), PUBLISHER_OK)
		<< error.message;
	std::string wrong = sha256("different");
	item.info.header_sha256 = wrong.c_str();
	FILE *payload = nullptr, *header = nullptr;
	EXPECT_EQ(pl_archive_extract(fs, "header.hogg", &item.info,
		&payload, &header, nullptr, nullptr, &error),
		PUBLISHER_INTEGRITY);
	EXPECT_EQ(payload, nullptr);
	EXPECT_EQ(header, nullptr);
}

TEST_F(LauncherArchive, ReusesExactStoredEntryInDifferentArchive)
{
	ArchiveItem item("data/test.bin", std::string(9000, 'z'), true,
		"independent cached header");
	ASSERT_EQ(build("old.hogg", item), PUBLISHER_OK) << error.message;
	const pl_archive_file files[] = {{&item.info}};
	auto reuse = [](const pl_archive_file *file, FILE **payload,
		FILE **header, void *state, publisher_error *error) {
		return pl_archive_extract((pl_fs *)state, "old.hogg",
			file->info, payload, header, nullptr, nullptr, error);
	};
	ASSERT_EQ(pl_archive_build(fs, "moved.hogg", files, 1, reuse, fs,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(pl_archive_verify(fs, "moved.hogg", files, 1, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
}

TEST_F(LauncherArchive, SupportsEmptyRawPayload)
{
	ArchiveItem item("empty.bin", "");
	ASSERT_EQ(build("empty-file.hogg", item), PUBLISHER_OK)
		<< error.message;
	FILE *payload = nullptr, *header = nullptr;
	ASSERT_EQ(pl_archive_extract(fs, "empty-file.hogg", &item.info,
		&payload, &header, nullptr, nullptr, &error), PUBLISHER_OK)
		<< error.message;
	ASSERT_NE(payload, nullptr);
	EXPECT_EQ(read_file(payload), "");
	EXPECT_EQ(header, nullptr);
	fclose(payload);
}

TEST_F(LauncherArchive, CancellationDoesNotPublishArchive)
{
	ArchiveItem item("file.bin", "abc");
	const pl_archive_file files[] = {{&item.info}};
	auto cancel = [](const publisher_progress *, void *) { return 0; };
	EXPECT_EQ(pl_archive_build(fs, "cancelled.hogg", files, 1, acquire,
		&item, cancel, nullptr, &error), PUBLISHER_CANCELLED);
	EXPECT_FALSE(std::filesystem::exists(root / "cancelled.hogg"));
}

TEST_F(LauncherArchive, ParallelVerificationChecksPayloadsAndCancels)
{
	const char *path = "parallel.hogg";
	const std::string raw = "unique raw payload for verification";
	const size_t count = 68;
	std::deque<ArchiveItem> items;
	std::vector<pl_archive_file> files;
	pl_archive_stage *stage = nullptr;
	ASSERT_EQ(pl_archive_stage_begin(fs, path, count, &stage, &error),
		PUBLISHER_OK) << error.message;
	for (size_t i = 0; i < count; ++i) {
		const std::string name = "entry/" + std::to_string(i) + ".bin";
		const bool compressed = i != 0;
		auto &item = items.emplace_back(name.c_str(), compressed ?
			std::string(5000, 'x') + name : raw, compressed,
			"opaque cached header");
		files.push_back({&item.info});
		ASSERT_EQ(pl_archive_stage_append(stage, &files.back(), acquire,
			&item, nullptr, nullptr, &error), PUBLISHER_OK)
			<< error.message;
	}
	ASSERT_EQ(pl_archive_stage_finish(&stage, &error), PUBLISHER_OK)
		<< error.message;

	struct Progress {
		std::thread::id caller;
		bool cancelled;
	} progress{std::this_thread::get_id(), false};
	auto cancel = [](const publisher_progress *event, void *opaque) {
		auto *state = static_cast<Progress *>(opaque);
		EXPECT_EQ(std::this_thread::get_id(), state->caller);
		if (!strcmp(event->phase, "verify")) {
			state->cancelled = true;
			return 0;
		}
		return 1;
	};
	EXPECT_EQ(pl_archive_verify(fs, path, files.data(), files.size(),
		cancel, &progress, &error, 4), PUBLISHER_CANCELLED);
	EXPECT_TRUE(progress.cancelled);
	ASSERT_EQ(pl_archive_verify(fs, path, files.data(), files.size(),
		nullptr, nullptr, &error, 4), PUBLISHER_OK) << error.message;

	std::fstream disk(root / path, std::ios::binary | std::ios::in |
		std::ios::out);
	ASSERT_TRUE(disk);
	const std::string image((std::istreambuf_iterator<char>(disk)),
		std::istreambuf_iterator<char>());
	const auto payload = image.find(raw);
	ASSERT_NE(payload, std::string::npos);
	ASSERT_EQ(image.find(raw, payload + 1), std::string::npos);
	ASSERT_TRUE(disk.seekp(payload));
	ASSERT_TRUE(disk.put('!'));
	disk.close();
	ASSERT_TRUE(disk);
	EXPECT_EQ(pl_archive_verify(fs, path, files.data(), files.size(),
		nullptr, nullptr, &error, 4), PUBLISHER_INTEGRITY);
}

TEST_F(LauncherArchive, ChecksLargeRepairPlansAndExistingWriters)
{
	const char *path = "repair.hogg";
	const size_t count = 64;
	std::deque<ArchiveItem> items;
	std::vector<pl_archive_file> files;
	pl_archive_stage *stage = nullptr;
	ASSERT_EQ(pl_archive_stage_begin(fs, path, count, &stage, &error),
		PUBLISHER_OK) << error.message;
	for (size_t i = 0; i < count; ++i) {
		const auto name = "asset" + std::to_string(i);
		const auto bytes = i ? std::string(4096, 'x') + name : "";
		auto &item = items.emplace_back(name.c_str(), bytes, i > 1);
		files.push_back({&item.info});
		ASSERT_EQ(pl_archive_stage_append(stage, &files.back(), acquire,
			&item, nullptr, nullptr, &error), PUBLISHER_OK)
			<< error.message;
	}
	ASSERT_EQ(pl_archive_stage_finish(&stage, &error), PUBLISHER_OK)
		<< error.message;
	pl_archive_edits edits = {};
	auto plan = [&](publisher_progress_fn progress, void *state) {
		pl_archive_edits_free(&edits);
		return pl_archive_plan_edits(fs, path, files.data(), count,
			&edits, false, nullptr, progress, state, &error,
			true, 4);
	};
	EXPECT_EQ(plan(nullptr, nullptr), PUBLISHER_OK) << error.message;
	EXPECT_EQ(edits.write_count, 0u);
	auto cancel = [](const publisher_progress *, void *) { return 0; };
	EXPECT_EQ(plan(cancel, nullptr), PUBLISHER_CANCELLED);

	std::fstream disk(root / path, std::ios::binary | std::ios::in |
		std::ios::out);
	ASSERT_TRUE(disk);
	const std::string image((std::istreambuf_iterator<char>(disk)),
		std::istreambuf_iterator<char>());
	const auto offset = image.find(items[2].stored);
	ASSERT_NE(offset, std::string::npos);
	ASSERT_TRUE(disk.seekp(offset));
	ASSERT_TRUE(disk.put('!'));
	disk.close();
	ASSERT_EQ(plan(nullptr, nullptr), PUBLISHER_OK) << error.message;
	ASSERT_EQ(edits.write_count, 1u);
	EXPECT_EQ(edits.writes[0].file, &files[2]);
	EXPECT_TRUE(edits.writes[0].bad_payload);

	/* A previously opened writer keeps the ordinary checked read path. */
	std::ofstream writer(root / path, std::ios::binary | std::ios::app);
	ASSERT_TRUE(writer);
	auto change = [](const publisher_progress *, void *state) {
		auto *out = static_cast<std::ofstream *>(state);
		out->put('!');
		out->flush();
		return 1;
	};
	EXPECT_EQ(plan(change, &writer), PUBLISHER_CONFLICT) << error.message;
	pl_archive_edits_free(&edits);
}

TEST_F(LauncherArchive, ReplacedArchiveFormatIsRepairableCorruption)
{
	ArchiveItem item("file.bin", "abc");
	ASSERT_EQ(build("corrupt.hogg", item), PUBLISHER_OK)
		<< error.message;
	FILE *file = nullptr;
	ASSERT_EQ(pl_fs_write(fs, "corrupt.hogg", 0, &file, &error),
		PUBLISHER_OK);
	ASSERT_EQ(fwrite("unknown format", 1, 14, file), 14u);
	ASSERT_EQ(fclose(file), 0);
	const pl_archive_file files[] = {{&item.info}};
	EXPECT_EQ(pl_archive_verify(fs, "corrupt.hogg", files, 1, nullptr,
		nullptr, &error), PUBLISHER_INTEGRITY);
}

int main(int argc, char **argv)
{
	testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}
