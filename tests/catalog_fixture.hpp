#ifndef PUBLISHER_TEST_CATALOG_FIXTURE_HPP
#define PUBLISHER_TEST_CATALOG_FIXTURE_HPP

#include "support.hpp"
#include <utility>

namespace publisher_test {

struct CatalogPack {
	std::string digest;
	uint64_t size;
	bool base;
};

struct CatalogObject {
	std::string digest;
	size_t pack;
	uint64_t offset;
	uint64_t size;
};

inline std::string catalog_fixture(const std::vector<CatalogPack> &packs,
	const std::vector<CatalogObject> &objects,
	const std::vector<std::pair<std::string, std::string>> &versions = {},
	const std::vector<std::string> &retired = {})
{
	std::string bytes("\x89PCAT\r\n\x01", 8);
	for (uint64_t count : {packs.size(), objects.size(), versions.size(),
	     retired.size()})
		for (unsigned int shift = 0; shift < 32; shift += 8)
			bytes.push_back(static_cast<char>(count >> shift));
	bytes.push_back(0);
	auto number = [&](uint64_t value) {
		while (value >= 128) {
			bytes.push_back(static_cast<char>((value & 127) | 128));
			value >>= 7;
		}
		bytes.push_back(static_cast<char>(value));
	};
	auto digest = [&](const std::string &hex) {
		for (size_t i = 0; i < hex.size(); i += 2)
			bytes.push_back(static_cast<char>(
				std::stoi(hex.substr(i, 2), nullptr, 16)));
	};
	for (const auto &pack : packs) {
		digest(pack.digest);
		number(pack.size);
		number(pack.base);
	}
	for (const auto &object : objects) {
		digest(object.digest);
		number(object.pack);
		number(object.offset);
		number(object.size);
	}
	for (const auto &version : versions) {
		digest(version.first);
		number(version.second.size());
		bytes += version.second;
	}
	for (const auto &version : retired)
		digest(version);
	return bytes;
}

}
#endif
