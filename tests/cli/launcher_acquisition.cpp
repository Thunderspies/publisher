#include "../catalog_fixture.hpp"
#include "../../launcher/packed.h"
#include "../../launcher/state.h"
#include "../../src/internal.h"
#include "../../src/low_level.hpp"
#include "../../src/pack_authoring.hpp"
#include "../../src/packed_read.hpp"
#include "../support.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <string>
#include <string.h>
#include <string_view>
#include <yyjson.h>

static void write_bytes(const std::filesystem::path &path,
	const std::string &bytes)
{
	std::filesystem::create_directories(path.parent_path());
	std::ofstream stream(path, std::ios::binary);
	stream.write(bytes.data(), (std::streamsize)bytes.size());
	ASSERT_TRUE(stream.good());
}

static FILE *bytes_stream(const std::string &bytes)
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

static std::string read_bytes(FILE *file)
{
	std::string result;
	char buffer[4096];
	while (size_t count = fread(buffer, 1, sizeof(buffer), file))
		result.append(buffer, count);
	return result;
}

static std::string sha256(const std::string &bytes)
{
	char digest[65];
	EXPECT_EQ(px_hash(bytes.data(), bytes.size(), digest, nullptr),
		PUBLISHER_OK);
	return digest;
}

class LauncherAcquisition : public testing::Test {
protected:
	enum class RangeCase { retain, trim, evict };
	void check_shared_ranges(RangeCase scenario);

	void SetUp() override
	{
		auto id = std::chrono::steady_clock::now()
			.time_since_epoch().count();
		root = std::filesystem::temp_directory_path() /
			("publisher-acquisition-" + std::to_string(id));
		repository = (root / "files").u8string();
	}

	void TearDown() override
	{
		free(window.bytes);
		publisher_version_free(&version);
		std::error_code ignored;
		std::filesystem::remove_all(root, ignored);
	}

	void capture(const std::string &bytes, bool compressed,
		uint64_t prefix = 8, const char *name = "data/test.bin")
	{
		publisher_version_free(&version);
		auto source = root / "source.bin";
		write_bytes(source, bytes);
		const auto mode = prefix ? PUBLISHER_HEADER_PREFIX :
			PUBLISHER_HEADER_NONE;
		publisher_header_recipe recipe{mode, prefix, 0};
		ASSERT_EQ(publisher_capture_version(repository.c_str(),
			source.u8string().c_str(), name,
			&recipe, compressed ? PUBLISHER_COMPRESSION_AUTO :
				PUBLISHER_COMPRESSION_NEVER,
			nullptr, nullptr, &version, &error), PUBLISHER_OK)
			<< error.message;
	}

	void replace_metadata(const publisher_file_info &info)
	{
		publisher_buffer *bytes = nullptr;
		ASSERT_EQ(publisher_version_encode(&info, &bytes, &error),
			PUBLISHER_OK) << error.message;
		publisher_version *replacement = nullptr;
		ASSERT_EQ(publisher_version_decode(publisher_buffer_data(bytes),
			publisher_buffer_size(bytes), nullptr, &replacement,
			&error), PUBLISHER_OK) << error.message;
		publisher_version_free(&version);
		publisher_buffer_free(&bytes);
		version = replacement;
	}

	publisher_status acquire(FILE **payload, FILE **header,
		publisher_progress_fn progress = nullptr, void *state = nullptr)
	{
		const char *providers[] = {repository.c_str()};
		return px_acquire_objects(providers, 1,
			publisher_version_info(version), payload, header,
			progress, state, &error);
	}

	std::filesystem::path object(const char *digest)
	{
		return std::filesystem::path(repository) / "objects" / digest;
	}

	std::filesystem::path root;
	std::string repository;
	publisher_version *version = nullptr;
	publisher_error error{};
	pl_fetch_window window{};
};

TEST_F(LauncherAcquisition, ReusesVerifiedLogicalPrefixForRawAndZlib)
{
	for (bool compressed : {false, true}) {
		std::string logical = "header!!" + std::string(65536, 'x');
		capture(logical, compressed);
		ASSERT_NE(version, nullptr);
		const auto *info = publisher_version_info(version);
		ASSERT_EQ(info->encoding,
			compressed ? PUBLISHER_ZLIB : PUBLISHER_RAW);
		ASSERT_TRUE(std::filesystem::remove(
			object(info->header_sha256)));
		FILE *payload = nullptr, *header = nullptr;
		ASSERT_EQ(acquire(&payload, &header), PUBLISHER_OK)
			<< error.message;
		ASSERT_NE(payload, nullptr);
		ASSERT_NE(header, nullptr);
		EXPECT_EQ(read_bytes(header), "header!!");
		EXPECT_EQ(px_hash_stream(payload, info->stored_size,
			info->sha256, nullptr, nullptr, &error), PUBLISHER_OK);
		fclose(payload);
		fclose(header);
	}
}

TEST_F(LauncherAcquisition, ExplicitVersionVerificationRequiresHeaderObject)
{
	capture("header!!payload bytes", false);
	ASSERT_NE(version, nullptr);
	const auto *info = publisher_version_info(version);
	ASSERT_TRUE(std::filesystem::remove(object(info->header_sha256)));
	const char *providers[] = {repository.c_str()};
	EXPECT_EQ(publisher_verify_version(providers, 1, version, nullptr,
		nullptr, &error), PUBLISHER_NOT_FOUND);
	EXPECT_NE(strstr(error.message, "cached header"), nullptr);
	FILE *payload = nullptr, *header = nullptr;
	ASSERT_EQ(acquire(&payload, &header), PUBLISHER_OK) << error.message;
	fclose(payload);
	fclose(header);
}

TEST_F(LauncherAcquisition, FetchesOpaqueHeaderWhenLogicalPrefixDiffers)
{
	capture("header!!payload bytes", false);
	ASSERT_NE(version, nullptr);
	const std::string opaque = "opaque!!";
	const std::string digest = sha256(opaque);
	publisher_file_info changed = *publisher_version_info(version);
	changed.header_sha256 = digest.c_str();
	replace_metadata(changed);
	write_bytes(object(digest.c_str()), opaque);
	FILE *payload = nullptr, *header = nullptr;
	ASSERT_EQ(acquire(&payload, &header), PUBLISHER_OK) << error.message;
	EXPECT_EQ(read_bytes(payload), "header!!payload bytes");
	EXPECT_EQ(read_bytes(header), opaque);
	fclose(payload);
	fclose(header);
}

TEST_F(LauncherAcquisition, MissingOpaqueHeaderClearsOwnedOutputs)
{
	capture("header!!payload bytes", false);
	ASSERT_NE(version, nullptr);
	const std::string digest = sha256("opaque!!");
	publisher_file_info changed = *publisher_version_info(version);
	changed.header_sha256 = digest.c_str();
	replace_metadata(changed);
	FILE *payload = nullptr, *header = nullptr;
	EXPECT_EQ(acquire(&payload, &header), PUBLISHER_NOT_FOUND);
	EXPECT_EQ(payload, nullptr);
	EXPECT_EQ(header, nullptr);
}

TEST_F(LauncherAcquisition, EmptyPublishedHeaderNeedsNoObject)
{
	capture("payload", false, 0);
	ASSERT_NE(version, nullptr);
	FILE *payload = nullptr, *header = nullptr;
	ASSERT_EQ(acquire(&payload, &header), PUBLISHER_OK) << error.message;
	EXPECT_EQ(read_bytes(payload), "payload");
	EXPECT_EQ(header, nullptr);
	fclose(payload);
}

