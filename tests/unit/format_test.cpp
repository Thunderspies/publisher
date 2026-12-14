#include <publisher/publisher.h>
#include <gtest/gtest.h>
#include <mbedtls/sha256.h>

#include <cstring>
#include <deque>
#include <string>
#include <vector>

static const char sha[] = "e3b0c44298fc1c149afbf4c8996fb924"
			  "27ae41e4649b934ca495991b7852b855";

TEST(VersionSchema, OnlyPlacementIndependentV1IsAccepted)
{
	const std::string metadata = std::string(
		"{\"encoding\":\"raw\",\"header\":null,"
		"\"logical_md5\":\"d41d8cd98f00b204e9800998ecf8427e\","
		"\"logical_sha256\":\"") + sha + "\",\"name\":\"game.exe\","
		"\"schema\":\"publisher.file-version/1\",\"sha256\":\"" + sha +
		"\",\"size\":0,\"stored_size\":0}\n";
	publisher_version *version = nullptr;
	EXPECT_EQ(PUBLISHER_OK, publisher_version_decode(metadata.data(),
		metadata.size(), nullptr, &version, nullptr));
	publisher_version_free(&version);
	std::string legacy = metadata;
	legacy[legacy.find("file-version/1") + strlen("file-version/")] = '3';
	EXPECT_EQ(PUBLISHER_UNSUPPORTED, publisher_version_decode(legacy.data(),
		legacy.size(), nullptr, &version, nullptr));
	publisher_version_free(&version);
	legacy.replace(legacy.find("\"logical_sha256\""),
		strlen("\"logical_sha256\":\"\",") + strlen(sha), "");
	legacy.insert(legacy.find("\"logical_md5\""), "\"kind\":\"loose\",");
	legacy[legacy.find("file-version/3") + strlen("file-version/")] = '2';
	EXPECT_EQ(PUBLISHER_UNSUPPORTED, publisher_version_decode(legacy.data(),
		legacy.size(), nullptr, &version, nullptr));
	publisher_version_free(&version);
	legacy[legacy.find("file-version/2") + strlen("file-version/")] = '1';
	EXPECT_EQ(PUBLISHER_INTEGRITY, publisher_version_decode(legacy.data(),
		legacy.size(), nullptr, &version, nullptr));
	EXPECT_EQ(nullptr, version);
	publisher_version_free(&version);
}

static const struct {
	const char *label;
	const char *text;
	bool valid;
} utf8_cases[] = {
	{"null", nullptr, false},
	{"empty", "", true},
	{"ascii", "plain", true},
	{"two-byte minimum", "\xc2\x80", true},
	{"two-byte maximum", "\xdf\xbf", true},
	{"three-byte minimum", "\xe0\xa0\x80", true},
	{"before surrogates", "\xed\x9f\xbf", true},
	{"after surrogates", "\xee\x80\x80", true},
	{"three-byte maximum", "\xef\xbf\xbf", true},
	{"four-byte minimum", "\xf0\x90\x80\x80", true},
	{"unicode maximum", "\xf4\x8f\xbf\xbf", true},
	{"stray continuation", "\x80", false},
	{"two-byte overlong", "\xc0\xaf", false},
	{"three-byte overlong", "\xe0\x80\x80", false},
	{"four-byte overlong", "\xf0\x80\x80\x80", false},
	{"first surrogate", "\xed\xa0\x80", false},
	{"last surrogate", "\xed\xbf\xbf", false},
	{"above unicode maximum", "\xf4\x90\x80\x80", false},
	{"invalid lead byte", "\xf5\x80\x80\x80", false},
	{"truncated two-byte", "\xc2", false},
	{"truncated three-byte", "\xe0\xa0", false},
	{"truncated four-byte", "\xf0\x90\x80", false},
	{"invalid continuation", "\xe2(\xa1", false},
};

static publisher_file_info empty_file()
{
	publisher_file_info info = {};
	info.name = "textures/test.texture";
	info.logical_sha256 = sha;
	info.encoding = PUBLISHER_RAW;
	info.sha256 = sha;
	info.logical_md5 = "d41d8cd98f00b204e9800998ecf8427e";
	return info;
}

static const char *version_for(const std::string &name,
	publisher_file_kind = PUBLISHER_LOOSE)
{
	publisher_file_info info = empty_file();
	info.name = name.c_str();
	publisher_buffer *encoded = nullptr;
	EXPECT_EQ(PUBLISHER_OK,
		publisher_version_encode(&info, &encoded, nullptr));
	publisher_version *decoded = nullptr;
	EXPECT_EQ(PUBLISHER_OK, publisher_version_decode(
		publisher_buffer_data(encoded), publisher_buffer_size(encoded),
		nullptr, &decoded, nullptr));
	static std::deque<std::string> values;
	values.emplace_back(publisher_version_info(decoded)->version);
	publisher_version_free(&decoded);
	publisher_buffer_free(&encoded);
	return values.back().c_str();
}

static std::string release_json(const std::string &entries,
	const std::string &archives = "{}",
	const std::string &arguments = "[]", const char *entrypoint = "null")
{
	return "{\"archives\":" + archives + ",\"loose\":" + entries +
		",\"entrypoint\":" + entrypoint +
		",\"name\":\"test\",\"run_arguments\":" + arguments +
		",\"schema\":\"publisher.release/1\"}";
}

static std::string loose_entry_json(const std::string &name)
{
	return "\"" + std::string(version_for(name)) + "\"";
}

