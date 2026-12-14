#ifndef PUBLISHER_TEST_FINGERPRINT_SUPPORT_HPP
#define PUBLISHER_TEST_FINGERPRINT_SUPPORT_HPP

#include <publisher/publisher.h>
#include <string>

namespace publisher_test {

/* Create a real empty-file identity without publishing metadata or objects. */
inline std::string empty_fingerprint(const char *name)
{
	publisher_file_info info = {};
	info.name = name;
	info.sha256 = "e3b0c44298fc1c149afbf4c8996fb92427"
		"ae41e4649b934ca495991b7852b855";
	info.logical_sha256 = info.sha256;
	info.logical_md5 = "d41d8cd98f00b204e9800998ecf8427e";
	publisher_buffer *encoded = nullptr;
	publisher_version *version = nullptr;
	publisher_status status = publisher_version_encode(&info, &encoded,
		nullptr);
	if (status == PUBLISHER_OK)
		status = publisher_version_decode(
			publisher_buffer_data(encoded),
			publisher_buffer_size(encoded), nullptr, &version,
			nullptr);
	std::string result = status == PUBLISHER_OK ?
		publisher_version_info(version)->version : "";
	publisher_version_free(&version);
	publisher_buffer_free(&encoded);
	return result;
}

} /* namespace publisher_test */

#endif