TEST_F(LauncherAcquisition, RejectsStoredPayloadHashMismatch)
{
	capture("header!!payload bytes", false);
	ASSERT_NE(version, nullptr);
	const auto *info = publisher_version_info(version);
	write_bytes(object(info->sha256), std::string(info->stored_size, 'z'));
	FILE *payload = nullptr, *header = nullptr;
	EXPECT_EQ(acquire(&payload, &header), PUBLISHER_INTEGRITY);
	EXPECT_EQ(payload, nullptr);
	EXPECT_EQ(header, nullptr);
}

TEST_F(LauncherAcquisition, RejectsFullLogicalMd5Mismatch)
{
	capture("header!!payload bytes", false);
	ASSERT_NE(version, nullptr);
	publisher_file_info changed = *publisher_version_info(version);
	std::string digest = changed.logical_md5;
	digest.back() = digest.back() == '0' ? '1' : '0';
	changed.logical_md5 = digest.c_str();
	replace_metadata(changed);
	FILE *payload = nullptr, *header = nullptr;
	EXPECT_EQ(acquire(&payload, &header), PUBLISHER_INTEGRITY);
	EXPECT_EQ(payload, nullptr);
	EXPECT_EQ(header, nullptr);
}

TEST_F(LauncherAcquisition, RejectsMalformedZlibAfterStoredHashPasses)
{
	capture("header!!" + std::string(65536, 'x'), true);
	ASSERT_NE(version, nullptr);
	publisher_file_info changed = *publisher_version_info(version);
	std::string malformed(changed.stored_size, 'z');
	std::string digest = sha256(malformed);
	changed.sha256 = digest.c_str();
	replace_metadata(changed);
	write_bytes(object(digest.c_str()), malformed);
	FILE *payload = nullptr, *header = nullptr;
	EXPECT_EQ(acquire(&payload, &header), PUBLISHER_INTEGRITY);
	EXPECT_EQ(payload, nullptr);
	EXPECT_EQ(header, nullptr);
}

TEST_F(LauncherAcquisition, LogicalVerifierAcceptsSplitZlibAtFullOutput)
{
	// 256 KiB of 'A', a Z_SYNC_FLUSH boundary, then one 'B'. The first
	// reader chunk fills the verifier's output buffer and consumes all input.
	const char prefix[] = "\x78\x9c\xec\xc1\x31\x01\x00\x00\x00\xc2"
		"\xa0\x6c\xeb\x5f\xca\xdb\x0e\x40\x01";
	const char suffix[] = "\xbc\x01\x00\x00\xff\xff\x73\x02\x00"
		"\xe0\x70\x0f\x7f";
	std::string stored(prefix, sizeof(prefix) - 1);
	stored.append(253, '\0');
	stored.append(suffix, sizeof(suffix) - 1);
	struct reader_state {
		const std::string &bytes;
		size_t offset;
	};
	auto read = [](void *opaque, unsigned char *bytes, size_t capacity,
			size_t *length, publisher_error *) {
		auto &reader = *static_cast<reader_state *>(opaque);
		const size_t split = 278;
		const size_t end = reader.offset < split ? split :
			reader.bytes.size();
		*length = std::min(capacity, end - reader.offset);
		memcpy(bytes, reader.bytes.data() + reader.offset, *length);
		reader.offset += *length;
		return PUBLISHER_OK;
	};
	auto verify = [&](const std::string &bytes) {
		std::string digest = sha256(bytes);
		publisher_file_info info{};
		info.name = "split.bin";
		info.encoding = PUBLISHER_ZLIB;
		info.size = 256 * 1024 + 1;
		info.header_size = info.size;
		info.stored_size = bytes.size();
		info.sha256 = digest.c_str();
		info.logical_md5 = "0489532406f39a9a2f78b85e1f270afe";
		const std::string logical = sha256(
			std::string(256 * 1024, 'A') + 'B');
		info.logical_sha256 = logical.c_str();
		reader_state reader{bytes, 0};
		std::vector<unsigned char> captured(info.header_size + 1, 'Z');
		auto status = px_verify_payload_reader(read, &reader, &info,
			nullptr, nullptr, &error, captured.data());
		if (status == PUBLISHER_OK) {
			const std::string expected =
				std::string(256 * 1024, 'A') + 'B';
			EXPECT_EQ(std::string((const char *)captured.data(),
				info.header_size), expected);
		}
		EXPECT_EQ(captured.back(), 'Z');
		return status;
	};
	EXPECT_EQ(verify(stored), PUBLISHER_OK) << error.message;
	EXPECT_EQ(verify(stored.substr(0, stored.size() - 1)),
		PUBLISHER_INTEGRITY);
	EXPECT_EQ(verify(stored + 'x'), PUBLISHER_INTEGRITY);
}

TEST_F(LauncherAcquisition, LogicalVerifierRejectsShortAndLongRawBytes)
{
	capture("header!!payload bytes", false);
	ASSERT_NE(version, nullptr);
	const auto *info = publisher_version_info(version);
	for (const std::string &bytes : {"short", "header!!payload bytes!"}) {
		FILE *payload = bytes_stream(bytes);
		ASSERT_NE(payload, nullptr);
		EXPECT_EQ(px_verify_payload(payload, info, nullptr, nullptr,
			&error), PUBLISHER_INTEGRITY);
		fclose(payload);
	}
}

TEST_F(LauncherAcquisition, LogicalVerifierRejectsTrailingZlibBytes)
{
	capture("header!!" + std::string(65536, 'x'), true);
	ASSERT_NE(version, nullptr);
	const auto *info = publisher_version_info(version);
	std::ifstream source(object(info->sha256), std::ios::binary);
	std::string stored(std::istreambuf_iterator<char>(source), {});
	stored += "trailing";
	FILE *payload = bytes_stream(stored);
	ASSERT_NE(payload, nullptr);
	EXPECT_EQ(px_verify_payload(payload, info, nullptr, nullptr, &error),
		PUBLISHER_INTEGRITY);
	fclose(payload);
}

TEST_F(LauncherAcquisition, StoredVerifierChecksExactLengthAndDigest)
{
	std::string digest = sha256("abc");
	for (uint64_t size : {2, 4}) {
		FILE *payload = bytes_stream("abc");
		ASSERT_NE(payload, nullptr);
		EXPECT_EQ(px_hash_stream(payload, size, digest.c_str(), nullptr,
			nullptr, &error), PUBLISHER_INTEGRITY);
		fclose(payload);
	}
	FILE *payload = bytes_stream("abd");
	ASSERT_NE(payload, nullptr);
	EXPECT_EQ(px_hash_stream(payload, 3, digest.c_str(), nullptr, nullptr,
		&error), PUBLISHER_INTEGRITY);
	fclose(payload);
}

TEST_F(LauncherAcquisition, CancellationClearsAcquiredStreams)
{
	capture("header!!payload bytes", false);
	ASSERT_NE(version, nullptr);
	auto cancel = [](const publisher_progress *, void *) { return 0; };
	FILE *payload = nullptr, *header = nullptr;
	EXPECT_EQ(acquire(&payload, &header, cancel), PUBLISHER_CANCELLED);
	EXPECT_EQ(payload, nullptr);
	EXPECT_EQ(header, nullptr);
}