TEST(Names, FoldAsciiAndSeparators)
{
	publisher_buffer *name = nullptr;
	publisher_error error = {};
	ASSERT_EQ(PUBLISHER_OK,
		publisher_normalize_name(
			"Textures\\Fancy.texture", &name, &error));
	EXPECT_STREQ("textures/fancy.texture",
		static_cast<const char *>(publisher_buffer_data(name)));
	publisher_buffer_free(&name);
	EXPECT_EQ(nullptr, name);
}

TEST(Names, RejectUnsafeDestinations)
{
	const char *invalid[] = {"../secret", "/absolute", "con.txt",
		"con .txt", "a//b", "a/./b", "a:b", "a/b.", "a\nb"};
	for (const char *text : invalid) {
		publisher_buffer *name = nullptr;
		EXPECT_EQ(PUBLISHER_INVALID,
			publisher_normalize_name(text, &name, nullptr));
		EXPECT_EQ(nullptr, name);
	}
}

TEST(Names, ValidateUtf8Sequences)
{
	for (const auto &test : utf8_cases) {
		SCOPED_TRACE(test.label);
		publisher_buffer *name = nullptr;
		bool valid = test.valid && *test.text;
		EXPECT_EQ(valid ? PUBLISHER_OK : PUBLISHER_INVALID,
			publisher_normalize_name(test.text, &name, nullptr));
		if (valid)
			EXPECT_STREQ(test.text, static_cast<const char *>(
				publisher_buffer_data(name)));
		else
			EXPECT_EQ(nullptr, name);
		publisher_buffer_free(&name);
	}
}

TEST(Names, RejectDeleteCharacterAcrossNameApis)
{
	const char text[] = "file\x7f.bin";
	publisher_buffer *name = nullptr;
	EXPECT_EQ(PUBLISHER_INVALID,
		publisher_normalize_name(text, &name, nullptr));
	EXPECT_EQ(nullptr, name);
	publisher_buffer_free(&name);
	publisher_file_info info = empty_file();
	info.name = text;
	publisher_buffer *encoded = nullptr;
	EXPECT_EQ(PUBLISHER_INVALID,
		publisher_version_encode(&info, &encoded, nullptr));
	EXPECT_EQ(nullptr, encoded);
	publisher_buffer_free(&encoded);
	publisher_fingerprint_info fingerprint = {};
	EXPECT_EQ(PUBLISHER_INVALID, publisher_fingerprint_validate_name(text,
		&fingerprint, nullptr));
}

TEST(Versions, GoldenCanonicalBytesAndBothIdentityHashes)
{
	const char expected[] =
		"{\"encoding\":\"raw\",\"header\":null,"
		"\"logical_md5\":\"d41d8cd98f00b204e9800998ecf8427e\","
		"\"logical_sha256\":\"e3b0c44298fc1c149afbf4c8996fb92427"
		"ae41e4649b934ca495991b7852b855\","
		"\"name\":\"textures/test.texture\","
		"\"schema\":\"publisher.file-version/1\","
		"\"sha256\":\"e3b0c44298fc1c149afbf4c8996fb92427"
		"ae41e4649b934ca495991b7852b855\",\"size\":0,"
		"\"stored_size\":0}\n";
	const char identity[] =
		"1b459e0f06ddb62ca7c8c093ce83aa06"
		"d771baadccb8e8e4370dabc2ee190b74"
		"dc1d0fe7ad25780e7d053cb4de954958"
		"ae909789624c806154a0b23693273efb";
	auto info = empty_file();
	publisher_buffer *encoded = nullptr;
	ASSERT_EQ(PUBLISHER_OK,
		publisher_version_encode(&info, &encoded, nullptr));
	EXPECT_EQ(sizeof(expected) - 1, publisher_buffer_size(encoded));
	EXPECT_STREQ(expected, (const char *)publisher_buffer_data(encoded));
	publisher_version *version = nullptr;
	ASSERT_EQ(PUBLISHER_OK, publisher_version_decode(expected,
		sizeof(expected) - 1, identity, &version, nullptr));
	EXPECT_STREQ(identity, publisher_version_info(version)->version);
	EXPECT_STREQ(sha, publisher_version_info(version)->logical_sha256);
	publisher_version_free(&version);
	std::string wrong_name = identity;
	wrong_name[0] = wrong_name[0] == '0' ? '1' : '0';
	EXPECT_EQ(PUBLISHER_INTEGRITY, publisher_version_decode(expected,
		sizeof(expected) - 1, wrong_name.c_str(), &version, nullptr));
	std::string wrong_metadata = identity;
	wrong_metadata[64] = wrong_metadata[64] == '0' ? '1' : '0';
	EXPECT_EQ(PUBLISHER_INTEGRITY, publisher_version_decode(expected,
		sizeof(expected) - 1, wrong_metadata.c_str(), &version,
		nullptr));
	EXPECT_EQ(nullptr, version);
	publisher_buffer_free(&encoded);
}

TEST(Versions, RejectPlacementAndContradictoryLogicalDigest)
{
	auto info = empty_file();
	publisher_buffer *encoded = nullptr;
	ASSERT_EQ(PUBLISHER_OK,
		publisher_version_encode(&info, &encoded, nullptr));
	std::string expected((const char *)publisher_buffer_data(encoded),
		publisher_buffer_size(encoded));
	publisher_buffer_free(&encoded);
	publisher_version *version = nullptr;
	std::string extra_kind = expected;
	extra_kind.insert(1, "\"kind\":\"asset\",");
	EXPECT_EQ(PUBLISHER_INTEGRITY, publisher_version_decode(
		extra_kind.data(), extra_kind.size(), nullptr, &version,
		nullptr));
	std::string wrong_logical_sha = expected;
	wrong_logical_sha[wrong_logical_sha.find(sha)] = '0';
	EXPECT_EQ(PUBLISHER_INTEGRITY, publisher_version_decode(
		wrong_logical_sha.data(), wrong_logical_sha.size(), nullptr,
		&version, nullptr));
	EXPECT_EQ(nullptr, version);
}

