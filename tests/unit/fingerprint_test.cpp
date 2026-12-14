#include <publisher/publisher.h>
#include <gtest/gtest.h>
#include <mbedtls/sha256.h>

#include <cstring>
#include <string>
#include <type_traits>

TEST(Fingerprints, ExactNameAndMetadataDigestHexVector)
{
	static_assert(sizeof(publisher_fingerprint_info) == 64,
		"The public identifier has exactly 64 raw bytes");
	static_assert(std::is_trivially_copyable<
		publisher_fingerprint_info>::value, "Caller-owned value");
	publisher_fingerprint_info info = {};
	for (size_t i = 0; i < 32; ++i) {
		info.name_sha256[i] = (unsigned char)i;
		info.metadata_sha256[i] = (unsigned char)(i + 32);
	}
	const char expected[] =
		"000102030405060708090a0b0c0d0e0f"
		"101112131415161718191a1b1c1d1e1f"
		"202122232425262728292a2b2c2d2e2f"
		"303132333435363738393a3b3c3d3e3f";
	char text[PUBLISHER_FINGERPRINT_TEXT_CAPACITY];
	size_t required = 0;
	ASSERT_EQ(PUBLISHER_OK, publisher_fingerprint_encode_into(&info,
		text, sizeof(text), &required, nullptr));
	EXPECT_STREQ(expected, text);
	EXPECT_EQ(required, 129u);
	publisher_fingerprint_info decoded;
	ASSERT_EQ(PUBLISHER_OK,
		publisher_fingerprint_decode(text, &decoded, nullptr));
	EXPECT_EQ(0, memcmp(&info, &decoded, sizeof(info)));
	publisher_buffer *owned = nullptr;
	ASSERT_EQ(PUBLISHER_OK,
		publisher_fingerprint_encode(&info, &owned, nullptr));
	EXPECT_EQ(128u, publisher_buffer_size(owned));
	EXPECT_STREQ(expected, (const char *)publisher_buffer_data(owned));
	publisher_buffer_free(&owned);
}

TEST(Fingerprints, CapacityAndInvalidArgumentsPreserveDestination)
{
	publisher_fingerprint_info info = {};
	char output[130];
	memset(output, '!', sizeof(output));
	size_t required = 0;
	publisher_error error = {};
	EXPECT_EQ(PUBLISHER_CAPACITY, publisher_fingerprint_encode_into(
		&info, nullptr, 0, &required, &error));
	EXPECT_EQ(129u, required);
	EXPECT_EQ(PUBLISHER_CAPACITY, error.status);
	EXPECT_EQ(PUBLISHER_CAPACITY, publisher_fingerprint_encode_into(
		&info, output, 128, &required, &error));
	for (char byte : output)
		EXPECT_EQ('!', byte);
	EXPECT_EQ(PUBLISHER_OK, publisher_fingerprint_encode_into(&info,
		output, 129, &required, &error));
	EXPECT_STREQ(std::string(128, '0').c_str(), output);
	EXPECT_EQ('!', output[129]);
	EXPECT_EQ(PUBLISHER_OK, error.status);
	memset(output, '!', sizeof(output));
	EXPECT_EQ(PUBLISHER_INVALID, publisher_fingerprint_encode_into(
		nullptr, output, sizeof(output), &required, &error));
	EXPECT_EQ(0u, required);
	for (char byte : output)
		EXPECT_EQ('!', byte);
	EXPECT_EQ(PUBLISHER_INVALID, publisher_fingerprint_encode_into(
		&info, nullptr, 1, &required, nullptr));
	EXPECT_EQ(PUBLISHER_INVALID, publisher_fingerprint_encode_into(
		&info, output, sizeof(output), nullptr, nullptr));
	EXPECT_STREQ("capacity", publisher_status_name(PUBLISHER_CAPACITY));
}

TEST(Fingerprints, RejectNoncanonicalTokensAndClearOutputs)
{
	const std::string valid(128, 'a');
	const std::string invalid[] = {"", valid.substr(1), valid + "0",
		"A" + valid.substr(1), "g" + valid.substr(1),
		"pf1." + valid, valid + "\n", " " + valid.substr(1)};
	for (const auto &text : invalid) {
		SCOPED_TRACE(text);
		publisher_fingerprint_info out;
		memset(&out, 0xff, sizeof(out));
		publisher_error error = {};
		EXPECT_EQ(PUBLISHER_INVALID, publisher_fingerprint_decode(
			text.c_str(), &out, &error));
		publisher_fingerprint_info zero = {};
		EXPECT_EQ(0, memcmp(&out, &zero, sizeof(out)));
		EXPECT_EQ(PUBLISHER_INVALID, error.status);
	}
	publisher_fingerprint_info out;
	EXPECT_EQ(PUBLISHER_INVALID,
		publisher_fingerprint_decode(nullptr, &out, nullptr));
	EXPECT_EQ(PUBLISHER_INVALID,
		publisher_fingerprint_decode(valid.c_str(), nullptr, nullptr));
	publisher_buffer *owned = (publisher_buffer *)1;
	EXPECT_EQ(PUBLISHER_INVALID,
		publisher_fingerprint_encode(nullptr, &owned, nullptr));
	EXPECT_EQ(nullptr, owned);
}

TEST(Fingerprints, ValidateNameWithoutMetadataOrKind)
{
	const char name[] = "textures/\xc3\x89.texture";
	publisher_fingerprint_info info = {};
	ASSERT_EQ(0, mbedtls_sha256((const unsigned char *)name,
		sizeof(name) - 1, info.name_sha256, 0));
	EXPECT_EQ(PUBLISHER_OK,
		publisher_fingerprint_validate_name(name, &info, nullptr));
	EXPECT_EQ(PUBLISHER_INTEGRITY,
		publisher_fingerprint_validate_name("other", &info, nullptr));
	for (const char *invalid : {"Textures/x", "a\\b", "../a",
		"a//b", "con.txt", "x.", "\xff", ""})
		EXPECT_EQ(PUBLISHER_INVALID,
			publisher_fingerprint_validate_name(invalid, &info,
				nullptr));
	EXPECT_EQ(PUBLISHER_INVALID,
		publisher_fingerprint_validate_name(name, nullptr, nullptr));
}