TEST_F(LauncherAcquisition, ChangedHeaderReusesExistingCompressedPayload)
{
	std::string logical = "header!!" + std::string(65536, 'x');
	capture(logical, true);
	ASSERT_NE(version, nullptr);
	FILE *payload = nullptr, *old_header = nullptr;
	ASSERT_EQ(acquire(&payload, &old_header), PUBLISHER_OK)
		<< error.message;
	fclose(old_header);
	publisher_file_info changed = *publisher_version_info(version);
	std::string digest = sha256("hea");
	changed.header_sha256 = digest.c_str();
	changed.header_size = 3;
	changed.header_recipe.prefix_size = 3;
	replace_metadata(changed);
	std::filesystem::remove_all(std::filesystem::path(repository) /
		"objects");
	FILE *header = nullptr;
	ASSERT_EQ(px_acquire_header(nullptr, 0,
		publisher_version_info(version), payload, &header, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	ASSERT_NE(header, nullptr);
	EXPECT_EQ(read_bytes(header), "hea");
	EXPECT_EQ(ftell(payload), 0);
	EXPECT_EQ(px_verify_payload(payload, publisher_version_info(version),
		nullptr, nullptr, &error), PUBLISHER_OK);
	fclose(payload);
	fclose(header);
}

TEST_F(LauncherAcquisition, ChangedOpaqueHeaderFetchesNoPayloadObject)
{
	capture("header!!payload bytes", false);
	ASSERT_NE(version, nullptr);
	FILE *payload = nullptr, *old_header = nullptr;
	ASSERT_EQ(acquire(&payload, &old_header), PUBLISHER_OK)
		<< error.message;
	fclose(old_header);
	const std::string opaque = "opaque!!";
	const std::string digest = sha256(opaque);
	publisher_file_info changed = *publisher_version_info(version);
	changed.header_sha256 = digest.c_str();
	replace_metadata(changed);
	std::filesystem::remove_all(std::filesystem::path(repository) /
		"objects");
	write_bytes(object(digest.c_str()), opaque);
	FILE *header = nullptr;
	const char *providers[] = {repository.c_str()};
	ASSERT_EQ(px_acquire_header(providers, 1,
		publisher_version_info(version), payload, &header, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	ASSERT_NE(header, nullptr);
	EXPECT_EQ(read_bytes(header), opaque);
	EXPECT_EQ(read_bytes(payload), "header!!payload bytes");
	fclose(payload);
	fclose(header);
}

TEST_F(LauncherAcquisition, RawLooseBytesSupplyMovedAssetAndHeader)
{
	const std::string logical = "raw loose payload";
	write_bytes(root / "loose.bin", logical);
	ASSERT_EQ(publisher_capture_version(repository.c_str(),
		(root / "loose.bin").u8string().c_str(), "loose.bin", nullptr,
		PUBLISHER_COMPRESSION_NEVER, nullptr, nullptr, &version,
		&error), PUBLISHER_OK) << error.message;
	FILE *payload = bytes_stream(logical);
	ASSERT_NE(payload, nullptr);
	ASSERT_EQ(px_hash_stream(payload, logical.size(),
		publisher_version_info(version)->sha256, nullptr, nullptr,
		&error), PUBLISHER_OK);
	ASSERT_EQ(px_verify_payload(payload, publisher_version_info(version),
		nullptr, nullptr, &error), PUBLISHER_OK);
	publisher_file_info changed = *publisher_version_info(version);
	std::string digest = sha256("raw");
	changed.name = "data/moved.bin";
	changed.header_size = 3;
	changed.header_sha256 = digest.c_str();
	changed.header_recipe = {PUBLISHER_HEADER_PREFIX, 3, 0};
	replace_metadata(changed);
	std::filesystem::remove_all(std::filesystem::path(repository) /
		"objects");
	FILE *header = nullptr;
	ASSERT_EQ(px_acquire_header(nullptr, 0,
		publisher_version_info(version), payload, &header, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	ASSERT_NE(header, nullptr);
	EXPECT_EQ(read_bytes(header), "raw");
	EXPECT_EQ(read_bytes(payload), logical);
	fclose(payload);
	fclose(header);
}

TEST_F(LauncherAcquisition, MissingNewHeaderPreservesBorrowedPayload)
{
	capture("header!!payload bytes", false);
	ASSERT_NE(version, nullptr);
	FILE *payload = nullptr, *old_header = nullptr;
	ASSERT_EQ(acquire(&payload, &old_header), PUBLISHER_OK)
		<< error.message;
	fclose(old_header);
	publisher_file_info changed = *publisher_version_info(version);
	std::string digest = sha256("opaque!!");
	changed.header_sha256 = digest.c_str();
	replace_metadata(changed);
	FILE *header = nullptr;
	EXPECT_EQ(px_acquire_header(nullptr, 0,
		publisher_version_info(version), payload, &header, nullptr,
		nullptr, &error), PUBLISHER_NOT_FOUND);
	EXPECT_EQ(header, nullptr);
	EXPECT_EQ(read_bytes(payload), "header!!payload bytes");
	fclose(payload);
}

TEST_F(LauncherAcquisition, GroupsAndChecksIndependentPackSlices)
{
	std::string content(170100, 'x');
	content.replace(2, 5, "alpha");
	content.replace(11, 4, "beta");
	content.replace(170000, 5, "omega");
	auto id = sha256(content);
	auto source = root / "packs" / (id + ".hogg");
	write_bytes(source, content);
	std::string first = sha256("alpha"), second = sha256("beta");
	std::string third = sha256("omega");
	const std::string base = root.u8string();
	pack_file pack = {id.c_str(), content.size()};
	const pl_fetch_route a = {first.c_str(), 5, 0, base.c_str(),
		&pack, 2};
	const pl_fetch_route b = {second.c_str(), 4, 0, base.c_str(),
		&pack, 11};
	const pl_fetch_route c = {third.c_str(), 5, 0, base.c_str(),
		&pack, 170000};
	const pl_fetch_route *requested[] = {&c, &a, &b};
	pl_fetch_range *ranges = nullptr;
	size_t count = 0;
	ASSERT_EQ(pl_packed_ranges(requested, 3, &ranges, &count, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_EQ(count, 2u);
	EXPECT_EQ(ranges[0].offset, 2u);
	EXPECT_EQ(ranges[0].size, 13u);
	ASSERT_EQ(ranges[0].count, 2u);
	EXPECT_EQ(ranges[0].objects[0], &a);
	EXPECT_EQ(ranges[0].objects[1], &b);
	EXPECT_EQ(ranges[1].offset, c.offset);
	EXPECT_EQ(ranges[1].size, c.size);

	pl_fs *stage = nullptr;
	ASSERT_EQ(pl_fs_open(base.c_str(), 0, &stage, &error), PUBLISHER_OK)
		<< error.message;
	ASSERT_EQ(pl_fetch_range_stage(ranges, stage, "span", nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	FILE *one = nullptr, *two = nullptr;
	ASSERT_EQ(pl_fetch_slice_open(stage, "span", ranges, &a, &one,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(pl_fetch_slice_open(stage, "span", ranges, &b, &two,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(read_bytes(one), "alpha");
	EXPECT_EQ(read_bytes(two), "beta");
	EXPECT_EQ(fclose(one), 0);
	EXPECT_EQ(fclose(two), 0);

	pl_fetch_reader view = {};
	ASSERT_EQ(pl_fetch_reader_slice(stage, "span", ranges, &a, 2,
		&view, &error), PUBLISHER_OK) << error.message;
	unsigned char tail[8];
	size_t length = 0;
	ASSERT_EQ(pl_fetch_reader_read(&view, tail, sizeof(tail), &length,
		&error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(length, 3u);
	EXPECT_EQ(std::string((const char *)tail, length), "pha");
	EXPECT_EQ(pl_fetch_reader_read(&view, tail, sizeof(tail), &length,
		&error), PUBLISHER_OK);
	EXPECT_EQ(length, 0u);
	EXPECT_EQ(pl_fetch_reader_close(&view, &error), PUBLISHER_OK);
	std::vector<unsigned char> memory(ranges[0].size);
	ASSERT_EQ(pl_fetch_range_memory(ranges, memory.data(), nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(pl_fetch_reader_slice(stage, "missing", ranges, &a, 2,
		&view, &error, memory.data()), PUBLISHER_OK) << error.message;
	pl_fetch_reader other = {};
	ASSERT_EQ(pl_fetch_reader_slice(stage, "missing", ranges, &b, 0,
		&other, &error, memory.data()), PUBLISHER_OK) << error.message;
	ASSERT_EQ(pl_fetch_reader_read(&view, tail, sizeof(tail), &length,
		&error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(std::string((const char *)tail, length), "pha");
	ASSERT_EQ(pl_fetch_reader_read(&other, tail, sizeof(tail), &length,
		&error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(std::string((const char *)tail, length), "beta");
	EXPECT_EQ(pl_fetch_reader_close(&view, &error), PUBLISHER_OK);
	EXPECT_EQ(pl_fetch_reader_close(&other, &error), PUBLISHER_OK);
	ASSERT_EQ(pl_fetch_slice_open(stage, "missing", ranges, &b, &two,
		nullptr, nullptr, &error, memory.data()), PUBLISHER_OK);
	EXPECT_EQ(read_bytes(two), "beta");
	EXPECT_EQ(fclose(two), 0);

	content[11] = 'z';
	write_bytes(source, content);
	EXPECT_EQ(pl_fetch_range_memory(ranges, memory.data(), nullptr,
		nullptr, &error), PUBLISHER_INTEGRITY);
	EXPECT_EQ(pl_fetch_range_stage(ranges, stage, "corrupt", nullptr,
		nullptr, &error), PUBLISHER_INTEGRITY);
	EXPECT_FALSE(std::filesystem::exists(root / "corrupt"));
	pl_fs_close(&stage);
	pl_packed_ranges_free(&ranges, count);
}

TEST_F(LauncherAcquisition, StreamsResumedPackedObjectInBoundedWindows)
{
	const size_t start = 7;
	const size_t suffix = PL_FETCH_WINDOW + 31;
	std::string payload(start + suffix, 'p');
	payload[PL_FETCH_WINDOW + start] = 'x';
	payload.back() = 'z';
	std::string content = "sentinel" + payload + "trap";
	const auto id = sha256(content);
	const auto digest = sha256(payload);
	const pack_file pack = {id.c_str(), content.size()};
	publisher_test::HttpServer server(root);
	const auto path = "/packs/" + id + ".hogg";
	const pl_fetch_route route = {digest.c_str(), payload.size(), 0,
		server.url.c_str(), &pack, 8};
	auto serve_window = [&](size_t position, size_t amount) {
		const auto span = std::to_string(position) + "-" +
			std::to_string(position + amount - 1);
		server.respond(path, 206, content.substr(position, amount),
			"", "Content-Range: bytes " + span + "/" +
				std::to_string(content.size()) + "\r\n",
			"Range: bytes=" + span + "\r\n");
	};
	serve_window(8 + start, PL_FETCH_WINDOW);

	pl_fetch_reader reader = {};
	ASSERT_EQ(pl_fetch_reader_open_memory(&route, start, nullptr, nullptr,
		&window, &reader, &error), PUBLISHER_OK) << error.message;
	auto *buffer_address = window.bytes;
	ASSERT_NE(buffer_address, nullptr);
	EXPECT_EQ(server.requests(path), 0u);
	unsigned char buffer[4096];
	std::string received;
	while (true) {
		size_t length = 0;
		ASSERT_EQ(pl_fetch_reader_read(&reader, buffer, sizeof(buffer),
			&length, &error), PUBLISHER_OK) << error.message;
		if (!length)
			break;
		received.append((const char *)buffer, length);
		if (received.size() == PL_FETCH_WINDOW)
			serve_window(8 + start + PL_FETCH_WINDOW, 31);
	}
	EXPECT_EQ(pl_fetch_reader_close(&reader, &error), PUBLISHER_OK);
	EXPECT_EQ(server.requests(path), 2u);
	EXPECT_TRUE(received == payload.substr(start));

	const size_t tail = payload.size() - 31;
	ASSERT_EQ(pl_fetch_reader_open_memory(&route, tail, nullptr, nullptr,
		&window, &reader, &error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(reader.window, buffer_address);
	EXPECT_EQ(window.capacity, (size_t)PL_FETCH_WINDOW);
	size_t length = 0;
	EXPECT_EQ(pl_fetch_reader_read(&reader, buffer, sizeof(buffer),
		&length, &error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(std::string((const char *)buffer, length),
		payload.substr(tail));
	EXPECT_EQ(pl_fetch_reader_close(&reader, &error), PUBLISHER_OK);
	EXPECT_EQ(server.requests(path), 3u);
}

TEST_F(LauncherAcquisition, DecodesStoredObjectDirectlyToLooseOutput)
{
	const std::string logical = "header!!" + std::string(65536, 'x');
	for (bool compressed : {false, true}) {
		capture(logical, compressed);
		ASSERT_NE(version, nullptr);
		auto info = *publisher_version_info(version);
		ASSERT_EQ(info.encoding, compressed ? PUBLISHER_ZLIB :
			PUBLISHER_RAW);
		const pl_fetch_route route = {info.sha256, info.stored_size, 0,
			repository.c_str(), nullptr, 0};
		for (bool corrupt_digest : {false, true}) {
			const std::string wrong_digest = sha256("other bytes");
			if (corrupt_digest)
				info.sha256 = wrong_digest.c_str();
			pl_fetch_reader reader = {};
			ASSERT_EQ(pl_fetch_reader_open_memory(&route, 0, nullptr,
				nullptr, &window, &reader, &error), PUBLISHER_OK)
				<< error.message;
			FILE *output = tmpfile();
			ASSERT_NE(output, nullptr);
			EXPECT_EQ(px_decode_payload_reader(pl_fetch_reader_read,
				&reader, &info, output,
				nullptr, nullptr, &error), corrupt_digest ?
					PUBLISHER_INTEGRITY : PUBLISHER_OK)
				<< error.message;
			if (!corrupt_digest) {
				rewind(output);
				EXPECT_EQ(read_bytes(output), logical);
			}
			EXPECT_EQ(fclose(output), 0);
			EXPECT_EQ(pl_fetch_reader_close(&reader, &error),
				PUBLISHER_OK);
		}
	}
}

TEST_F(LauncherAcquisition, RejectsTruncatedZlibWithMatchingStoredDigest)
{
	const std::string logical(65536, 'c');
	capture(logical, true);
	ASSERT_NE(version, nullptr);
	auto info = *publisher_version_info(version);
	ASSERT_EQ(info.encoding, PUBLISHER_ZLIB);
	std::string truncated = publisher_test::read(object(info.sha256));
	ASSERT_GT(truncated.size(), 1u);
	truncated.pop_back();
	const std::string digest = sha256(truncated);
	info.sha256 = digest.c_str();
	info.stored_size = truncated.size();
	write_bytes(object(info.sha256), truncated);
	const pl_fetch_route route = {info.sha256, info.stored_size, 0,
		repository.c_str(), nullptr, 0};
	pl_fetch_reader reader = {};
	ASSERT_EQ(pl_fetch_reader_open_memory(&route, 0, nullptr, nullptr,
		&window, &reader, &error), PUBLISHER_OK) << error.message;
	FILE *output = tmpfile();
	ASSERT_NE(output, nullptr);
	EXPECT_EQ(px_decode_payload_reader(pl_fetch_reader_read, &reader,
		&info, output, nullptr, nullptr, &error),
		PUBLISHER_INTEGRITY);
	EXPECT_EQ(fclose(output), 0);
	EXPECT_EQ(pl_fetch_reader_close(&reader, &error), PUBLISHER_OK);
}

TEST_F(LauncherAcquisition, InstallsLooseFilesFromOneSharedRange)
{
	const std::string raw = "raw payload", logical(65536, 'c');
	const char *names[] = {"a.bin", "b.bin", "c.bin"};
	std::string versions[3], digests[3];

	ASSERT_EQ(px_pack_init(repository.c_str(), &error), PUBLISHER_OK)
		<< error.message;
	for (size_t i = 0; i < 3; ++i) {
		const bool compressed = i == 2;
		ASSERT_NO_FATAL_FAILURE(capture(compressed ? logical : raw,
			compressed, 0, names[i]));
		const auto *info = publisher_version_info(version);
		ASSERT_NE(info, nullptr);
		ASSERT_EQ(info->encoding,
			compressed ? PUBLISHER_ZLIB : PUBLISHER_RAW);
		versions[i] = info->version;
		digests[i] = info->sha256;
	}
	ASSERT_EQ(digests[0], digests[1]);
	px_pack_request seal{};
	seal.action = PX_PACK_SEAL;
	seal.apply = true;
	px_pack_result result{};
	const auto sealed = px_pack_run(repository.c_str(), &seal, &result,
		nullptr, nullptr, &error);
	px_pack_result_clear(&result);
	ASSERT_EQ(sealed, PUBLISHER_OK) << error.message;
	pack_repository catalog{};
	ASSERT_EQ(px_packed_load(&catalog, 0, repository.c_str(), nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(catalog.version_count, 3u);
	px_packed_drop_versions(&catalog);
	EXPECT_EQ(catalog.version_count, 0u);
	const auto *first = px_packed_find_object(&catalog, digests[0].c_str());
	const auto *last = px_packed_find_object(&catalog, digests[2].c_str());
	ASSERT_NE(first, nullptr);
	ASSERT_NE(last, nullptr);
	ASSERT_NE(first->pack, nullptr);
	ASSERT_EQ(first->pack, last->pack);
	const size_t start = std::min(first->offset, last->offset);
	const size_t end = std::max(first->offset + first->size,
		last->offset + last->size);
	const size_t first_byte = first->offset - start;
	const std::string path = std::string("packs/") + first->pack->id +
		".hogg";
	const size_t total = first->pack->size;
	px_packed_clear(&catalog);
	const auto native = std::filesystem::path(repository) / path;
	const std::string payload = publisher_test::read(native).substr(start,
		end - start);
	ASSERT_EQ(payload.size(), end - start);
	const std::string span = std::to_string(start) + "-" +
		std::to_string(end - 1);
	publisher_test::HttpServer server(repository);
	auto respond = [&](const std::string &body) {
		server.respond("/" + path, 206, body, "",
			"Content-Range: bytes " + span + "/" +
			std::to_string(total) + "\r\n",
			"Range: bytes=" + span + "\r\n");
	};
	publisher_release_entry entries[3]{};
	for (size_t i = 0; i < 3; ++i)
		entries[i] = {nullptr, versions[i].c_str(), PUBLISHER_LOOSE,
			nullptr};
	publisher_release_info release{};
	release.name = "loose";
	release.entries = entries;
	release.entry_count = 3;
	publisher_buffer *snapshot = nullptr;
	ASSERT_EQ(publisher_release_encode(&release, &snapshot, &error),
		PUBLISHER_OK) << error.message;
	const std::string source = (root / "loose.json").u8string();
	write_bytes(source, std::string((const char *)publisher_buffer_data(
		snapshot), publisher_buffer_size(snapshot)));
	publisher_buffer_free(&snapshot);
	const std::string install = (root / "install").u8string();
	const char *providers[] = {server.url.c_str()};
	pl_options options{};
	options.source = source.c_str();
	options.install = install.c_str();
	options.repositories = providers;
	options.repository_count = 1;
	pl_result installed{};
	std::string corrupt = payload;
	corrupt[first_byte] ^= 1;
	respond(corrupt);
	ASSERT_EQ(pl_install(&options, &installed, &error), PUBLISHER_INTEGRITY)
		<< error.message;
	for (const char *name : names)
		EXPECT_FALSE(std::filesystem::exists(root / "install" / name));
	EXPECT_EQ(server.requests("/" + path), 1u);
	respond(payload);
	ASSERT_EQ(pl_install(&options, &installed, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(server.requests("/" + path), 2u);
	for (size_t i = 0; i < 3; ++i)
		EXPECT_EQ(publisher_test::read(root / "install" / names[i]),
			i == 2 ? logical : raw);
}

void LauncherAcquisition::check_shared_ranges(RangeCase scenario)
{
	const bool large_prefix = scenario == RangeCase::trim;
	const bool evict = scenario == RangeCase::evict;
	const size_t span_size = PL_STAGED_SPAN_LIMIT;
	const size_t prefix = large_prefix ? span_size - 1 : 1;
	// Both spans stay live after their early members have been installed.
	const std::string left = "a" + std::string(span_size - 1, 'x');
	const std::string right = "b" + std::string(span_size - 1, 'y');
	// Cross the 96 MiB read-ahead window with the late members in x/y.
	const std::string tail(large_prefix ? span_size : 1, 'c');
	const std::string extra = large_prefix ? "end" : "";
	const std::string pack = sha256(left + right + tail + extra);
	const size_t pack_size = 2 * span_size + tail.size() + extra.size();
	const std::string path = "/packs/" + pack + ".hogg";
	publisher_test::HttpServer server(repository);
	auto respond = [&](size_t start, const std::string &body) {
		const std::string range = std::to_string(start) + "-" +
			std::to_string(start + body.size() - 1);
		server.respond_variant(path, 206, body,
			"Content-Range: bytes " + range + "/" +
			std::to_string(pack_size) + "\r\n",
			"Range: bytes=" + range + "\r\n");
	};
	respond(0, left);
	respond(span_size, right);
	respond(2 * span_size, tail);
	if (!extra.empty())
		respond(2 * span_size + tail.size(), extra);
	// Allow both grouped and individual restoration of the late members.
	respond(prefix, left.substr(prefix));
	if (evict) {
		respond(prefix, left.substr(prefix, 1));
		respond(prefix + 1, left.substr(prefix + 1));
	}

	std::vector<publisher_test::CatalogObject> objects;
	std::vector<std::pair<std::string, std::string>> records;

	const char *names[] = {"a.bin", "b.bin", "c.bin", "x.bin", "y.bin",
		evict ? "x2.bin" : "d.bin"};
	const size_t offsets[] = {
		0, span_size, 2 * span_size, prefix, span_size + prefix,
		evict ? prefix + 1 : 2 * span_size + tail.size()};
	const std::string_view payloads[] = {
		{left.data(), prefix}, {right.data(), prefix}, tail,
		{left.data() + prefix, evict ? 1 : span_size - prefix},
		{right.data() + prefix, span_size - prefix},
		evict ? std::string_view(left).substr(prefix + 1) : extra
	};
	size_t count = scenario == RangeCase::retain ? 5 : 6;
	std::string keys[6], digests[6];
	publisher_release_entry entries[6]{};
	for (size_t i = 0; i < count; ++i) {
		const std::string bytes(payloads[i]);
		ASSERT_NO_FATAL_FAILURE(capture(bytes, false, 0, names[i]));
		const auto *info = publisher_version_info(version);
		ASSERT_NE(info, nullptr);
		keys[i] = info->version;
		digests[i] = info->sha256;
		publisher_buffer *metadata = nullptr;
		ASSERT_EQ(px_version_serialize(version, &metadata, &error),
			PUBLISHER_OK) << error.message;
		records.emplace_back(keys[i], std::string(
			(const char *)publisher_buffer_data(metadata),
			publisher_buffer_size(metadata)));
		publisher_buffer_free(&metadata);
		objects.push_back({digests[i], 0, offsets[i], bytes.size()});
		entries[i] = {names[i], keys[i].c_str(), PUBLISHER_ASSET,
			"assets.hogg"};
	}
	write_bytes(root / "files/catalog.bin",
		publisher_test::catalog_fixture({{pack, pack_size, true}},
			objects, records));
	publisher_release_info release{};
	release.name = "packed";
	release.entries = entries;
	release.entry_count = count;
	const auto releases = (root / "releases").u8string();
	ASSERT_EQ(publisher_write_release(releases.c_str(), &release, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	const auto source = (root / "releases" / "snapshots" /
		"packed.bin").u8string();
	const auto install = (root / "install").u8string();
	const char *providers[] = {server.url.c_str()};
	pl_options options{};
	options.source = source.c_str();
	options.install = install.c_str();
	options.repositories = providers;
	options.repository_count = 1;
	options.jobs = 1;
	struct RangeUsage {
		std::filesystem::path stage;
		bool evict;
		uintmax_t bytes = 0;
		bool sampled = false;
	} usage{root / "install/.launcher" / "stage", evict};
	options.state = &usage;
	options.progress = [](const publisher_progress *event, void *opaque) {
		auto *usage = static_cast<RangeUsage *>(opaque);
		if (strcmp(event->phase, "pack"))
			return 1;
		// Make the spill file unavailable without filling the disk.
		if (usage->evict && !strcmp(event->path, "a.bin"))
			std::filesystem::create_directory(usage->stage /
				"range-0");
		if (strcmp(event->path, "c.bin") || usage->sampled)
			return 1;
		usage->sampled = true;
		if (usage->evict)
			EXPECT_TRUE(std::filesystem::remove(
				usage->stage / "range-0"));
		for (auto &f : std::filesystem::directory_iterator(
					usage->stage))
			if (f.path().filename().string().find("range-") == 0)
				usage->bytes += f.file_size();
		return 1;
	};
	pl_result installed{};
	ASSERT_EQ(pl_install(&options, &installed, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(installed.files, count);
	EXPECT_EQ(server.requests(path),
		scenario == RangeCase::retain ? 3u : 4u);
	EXPECT_TRUE(usage.sampled);
	if (large_prefix)
		EXPECT_EQ(usage.bytes, 0u);
	EXPECT_TRUE(!std::filesystem::exists(usage.stage) ||
		std::filesystem::is_empty(usage.stage));
}

TEST_F(LauncherAcquisition, RetainsSharedRangesUnderReadAheadPressure)
{
	check_shared_ranges(RangeCase::retain);
}

TEST_F(LauncherAcquisition, ReclaimsConsumedRangeBytesBeforeSpilling)
{
	check_shared_ranges(RangeCase::trim);
}

#ifdef PL_PIGGLE_SESSION
TEST_F(LauncherAcquisition, PrefetchesInArchiveEntryOrder)
{
	publisher_test::HttpServer server(repository, 2);
	std::string payloads[] = {"first payload", "second payload",
		"third payload"};
	std::sort(std::begin(payloads), std::end(payloads),
		[](const std::string &a, const std::string &b) {
			return sha256(a) > sha256(b);
		});
	const char *names[] = {"a.bin", "b.bin", "z.bin"};
	std::string paths[3], keys[3];
	std::vector<publisher_test::CatalogPack> packs;
	std::vector<publisher_test::CatalogObject> objects;
	std::vector<std::pair<std::string, std::string>> records;
	publisher_release_entry entries[3]{};
	for (size_t i = 0; i < 3; ++i) {
		const auto &payload = payloads[i];
		const auto digest = sha256(payload);
		paths[i] = "/packs/" + digest + ".hogg";
		server.respond(paths[i], 206, payload, "",
			"Content-Range: bytes 0-" +
			std::to_string(payload.size() - 1) + "/" +
			std::to_string(payload.size()) + "\r\n");
		server.gate(paths[i]);
		ASSERT_NO_FATAL_FAILURE(capture(payload, false, 0, names[i]));
		const auto *info = publisher_version_info(version);
		keys[i] = info->version;
		publisher_buffer *metadata = nullptr;
		ASSERT_EQ(publisher_version_encode(info, &metadata, &error),
			PUBLISHER_OK) << error.message;
		records.emplace_back(keys[i], std::string(
			(const char *)publisher_buffer_data(metadata),
			publisher_buffer_size(metadata)));
		publisher_buffer_free(&metadata);
		packs.push_back({digest, payload.size(), true});
		objects.push_back({digest, i, 0, payload.size()});
		entries[i] = {names[i], keys[i].c_str(), PUBLISHER_ASSET,
			"assets.hogg"};
	}
	write_bytes(root / "files/catalog.bin",
		publisher_test::catalog_fixture(packs, objects, records));
	publisher_release_info release{};
	release.name = "packed";
	release.entries = entries;
	release.entry_count = 3;
	const auto releases = (root / "releases").u8string();
	ASSERT_EQ(publisher_write_release(releases.c_str(), &release, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	const auto source = (root / "releases/snapshots/packed.bin").u8string();
	const auto install = (root / "install").u8string();
	const char *providers[] = {server.url.c_str()};
	pl_options options{};
	options.source = source.c_str();
	options.install = install.c_str();
	options.repositories = providers;
	options.repository_count = 1;
	options.jobs = 2;
	pl_result installed{};
	auto result = std::async(std::launch::async, [&] {
		return pl_install(&options, &installed, &error);
	});
	EXPECT_TRUE(server.wait_for_request(paths[1], std::chrono::seconds(3)));
	EXPECT_EQ(server.requests(paths[2]), 0u);
	for (const auto &path : paths)
		server.release(path);
	EXPECT_EQ(result.get(), PUBLISHER_OK) << error.message;
	EXPECT_EQ(installed.files, 3u);
}

TEST_F(LauncherAcquisition, RestoresConsecutiveObjectsInOneRange)
{
	check_shared_ranges(RangeCase::evict);
}
#endif

TEST(LauncherRanges, GivesOversizedObjectsTheirOwnSpan)
{
	uint64_t limit = UINT64_C(64) * 1024 * 1024;
	const pack_file pack = {"pack", limit + 100};
	const pl_fetch_route oversized = {"one", limit + 1, 0, ".", &pack, 0};
	const pl_fetch_route contained = {"two", 15, 0, ".", &pack, 10};
	const pl_fetch_route *objects[] = {&contained, &oversized};
	pl_fetch_range *ranges = nullptr;
	size_t count = 0;
	ASSERT_EQ(pl_packed_ranges(objects, 2, &ranges, &count, nullptr),
		PUBLISHER_OK);
	ASSERT_EQ(count, 2u);
	EXPECT_EQ(ranges[0].count, 1u);
	EXPECT_EQ(ranges[0].size, limit + 1);
	EXPECT_EQ(ranges[1].count, 1u);
	EXPECT_EQ(ranges[1].size, 15u);
	pl_packed_ranges_free(&ranges, count);
}

TEST(LauncherRanges, AvoidsDownloadingOccupiedGaps)
{
	const pack_file pack = {"one", 100};
	const pack_file other_pack = {"two", 100};
	const pl_fetch_route left = {"left", 4, 0, ".", &pack, 0};
	const pl_fetch_route right = {"right", 4, 0, ".", &pack, 12};
	const pl_fetch_route tail = {"tail", 4, 0, ".", &pack, 22};
	const pl_fetch_route *objects[] = {&right, &tail, &left};
	const pl_fetch_range staged = {".", &pack, 0, 5, 6, nullptr, 0};
	const pl_fetch_range different_provider = {
		".", &pack, 1, 16, 6, nullptr, 0};
	const pl_fetch_range different_pack = {
		".", &other_pack, 0, 16, 6, nullptr, 0};
	const pl_fetch_range *occupied[] = {
		&staged, &different_provider, &different_pack};

	pl_fetch_range *ranges = nullptr;
	size_t count = 0;
	ASSERT_EQ(pl_packed_ranges(objects, 3, &ranges, &count, nullptr,
		true, occupied, 3), PUBLISHER_OK);
	EXPECT_EQ(count, 2u);
	if (count == 2) {
		EXPECT_EQ(ranges[0].offset, 0u);
		EXPECT_EQ(ranges[0].size, left.size);
		EXPECT_EQ(ranges[0].count, 1u);
		EXPECT_EQ(ranges[1].offset, right.offset);
		EXPECT_EQ(ranges[1].size, 14u);
		EXPECT_EQ(ranges[1].count, 2u);
	}
	pl_packed_ranges_free(&ranges, count);
}

TEST_F(LauncherAcquisition, HandlesEmptyLooseAndIndexedObjects)
{
	namespace fs = std::filesystem;
	fs::create_directories(root / "legacy");
	const std::string loose = (root / "legacy").u8string();
	const std::string packed = (root / "packed").u8string();
	const std::string base = root.u8string();
	const std::string empty = sha256("");
	const std::string pack(64, 'a');
	write_bytes(root / "packed/catalog.bin",
		publisher_test::catalog_fixture({{pack, 30, true}},
			{{empty, 0, 30, 0}}));

	const char *roots[] = {loose.c_str(), packed.c_str()};
	pl_options options{};
	options.repositories = roots;
	options.repository_count = 2;
	pl_packed *catalogs = nullptr;
	ASSERT_EQ(pl_packed_open(&options, &catalogs, &error), PUBLISHER_OK);
	pl_fetch_route route{};
	ASSERT_EQ(pl_packed_resolve(catalogs, empty.c_str(), 0, 0, &route,
		&error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(route.pack, nullptr);
	EXPECT_EQ(route.provider, 0u);
	const pl_fetch_route *object = &route;
	pl_fetch_range *ranges = nullptr;
	size_t count = 0;
	ASSERT_EQ(pl_packed_ranges(&object, 1, &ranges, &count, &error),
		PUBLISHER_OK);
	ASSERT_EQ(count, 1u);
	pl_fs *stage = nullptr;
	ASSERT_EQ(pl_fs_open(base.c_str(), 0, &stage, &error), PUBLISHER_OK);
	EXPECT_EQ(pl_fetch_range_stage(ranges, stage, "missing", nullptr,
		nullptr, &error), PUBLISHER_NOT_FOUND);
	EXPECT_FALSE(fs::exists(root / "missing"));
	write_bytes(root / "legacy/objects" / empty, "");
	EXPECT_EQ(pl_fetch_range_stage(ranges, stage, "empty-loose", nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(fs::file_size(root / "empty-loose"), 0u);
	pl_packed_ranges_free(&ranges, count);

	ASSERT_EQ(pl_packed_resolve(catalogs, empty.c_str(), 0, 1, &route,
		&error), PUBLISHER_OK) << error.message;
	ASSERT_NE(route.pack, nullptr);
	EXPECT_EQ(route.provider, 1u);
	ASSERT_EQ(pl_packed_ranges(&object, 1, &ranges, &count, &error),
		PUBLISHER_OK);
	ASSERT_EQ(count, 1u);
	EXPECT_EQ(ranges[0].offset, 30u);
	EXPECT_EQ(ranges[0].size, 0u);
	EXPECT_EQ(pl_fetch_range_stage(ranges, stage, "empty-indexed",
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(fs::file_size(root / "empty-indexed"), 0u);
	pl_packed_ranges_free(&ranges, count);
	pl_fs_close(&stage);
	pl_packed_free(&catalogs);
}

TEST(LauncherChannel, DecodesExactChannelFields)
{
	const char json[] =
		"{\"release\":\"release001\","
		"\"schema\":\"publisher.channel/1\"}";
	publisher_buffer *release = nullptr;
	ASSERT_EQ(px_decode_channel(json, sizeof(json) - 1, &release, nullptr),
		PUBLISHER_OK);
	EXPECT_STREQ((const char *)publisher_buffer_data(release),
		"release001");
	publisher_buffer_free(&release);
}

TEST(LauncherChannel, RejectsMalformedDuplicateAndUnknownFields)
{
	const char *documents[] = {
		"null",
		"{",
		"{\"schema\":\"publisher.channel/1\",\"release\":\"../bad\"}",
		"{\"schema\":\"publisher.channel/2\",\"release\":\"good\"}",
		"{\"schema\":\"publisher.channel/1\",\"release\":42}",
		"{\"schema\":\"publisher.channel/1\",\"release\":\"good\","
			"\"extra\":true}",
		"{\"schema\":\"publisher.channel/1\",\"release\":\"good\","
			"\"release\":\"other\"}",
		"{\"schema\":\"publisher.channel/1\",\"release\":\"a\\u0000b\"}"
	};
	for (const char *json : documents) {
		publisher_buffer *release = nullptr;
		EXPECT_EQ(px_decode_channel(json, strlen(json), &release,
			nullptr), PUBLISHER_INTEGRITY) << json;
		EXPECT_EQ(release, nullptr);
	}
}

int main(int argc, char **argv)
{
	testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}

TEST_F(LauncherAcquisition, IndexedCatalogPinsAndCachesSelectedRanges)
{
	ASSERT_NO_FATAL_FAILURE(capture("payload", false, 3));
	const auto *info = publisher_version_info(version);
	publisher_buffer *descriptor = nullptr;
	ASSERT_EQ(publisher_version_encode(info, &descriptor, &error),
		PUBLISHER_OK);
	pack_version entry{info->version, (const char *)descriptor->data,
		descriptor->size};
	std::string pack_id(64, 'b');
	pack_file pack{pack_id.c_str(), 20000, true};
	std::vector<std::string> keys;
	for (int i = 0; i < 16000; ++i)
		keys.push_back(sha256(std::to_string(i)));
	std::vector<pack_object> objects;
	for (const auto &key : keys)
		objects.push_back({key.c_str(), &pack, 0,
			objects.size(), 1, 0});
	objects.push_back({info->sha256, &pack, 0, 16000, 7, 0});
	objects.push_back({info->header_sha256, &pack, 0, 16007, 3, 0});
	pack_repository records{};
	records.files = &pack;
	records.file_count = 1;
	records.objects = objects.data();
	records.object_count = objects.size();
	records.versions = &entry;
	records.version_count = 1;
	publisher_buffer *encoded = nullptr;
	ASSERT_EQ(px_catalog_encode(&records, &encoded, &error, false),
		PUBLISHER_OK);
	publisher_buffer *routed = nullptr;
	ASSERT_EQ(px_catalog_encode(&records, &routed, &error),
		PUBLISHER_OK);
	std::string with_routes((const char *)routed->data, routed->size);
	publisher_buffer_free(&routed);
	ASSERT_EQ(with_routes.at(24), 3);
	publisher_buffer_free(&descriptor);
	std::string data((const char *)encoded->data, encoded->size);
	ASSERT_EQ(data.at(24), 2);
	pack_repository decoded{};
	decoded.catalog = encoded;
	ASSERT_EQ(px_catalog_decode(&decoded, 0, &error), PUBLISHER_OK);
	EXPECT_EQ(decoded.object_count, objects.size());
	EXPECT_EQ(decoded.version_count, 1u);
	px_packed_clear(&decoded);

	auto block = [&](size_t i) {
		size_t offset = 25 + 514 * 44;
		for (size_t j = 0; j < i; ++j) {
			size_t field = 25 + 44 * j + 8;
			for (unsigned k = 0; k < 4; ++k)
				offset += size_t((unsigned char)data[field + k])
					<< (8 * k);
		}
		return offset;
	};
	size_t object = 1 + std::stoul(std::string(info->sha256, 2), 0, 16);
	std::vector<size_t> extra;
	for (size_t i = 0; i < keys.size() && extra.size() < 2; ++i) {
		size_t slot = 1 + std::stoul(keys[i].substr(0, 2), 0, 16);
		if (slot != object && block(slot) > 32768 &&
		    (extra.empty() || keys[i].substr(0, 2) !=
		     keys[extra.front()].substr(0, 2)))
			extra.push_back(i);
	}
	ASSERT_EQ(extra.size(), 2u);
	/* The pack table and version block supply both object routes. */
	{
		publisher_test::HttpServer ranged(root);
		auto serve = [&](size_t start, size_t stop) {
			const std::string span = std::to_string(start) + "-" +
				std::to_string(stop - 1);
			ranged.respond_variant("/catalog.bin", 206,
				with_routes.substr(start, stop - start),
				"Content-Range: bytes " + span + "/" +
				std::to_string(with_routes.size()) + "\r\n",
				"Range: bytes=" + span);
		};
		serve(0, 32768);
		serve(block(257), with_routes.size());
		const char *url = ranged.url.c_str();
		pl_options options{};
		options.repositories = &url;
		options.repository_count = 1;
		pl_packed *packed = nullptr;
		ASSERT_EQ(pl_packed_open(&options, &packed, &error),
			PUBLISHER_OK);
		publisher_release_entry selection{};
		selection.version = entry.id;
		publisher_release_info release{};
		release.entries = &selection;
		release.entry_count = 1;
		pl_record found{};
		ASSERT_EQ(pl_packed_versions(packed, &release, &found, true,
			&error), PUBLISHER_OK) << error.message;
		pl_packed_finish_versions(packed);
		pl_fetch_route payload{}, header{};
		ASSERT_EQ(pl_packed_resolve(packed, info->sha256, 7, 0,
			&payload, &error), PUBLISHER_OK) << error.message;
		ASSERT_EQ(pl_packed_resolve(packed, info->header_sha256, 3, 0,
			&header, &error), PUBLISHER_OK) << error.message;
		EXPECT_EQ(payload.offset, 16000u);
		EXPECT_EQ(header.offset, 16007u);
		EXPECT_EQ(payload.pack, header.pack);
		EXPECT_EQ(ranged.requests("/catalog.bin"), 2u);
		pl_packed_free(&packed);
		publisher_version_free(&found.version);
	}
	/* Reuse a hashed
	 * catalog block across operations, then recover from cache corruption.
	 */
	{
		publisher_test::HttpServer ranged(root);
		auto serve = [&](size_t start, size_t stop) {
			const std::string range = std::to_string(start) + "-" +
				std::to_string(stop - 1);
			ranged.respond_variant("/catalog.bin", 206,
				data.substr(start, stop - start),
				"Content-Range: bytes " + range + "/" +
				std::to_string(data.size()) + "\r\n",
				"Range: bytes=" + range);
		};
		serve(0, 32768);
		serve(block(257), data.size());
		struct Cache {
			std::string digest, body;
		} cached;
		pack_block_cache cache{
			&cached,
			[](void *data, const unsigned char *hash,
			   unsigned char *bytes, size_t size) {
				const auto *value = static_cast<Cache *>(data);
				if (value->body.size() != size ||
				    value->digest.compare(0, 32,
					(const char *)hash, 32))
					return false;
				memcpy(bytes, value->body.data(), size);
				return true;
			},
			[](void *data, const unsigned char *hash,
			   const unsigned char *bytes, size_t size) {
				auto *value = static_cast<Cache *>(data);
				value->digest.assign((const char *)hash, 32);
				value->body.assign((const char *)bytes, size);
			}
		};
		bool wanted[256] = {};
		wanted[std::stoul(std::string(info->version, 2), 0, 16)] = true;
		for (size_t expected : {2u, 3u, 5u}) {
			pack_repository repo{};
			repo.wanted_versions = wanted;
			repo.block_cache = &cache;
			ASSERT_EQ(px_packed_load(&repo, 0, ranged.url.c_str(),
				nullptr, nullptr, &error), PUBLISHER_OK)
				<< error.message;
			ASSERT_NE(repo.index, nullptr);
			publisher_version *version = nullptr;
			size_t size = 0;
			ASSERT_EQ(px_packed_find_version(&repo, info->version,
				&version, &size, &error), PUBLISHER_OK);
			EXPECT_EQ(ranged.requests("/catalog.bin"), expected);
			publisher_version_free(&version);
			px_packed_clear(&repo);
			ASSERT_FALSE(cached.body.empty());
			if (expected == 3)
				cached.body.back() ^= 1;
		}
	}

	for (bool corrupt : {false, true}) {
		publisher_test::HttpServer server(root);
		auto serve = [&](size_t start, size_t end) {
			std::string range = std::to_string(start) + "-" +
				std::to_string(end - 1);
			auto bytes = data.substr(start, end - start);
			if (corrupt && start == block(object))
				bytes.back() ^= 1;
			server.respond_variant("/catalog.bin", 206, bytes,
				"Content-Range: bytes " + range + "/" +
				std::to_string(data.size()) + "\r\n",
				"Range: bytes=" + range);
		};
		serve(0, 32768);
		serve(block(257), block(513));
		ASSERT_GT(block(object), 32768u);
		serve(block(object), block(object + 1));
		pl_options options{};
		const char *url = server.url.c_str();
		options.repositories = &url;
		options.repository_count = 1;
		pl_packed *packed = nullptr;
		ASSERT_EQ(pl_packed_open(&options, &packed, &error),
			PUBLISHER_OK);
		publisher_release_entry selection{};
		selection.version = entry.id;
		publisher_release_info release{};
		release.entries = &selection;
		release.entry_count = 1;
		pl_record found{};
		ASSERT_EQ(pl_packed_versions(packed, &release, &found, true,
			&error), PUBLISHER_OK) << error.message;
		publisher_version_free(&found.version);
		pl_packed_finish_versions(packed);
		pl_fetch_route route{};
		auto resolve = [&] {
			return pl_packed_resolve(packed, info->sha256, 7, 0,
				&route, &error);
		};
		if (corrupt) {
			EXPECT_EQ(resolve(), PUBLISHER_INTEGRITY);
		} else {
			EXPECT_EQ(resolve(), PUBLISHER_OK) << error.message;
			EXPECT_EQ(resolve(), PUBLISHER_OK);
			EXPECT_EQ(route.offset, 16000u);
		}
		for (size_t i : extra) {
			if (corrupt)
				break;
			size_t slot = 1 + std::stoul(keys[i].substr(0, 2), 0, 16);
			serve(block(slot), block(slot + 1));
			EXPECT_EQ(pl_packed_resolve(packed, keys[i].c_str(), 1,
				0, &route, &error), PUBLISHER_OK) << error.message;
			EXPECT_EQ(route.offset, i);
		}
		if (!corrupt)
			EXPECT_EQ(resolve(), PUBLISHER_OK);
		EXPECT_EQ(server.requests("/catalog.bin"), corrupt ? 3u : 5u);
		pl_packed_free(&packed);
	}
}