TEST(Versions, CompressedLogicalSha256IsRequired)
{
	const std::string logical(64, 'a');
	auto info = empty_file();
	info.encoding = PUBLISHER_ZLIB;
	info.size = 42;
	info.stored_size = 21;
	info.logical_sha256 = nullptr;
	publisher_buffer *encoded = nullptr;
	EXPECT_EQ(PUBLISHER_INVALID,
		publisher_version_encode(&info, &encoded, nullptr));
	EXPECT_EQ(nullptr, encoded);
	info.logical_sha256 = logical.c_str();
	ASSERT_EQ(PUBLISHER_OK,
		publisher_version_encode(&info, &encoded, nullptr));
	publisher_version *decoded = nullptr;
	ASSERT_EQ(PUBLISHER_OK, publisher_version_decode(
		publisher_buffer_data(encoded), publisher_buffer_size(encoded),
		nullptr, &decoded, nullptr));
	EXPECT_STREQ(logical.c_str(),
		publisher_version_info(decoded)->logical_sha256);
	EXPECT_STREQ(sha, publisher_version_info(decoded)->sha256);
	publisher_version_free(&decoded);
	publisher_buffer_free(&encoded);
}

TEST(Versions, HeaderRecipeJsonAndSignedBoundaries)
{
	for (int64_t adjustment : {INT64_MIN, INT64_MAX}) {
		auto info = empty_file();
		info.size = info.stored_size = 4;
		info.header_sha256 = sha;
		info.header_recipe = {PUBLISHER_HEADER_U32LE, 0, adjustment};
		publisher_buffer *encoded = nullptr;
		ASSERT_EQ(PUBLISHER_OK,
			publisher_version_encode(&info, &encoded, nullptr));
		std::string bytes((const char *)publisher_buffer_data(encoded),
			publisher_buffer_size(encoded));
		EXPECT_NE(std::string::npos, bytes.find(
			"\"header\":{\"recipe\":{\"adjustment\":"));
		EXPECT_NE(std::string::npos,
			bytes.find("\"mode\":\"u32le\"}"));
		publisher_version *version = nullptr;
		ASSERT_EQ(PUBLISHER_OK, publisher_version_decode(bytes.data(),
			bytes.size(), nullptr, &version, nullptr));
		EXPECT_EQ(adjustment,
			publisher_version_info(version)->
				header_recipe.adjustment);
		EXPECT_STREQ(sha,
			publisher_version_info(version)->header_sha256);
		publisher_version_free(&version);
		publisher_buffer_free(&encoded);
		info.size = info.stored_size = 3;
		EXPECT_EQ(PUBLISHER_INVALID,
			publisher_version_encode(&info, &encoded, nullptr));
	}
}

TEST(Versions, UnsignedCountsRetainFullPrecision)
{
	auto info = empty_file();
	info.size = info.stored_size = UINT64_MAX;
	publisher_buffer *encoded = nullptr;
	ASSERT_EQ(PUBLISHER_OK,
		publisher_version_encode(&info, &encoded, nullptr));
	publisher_version *version = nullptr;
	ASSERT_EQ(PUBLISHER_OK, publisher_version_decode(
		publisher_buffer_data(encoded), publisher_buffer_size(encoded),
		nullptr, &version, nullptr));
	EXPECT_EQ(UINT64_MAX, publisher_version_info(version)->size);
	EXPECT_EQ(UINT64_MAX, publisher_version_info(version)->stored_size);
	publisher_version_free(&version);
	publisher_buffer_free(&encoded);
}

TEST(Versions, CanonicalRoundTripAndExactIdentity)
{
	publisher_file_info info = empty_file();
	publisher_buffer *encoded = nullptr;
	publisher_version *version = nullptr;
	publisher_error error = {};
	ASSERT_EQ(
		PUBLISHER_OK, publisher_version_encode(&info, &encoded, &error))
		<< error.message;
	std::string bytes(
		static_cast<const char *>(publisher_buffer_data(encoded)),
		publisher_buffer_size(encoded));
	EXPECT_EQ('\n', bytes.back());
	EXPECT_NE(std::string::npos,
		bytes.find("\"schema\":\"publisher.file-version/1\""));
	ASSERT_EQ(
		PUBLISHER_OK, publisher_version_decode(bytes.data(),
				      bytes.size(), nullptr, &version, &error))
		<< error.message;
	const publisher_file_info *decoded = publisher_version_info(version);
	ASSERT_NE(nullptr, decoded);
	EXPECT_STREQ(info.name, decoded->name);
	EXPECT_EQ(128u, strlen(decoded->version));
	publisher_version *again = nullptr;
	EXPECT_EQ(PUBLISHER_OK,
		publisher_version_decode(bytes.data(), bytes.size(),
			decoded->version, &again, &error));
	publisher_version_free(&again);
	EXPECT_EQ(PUBLISHER_INTEGRITY,
		publisher_version_decode(
			bytes.data(), bytes.size(),
			version_for("other", PUBLISHER_ASSET),
			&again, &error));
	EXPECT_EQ(nullptr, again);
	bytes.insert(0, " ");
	EXPECT_EQ(PUBLISHER_INTEGRITY,
		publisher_version_decode(
			bytes.data(), bytes.size(), nullptr, &again, &error));
	publisher_version_free(&version);
	publisher_buffer_free(&encoded);
}

TEST(Versions, RejectContradictoryMetadata)
{
	publisher_file_info info = empty_file();
	publisher_buffer *encoded = nullptr;
	info.encoding = PUBLISHER_ZLIB;
	EXPECT_EQ(PUBLISHER_INVALID,
		publisher_version_encode(&info, &encoded, nullptr));
	info.encoding = PUBLISHER_RAW;
	info.stored_size = 1;
	EXPECT_EQ(PUBLISHER_INVALID,
		publisher_version_encode(&info, &encoded, nullptr));
}

TEST(Versions, HeaderBytesAndRecipeParticipateInIdentity)
{
	publisher_file_info info = empty_file();
	info.size = info.stored_size = 8;
	info.header_size = 4;
	info.header_sha256 = sha;
	info.header_recipe = {PUBLISHER_HEADER_PREFIX, 4, 0};
	std::string identities[3];
	for (size_t i = 0; i < 3; ++i) {
		if (i == 1)
			info.header_recipe = {PUBLISHER_HEADER_U32LE, 0, 4};
		std::string other_hash(64, '1');
		if (i == 2)
			info.header_sha256 = other_hash.c_str();
		publisher_buffer *encoded = nullptr;
		ASSERT_EQ(PUBLISHER_OK,
			publisher_version_encode(&info, &encoded, nullptr));
		publisher_version *version = nullptr;
		ASSERT_EQ(PUBLISHER_OK, publisher_version_decode(
			publisher_buffer_data(encoded),
			publisher_buffer_size(encoded), nullptr, &version,
			nullptr));
		identities[i] = publisher_version_info(version)->version;
		publisher_fingerprint_info fingerprint = {};
		ASSERT_EQ(PUBLISHER_OK, publisher_fingerprint_decode(
			identities[i].c_str(), &fingerprint, nullptr));
		EXPECT_EQ(strlen(identities[i].c_str()), 128u);
		EXPECT_EQ(publisher_version_info(version)->header_recipe.mode,
			info.header_recipe.mode);
		if (i) {
			publisher_version *wrong = nullptr;
			EXPECT_EQ(PUBLISHER_INTEGRITY, publisher_version_decode(
				publisher_buffer_data(encoded),
				publisher_buffer_size(encoded),
				identities[0].c_str(),
				&wrong, nullptr));
			EXPECT_EQ(wrong, nullptr);
		}
		publisher_version_free(&version);
		publisher_buffer_free(&encoded);
	}
	EXPECT_NE(identities[0], identities[1]);
	EXPECT_NE(identities[1], identities[2]);
}

TEST(Versions, EmptyHeadersKeepTheirConcreteRecipeIdentity)
{
	std::string identities[3];
	for (int mode = PUBLISHER_HEADER_NONE;
		mode <= PUBLISHER_HEADER_PREFIX; ++mode) {
		publisher_file_info info = empty_file();
		info.header_recipe.mode = (publisher_header_mode)mode;
		if (mode != PUBLISHER_HEADER_NONE)
			info.header_sha256 = sha;
		publisher_buffer *encoded = nullptr;
		ASSERT_EQ(PUBLISHER_OK,
			publisher_version_encode(&info, &encoded, nullptr));
		publisher_version *version = nullptr;
		ASSERT_EQ(PUBLISHER_OK, publisher_version_decode(
			publisher_buffer_data(encoded),
			publisher_buffer_size(encoded), nullptr, &version,
			nullptr));
		const auto *actual = publisher_version_info(version);
		identities[mode] = actual->version;
		if (mode == PUBLISHER_HEADER_NONE)
			EXPECT_EQ(actual->header_sha256, nullptr);
		else
			EXPECT_STREQ(actual->header_sha256, sha);
		EXPECT_EQ(actual->header_size, 0u);
		EXPECT_EQ(actual->header_recipe.mode, mode);
		publisher_fingerprint_info fingerprint = {};
		ASSERT_EQ(PUBLISHER_OK, publisher_fingerprint_decode(
			actual->version, &fingerprint, nullptr));
		EXPECT_EQ(strlen(actual->version), 128u);
		publisher_version_free(&version);
		publisher_buffer_free(&encoded);
	}
	EXPECT_NE(identities[0], identities[1]);
	EXPECT_NE(identities[1], identities[2]);
	EXPECT_NE(identities[0], identities[2]);
}

TEST(Versions, MalformedHeaderChecksumIsIntegrityFailure)
{
	publisher_file_info info = empty_file();
	info.size = info.stored_size = 8;
	info.header_size = 4;
	info.header_sha256 = sha;
	info.header_recipe = {PUBLISHER_HEADER_PREFIX, 4, 0};
	publisher_buffer *encoded = nullptr;
	ASSERT_EQ(PUBLISHER_OK,
		publisher_version_encode(&info, &encoded, nullptr));
	std::string bytes((const char *)publisher_buffer_data(encoded),
		publisher_buffer_size(encoded));
	publisher_buffer_free(&encoded);
	size_t start = bytes.find("\"sha256\":\"",
		bytes.find("\"header\""));
	ASSERT_NE(start, std::string::npos);
	bytes[start + strlen("\"sha256\":\"")] = 'A';
	publisher_version *version = (publisher_version *)1;
	EXPECT_EQ(PUBLISHER_INTEGRITY, publisher_version_decode(bytes.data(),
		bytes.size(), nullptr, &version, nullptr));
	EXPECT_EQ(version, nullptr);
}

TEST(Versions, SizesAndMd5ParticipateInMetadataIdentity)
{
	publisher_file_info info = empty_file();
	std::string identity;
	for (size_t i = 0; i < 2; ++i) {
		if (i) {
			info.size = info.stored_size = 7;
			info.logical_md5 = "00000000000000000000000000000000";
		}
		publisher_buffer *encoded = nullptr;
		ASSERT_EQ(PUBLISHER_OK,
			publisher_version_encode(&info, &encoded, nullptr));
		publisher_version *version = nullptr;
		ASSERT_EQ(PUBLISHER_OK, publisher_version_decode(
			publisher_buffer_data(encoded),
			publisher_buffer_size(encoded), nullptr, &version,
			nullptr));
		if (!i)
			identity = publisher_version_info(version)->version;
		else
			EXPECT_STRNE(publisher_version_info(version)->version,
				identity.c_str());
		publisher_version_free(&version);
		publisher_buffer_free(&encoded);
	}
}

TEST(Releases, WriteGroupedFingerprintLists)
{
	publisher_release_entry entries[] = {
		{"textures/test.texture",
			version_for("textures/test.texture", PUBLISHER_ASSET),
			PUBLISHER_ASSET, "piggs/assets.hogg"},
		{"game.exe", version_for("game.exe"), PUBLISHER_LOOSE,
			nullptr}};
	const char *archives[] = {"piggs/empty.hogg"};
	publisher_release_info info = {"test", entries, 2, archives, 1,
		nullptr, nullptr, 0};
	publisher_buffer *encoded = nullptr;
	ASSERT_EQ(PUBLISHER_OK,
		publisher_release_encode(&info, &encoded, nullptr));
	std::string bytes((const char *)publisher_buffer_data(encoded),
		publisher_buffer_size(encoded));
	EXPECT_NE(std::string::npos, bytes.find(
		"\"archives\":{\"piggs/assets.hogg\":[\"" +
		std::string(entries[0].version) +
		"\"],\"piggs/empty.hogg\":[]}"));
	EXPECT_NE(std::string::npos, bytes.find("\"loose\":[\"" +
		std::string(entries[1].version) + "\"]"));
	EXPECT_EQ(std::string::npos, bytes.find("\"kind\""));
	EXPECT_EQ(std::string::npos, bytes.find("textures/test.texture"));
	EXPECT_EQ(std::string::npos, bytes.find("\"entries\""));
	publisher_buffer_free(&encoded);
}

TEST(Releases, RejectExperimentalReleaseSchema)
{
	std::string document = release_json("[]");
	document[document.find("release/1") + strlen("release/")] = '2';
	publisher_release *release = nullptr;
	EXPECT_EQ(PUBLISHER_UNSUPPORTED, publisher_release_decode(
		document.data(), document.size(), &release, nullptr));
	EXPECT_EQ(nullptr, release);
}

TEST(Releases, EncodeNeedsOnlyFingerprintsAndPlacement)
{
	publisher_release_entry entry = {};
	entry.version = version_for("game.exe");
	publisher_release_info info = {"minimal", &entry, 1, nullptr, 0,
		"game.exe", nullptr, 0};
	publisher_buffer *bytes = nullptr;
	ASSERT_EQ(PUBLISHER_OK,
		publisher_release_encode(&info, &bytes, nullptr));
	publisher_release *release = nullptr;
	ASSERT_EQ(PUBLISHER_OK, publisher_release_decode(
		publisher_buffer_data(bytes), publisher_buffer_size(bytes),
		&release, nullptr));
	EXPECT_EQ(PUBLISHER_LOOSE,
		publisher_release_info_get(release)->entries[0].kind);
	publisher_release_free(&release);
	publisher_buffer_free(&bytes);
	entry.archive = "piggs/assets.hogg";
	info.entrypoint = nullptr;
	ASSERT_EQ(PUBLISHER_OK,
		publisher_release_encode(&info, &bytes, nullptr));
	ASSERT_EQ(PUBLISHER_OK, publisher_release_decode(
		publisher_buffer_data(bytes), publisher_buffer_size(bytes),
		&release, nullptr));
	EXPECT_EQ(PUBLISHER_ASSET,
		publisher_release_info_get(release)->entries[0].kind);
	publisher_release_free(&release);
	publisher_buffer_free(&bytes);
}

TEST(Releases, RejectFingerprintNameMismatchWithoutResolvingKind)
{
	publisher_release_entry entry = {"game.exe", version_for("other.exe"),
		PUBLISHER_LOOSE, nullptr};
	publisher_release_info info = {"test", &entry, 1, nullptr, 0, nullptr,
		nullptr, 0};
	publisher_buffer *out = nullptr;
	EXPECT_EQ(PUBLISHER_INVALID,
		publisher_release_encode(&info, &out, nullptr));
	entry.version = version_for("game.exe", PUBLISHER_ASSET);
	EXPECT_EQ(PUBLISHER_OK,
		publisher_release_encode(&info, &out, nullptr));
	publisher_buffer_free(&out);
}

TEST(Releases, CompleteReferencesRoundTripWithoutDescriptors)
{
	publisher_release_entry entries[] = {
		{"textures/new.texture",
			version_for("textures/new.texture", PUBLISHER_ASSET),
			PUBLISHER_ASSET,
			"piggs/assets.hogg"},
		{"game.exe", version_for("game.exe"), PUBLISHER_LOOSE,
			nullptr}};
	const char *archives[] = {"piggs/assets.hogg", "piggs/empty.hogg"};
	const char *args[] = {"-fullscreen", "literal space"};
	publisher_release_info info = {
		"mod001", entries, 2, archives, 2, "game.exe", args, 2};
	publisher_buffer *encoded = nullptr;
	publisher_release *release = nullptr;
	publisher_error error = {};
	ASSERT_EQ(
		PUBLISHER_OK, publisher_release_encode(&info, &encoded, &error))
		<< error.message;
	ASSERT_EQ(PUBLISHER_OK,
		publisher_release_decode(publisher_buffer_data(encoded),
			publisher_buffer_size(encoded), &release, &error))
		<< error.message;
	const auto *actual = publisher_release_info_get(release);
	ASSERT_NE(nullptr, actual);
	EXPECT_EQ(2u, actual->entry_count);
	EXPECT_EQ(2u, actual->archive_count);
	EXPECT_STREQ("game.exe", actual->entrypoint);
	EXPECT_STREQ("literal space", actual->run_arguments[1]);
	publisher_release_free(&release);
	publisher_buffer_free(&encoded);
}

TEST(Releases, DecodePreservesReceivedCollectionsAndOwnsStrings)
{
	std::string z = version_for("textures/z.texture", PUBLISHER_ASSET);
	std::string a = version_for("bin/a.bin", PUBLISHER_ASSET);
	std::string game = version_for("game.exe");
	std::string bytes = release_json("[\"" + game + "\"]",
		"{\"piggs/b.hogg\":[\"" + z + "\"],\"piggs/a.hogg\":[\"" + a +
		"\"]}", "[\"\",\"-fullscreen\",\"literal space\",\"-last\"]",
		"\"game.exe\"");
	publisher_release *release = nullptr;
	publisher_error error = {};
	ASSERT_EQ(PUBLISHER_OK, publisher_release_decode(bytes.data(),
		bytes.size(), &release, &error)) << error.message;
	bytes.assign(bytes.size(), 'x');
	const auto *actual = publisher_release_info_get(release);
	ASSERT_NE(nullptr, actual);
	ASSERT_EQ(3u, actual->entry_count);
	EXPECT_EQ(z.substr(0, 64), actual->entries[0].name);
	EXPECT_EQ(PUBLISHER_ASSET, actual->entries[0].kind);
	EXPECT_STREQ("piggs/b.hogg", actual->entries[0].archive);
	EXPECT_STREQ(version_for("textures/z.texture", PUBLISHER_ASSET),
		actual->entries[0].version);
	EXPECT_EQ(a.substr(0, 64), actual->entries[1].name);
	EXPECT_EQ(PUBLISHER_ASSET, actual->entries[1].kind);
	EXPECT_STREQ("piggs/a.hogg", actual->entries[1].archive);
	EXPECT_EQ(game.substr(0, 64), actual->entries[2].name);
	EXPECT_EQ(PUBLISHER_LOOSE, actual->entries[2].kind);
	EXPECT_EQ(nullptr, actual->entries[2].archive);
	ASSERT_EQ(2u, actual->archive_count);
	EXPECT_STREQ("piggs/b.hogg", actual->archives[0]);
	EXPECT_STREQ("piggs/a.hogg", actual->archives[1]);
	EXPECT_STREQ("game.exe", actual->entrypoint);
	ASSERT_EQ(4u, actual->run_argument_count);
	EXPECT_STREQ("", actual->run_arguments[0]);
	EXPECT_STREQ("-fullscreen", actual->run_arguments[1]);
	EXPECT_STREQ("literal space", actual->run_arguments[2]);
	EXPECT_STREQ("-last", actual->run_arguments[3]);
	publisher_release_free(&release);
	EXPECT_EQ(nullptr, release);
}

TEST(Releases, RejectMalformedCollectionElements)
{
	const char *invalid[] = {"null", "false", "123", "\"te\\u0000xt\"",
		"[]", "[{}]", "{}", "{\"nested\":[1,2]}"};
	for (size_t collection = 0; collection < 3; ++collection) {
		SCOPED_TRACE(collection);
		for (const char *element : invalid) {
			SCOPED_TRACE(element);
			std::string entries =
				"[" + loose_entry_json("game.exe");
			std::string archives = "{\"piggs/a.hogg\":[]";
			std::string arguments = "[\"first\"";
			if (collection == 0)
				entries += std::string(",") + element;
			else if (collection == 1)
				archives += ",\"piggs/invalid.hogg\":[" +
					std::string(element) + "]";
			else
				arguments += std::string(",") + element;
			entries += "," + loose_entry_json("other.exe") + "]";
			archives += ",\"piggs/b.hogg\":[]}";
			arguments += ",\"last\"]";
			std::string bytes = release_json(entries, archives,
				arguments, "\"game.exe\"");
			publisher_release *release =
				reinterpret_cast<publisher_release *>(1);
			EXPECT_EQ(PUBLISHER_INTEGRITY,
				publisher_release_decode(bytes.data(),
					bytes.size(), &release, nullptr));
			ASSERT_EQ(nullptr, release);
			publisher_release_free(&release);
		}
	}
}

TEST(Releases, LargeCompleteReferencesRoundTrip)
{
	std::string entries = "[";
	for (size_t i = 0; i < 100001; ++i) {
		if (i)
			entries += ',';
		entries += loose_entry_json("files/item" + std::to_string(i));
	}
	std::string bytes = release_json(entries + "]");
	publisher_release *release = nullptr;
	publisher_error error = {};
	ASSERT_EQ(PUBLISHER_OK, publisher_release_decode(bytes.data(),
		bytes.size(), &release, &error)) << error.message;
	const auto *actual = publisher_release_info_get(release);
	ASSERT_NE(nullptr, actual);
	ASSERT_EQ(100001u, actual->entry_count);
	EXPECT_STREQ(version_for("files/item0"), actual->entries[0].version);
	EXPECT_STREQ(version_for("files/item50000"),
		actual->entries[50000].version);
	EXPECT_STREQ(version_for("files/item100000"),
		actual->entries[100000].version);
	publisher_buffer *encoded = nullptr;
	ASSERT_EQ(PUBLISHER_OK,
		publisher_release_encode(actual, &encoded, &error))
		<< error.message;
	publisher_release_free(&release);
	ASSERT_EQ(PUBLISHER_OK, publisher_release_decode(
		publisher_buffer_data(encoded), publisher_buffer_size(encoded),
		&release, &error)) << error.message;
	actual = publisher_release_info_get(release);
	ASSERT_EQ(100001u, actual->entry_count);
	for (size_t i = 1; i < actual->entry_count; ++i)
		EXPECT_LT(std::strcmp(actual->entries[i - 1].version,
			actual->entries[i].version), 0);
	publisher_release_free(&release);
	publisher_buffer_free(&encoded);
}

TEST(Releases, LargeEffectiveArchiveCollectionsRoundTrip)
{
	std::vector<std::string> names;
	std::vector<const char *> archives;
	for (size_t i = 100001; i; --i)
		names.push_back("piggs/" + std::to_string(i) + ".hogg");
	for (const auto &name : names)
		archives.push_back(name.c_str());
	publisher_release_entry entry = {"bin/test.bin",
		version_for("bin/test.bin", PUBLISHER_ASSET),
		PUBLISHER_ASSET, "piggs/entry.hogg"};
	publisher_release_info info = {"large", &entry, 1, archives.data(),
		archives.size(), nullptr, nullptr, 0};
	publisher_buffer *encoded = nullptr;
	publisher_error error{};
	ASSERT_EQ(PUBLISHER_OK,
		publisher_release_encode(&info, &encoded, &error))
		<< error.message;
	publisher_release *release = nullptr;
	ASSERT_EQ(PUBLISHER_OK, publisher_release_decode(
		publisher_buffer_data(encoded), publisher_buffer_size(encoded),
		&release, &error)) << error.message;
	const auto *actual = publisher_release_info_get(release);
	ASSERT_EQ(actual->archive_count, 100002u);
	EXPECT_STREQ(actual->archives[0], "piggs/1.hogg");
	EXPECT_STREQ(actual->archives[100001], "piggs/entry.hogg");
	publisher_release_free(&release);
	publisher_buffer_free(&encoded);
}

TEST(Releases, RejectDuplicateArchiveGroups)
{
	std::string bytes = release_json("[]",
		"{\"piggs/repeated.hogg\":[],\"piggs/repeated.hogg\":[]}");
	publisher_release *release = nullptr;
	EXPECT_EQ(PUBLISHER_INTEGRITY, publisher_release_decode(bytes.data(),
		bytes.size(), &release, nullptr));
	EXPECT_EQ(nullptr, release);
}

TEST(Releases, RejectDuplicateNameDigestsAcrossGroups)
{
	std::string first = version_for("game.exe");
	std::string second = version_for("game.exe", PUBLISHER_ASSET);
	std::string bytes = release_json("[\"" + first + "\"]",
		"{\"piggs/assets.hogg\":[\"" + second + "\"]}");
	publisher_release *release = nullptr;
	EXPECT_EQ(PUBLISHER_INTEGRITY, publisher_release_decode(bytes.data(),
		bytes.size(), &release, nullptr));
	EXPECT_EQ(nullptr, release);
}

TEST(Releases, RejectOverflowingCollectionsBeforeReadingArrays)
{
	publisher_release_entry entry = {"game.exe", version_for("game.exe"),
		PUBLISHER_LOOSE, nullptr};
	const char *archive = "piggs/assets.hogg";
	publisher_release_info info = {"overflow", &entry, 1, &archive, 1,
		nullptr, nullptr, 0};
	const size_t counts[][2] = {
		{SIZE_MAX / sizeof(entry) + 1, 1},
		{1, SIZE_MAX / sizeof(archive) + 1},
		{SIZE_MAX / sizeof(entry), SIZE_MAX / sizeof(archive)}
	};
	for (const auto &count : counts) {
		info.entry_count = count[0];
		info.archive_count = count[1];
		publisher_buffer *encoded = nullptr;
		EXPECT_EQ(PUBLISHER_INVALID,
			publisher_release_encode(&info, &encoded, nullptr));
		EXPECT_EQ(encoded, nullptr);
		publisher_buffer_free(&encoded);
	}
}

TEST(Releases, RetainDecodedDocumentByteBudget)
{
	std::string bytes = release_json("[]");
	bytes.resize(256u * 1024u * 1024u, ' ');
	publisher_release *release = nullptr;
	publisher_error error{};
	ASSERT_EQ(PUBLISHER_OK, publisher_release_decode(bytes.data(),
		bytes.size(), &release, &error)) << error.message;
	publisher_release_free(&release);
	bytes += ' ';
	EXPECT_EQ(PUBLISHER_INTEGRITY, publisher_release_decode(bytes.data(),
		bytes.size(), &release, &error));
	EXPECT_EQ(release, nullptr);
}

TEST(Releases, RetainCanonicalDocumentByteBudget)
{
	publisher_release_entry entry = {"game.exe", version_for("game.exe"),
		PUBLISHER_LOOSE, nullptr};
	std::string argument(65535, 'x');
	std::vector<const char *> arguments(4096, argument.c_str());
	publisher_release_info info = {"large", &entry, 1, nullptr, 0,
		"game.exe", arguments.data(), arguments.size()};
	publisher_buffer *encoded = nullptr;
	publisher_error error{};
	EXPECT_EQ(PUBLISHER_INVALID,
		publisher_release_encode(&info, &encoded, &error));
	EXPECT_EQ(encoded, nullptr);
	EXPECT_NE(std::string(error.message).find("size limit"),
		std::string::npos);
}

TEST(Releases, ValidateLiteralArgumentUtf8)
{
	publisher_release_entry entry = {
		"game.exe", version_for("game.exe"), PUBLISHER_LOOSE, nullptr};
	for (const auto &test : utf8_cases) {
		SCOPED_TRACE(test.label);
		const char *args[] = {test.text};
		publisher_release_info info = {
			"test", &entry, 1, nullptr, 0, "game.exe", args, 1};
		publisher_buffer *encoded = nullptr;
		ASSERT_EQ(test.valid ? PUBLISHER_OK : PUBLISHER_INVALID,
			publisher_release_encode(&info, &encoded, nullptr));
		if (test.valid) {
			publisher_release *release = nullptr;
			ASSERT_EQ(PUBLISHER_OK, publisher_release_decode(
				publisher_buffer_data(encoded),
				publisher_buffer_size(encoded), &release,
				nullptr));
			const auto *actual =
				publisher_release_info_get(release);
			ASSERT_EQ(1u, actual->run_argument_count);
			EXPECT_STREQ(test.text, actual->run_arguments[0]);
			publisher_release_free(&release);
		} else {
			EXPECT_EQ(nullptr, encoded);
		}
		publisher_buffer_free(&encoded);
	}
}

TEST(Releases, LimitLiteralArgumentsByUtf8Bytes)
{
	publisher_release_entry entry = {
		"game.exe", version_for("game.exe"), PUBLISHER_LOOSE, nullptr};
	std::string argument;
	for (size_t i = 0; i < 21845; ++i)
		argument += "\xe9\x9b\xaa";
	for (size_t extra = 0; extra < 2; ++extra) {
		SCOPED_TRACE(argument.size());
		const char *args[] = {argument.c_str()};
		publisher_release_info info = {
			"test", &entry, 1, nullptr, 0, "game.exe", args, 1};
		publisher_buffer *encoded = nullptr;
		EXPECT_EQ(extra ? PUBLISHER_INVALID : PUBLISHER_OK,
			publisher_release_encode(&info, &encoded, nullptr));
		if (extra)
			EXPECT_EQ(nullptr, encoded);
		publisher_buffer_free(&encoded);
		argument += 'a';
	}
}

TEST(Releases, RejectDuplicateNamesButAllowAncestorNames)
{
	publisher_release_entry entries[] = {
		{"a", version_for("a"), PUBLISHER_LOOSE, nullptr},
		{"a/b", version_for("a/b"), PUBLISHER_LOOSE, nullptr}};
	publisher_release_info info = {
		"test", entries, 2, nullptr, 0, nullptr, nullptr, 0};
	publisher_buffer *out = nullptr;
	EXPECT_EQ(PUBLISHER_OK,
		publisher_release_encode(&info, &out, nullptr));
	publisher_buffer_free(&out);
	entries[1].name = "a";
	entries[1].version = version_for("a");
	EXPECT_EQ(PUBLISHER_CONFLICT,
		publisher_release_encode(&info, &out, nullptr));
	EXPECT_EQ(nullptr, out);
}

TEST(Releases, AllowAncestorBeyondAdjacentSortedEntry)
{
	publisher_release_entry entries[] = {
		{"a", version_for("a"), PUBLISHER_LOOSE, nullptr},
		{"a-middle", version_for("a-middle"), PUBLISHER_LOOSE, nullptr},
		{"a/b", version_for("a/b"), PUBLISHER_LOOSE, nullptr}};
	publisher_release_info info = {
		"test", entries, 3, nullptr, 0, nullptr, nullptr, 0};
	publisher_buffer *out = nullptr;
	EXPECT_EQ(PUBLISHER_OK,
		publisher_release_encode(&info, &out, nullptr));
	publisher_buffer_free(&out);
}

TEST(Releases, AllowPhysicalArchiveAncestorBeyondAdjacentEntry)
{
	publisher_release_entry entries[] = {
		{"resource", version_for("resource", PUBLISHER_ASSET),
			PUBLISHER_ASSET, "a.hogg"},
		{"a.hogg-middle", version_for("a.hogg-middle"),
			PUBLISHER_LOOSE, nullptr},
		{"a.hogg/b", version_for("a.hogg/b"), PUBLISHER_LOOSE,
			nullptr}};
	publisher_release_info info = {
		"test", entries, 3, nullptr, 0, nullptr, nullptr, 0};
	publisher_buffer *out = nullptr;
	EXPECT_EQ(PUBLISHER_OK,
		publisher_release_encode(&info, &out, nullptr));
	publisher_buffer_free(&out);
}

TEST(Versions, RejectDuplicateAndUnknownFields)
{
	publisher_file_info info = empty_file();
	publisher_buffer *encoded = nullptr;
	ASSERT_EQ(PUBLISHER_OK,
		publisher_version_encode(&info, &encoded, nullptr));
	std::string bytes(
		static_cast<const char *>(publisher_buffer_data(encoded)),
		publisher_buffer_size(encoded));
	publisher_buffer_free(&encoded);
	for (const char *field : {"\"name\":\"other\",", "\"extra\":1,"}) {
		std::string invalid = bytes;
		invalid.insert(1, field);
		publisher_version *version = nullptr;
		EXPECT_EQ(PUBLISHER_INTEGRITY,
			publisher_version_decode(invalid.data(), invalid.size(),
				nullptr, &version, nullptr));
		EXPECT_EQ(nullptr, version);
	}
}
