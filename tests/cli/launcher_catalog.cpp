#include "../support.hpp"
#include "../../launcher/catalog.h"
#include <gtest/gtest.h>
#include <cstring>

class LauncherCatalog : public testing::Test {
protected:
	publisher_test::TemporaryDirectory temporary;
	publisher_test::HttpServer server{temporary.path};
	pl_catalog catalog{};
	publisher_error error{};
	publisher_buffer *bytes = nullptr;

	void TearDown() override
	{
		pl_catalog_free(&catalog);
		publisher_buffer_free(&bytes);
	}
};

TEST_F(LauncherCatalog, ReadsWinningChannelCardsWithoutFetchingSnapshots)
{
	server.redirect("/first", "/nested/index.json");
	server.respond("/nested/index.json", 200,
		R"({"schema":"publisher.launcher-index/1",
		"file_repositories":["../primary"],
		"channels":{"live":"channel","missing":"missing?token=secret"},
		"snapshots":{"preview":"snapshot"}})");
	server.respond("/second", 200,
		R"({"schema":"publisher.launcher-index/1",
		"file_repositories":["/mirror"],
		"channels":{"live":"/shadow","plain":"/plain"}})");
	server.redirect("/nested/channel", "/channels/stable.json");
	server.respond("/channels/stable.json", 200,
		R"({"schema":"publisher.channel/1","release":"stable",
		"display":{"name":"Live Server",
		"icon":{"url":"HTTPS://example.invalid/icon.png",
		"refresh_seconds":42}}})");
	server.respond("/plain", 200,
		R"({"schema":"publisher.channel/1","release":"stable"})");
	const auto first = server.url + "/first";
	const auto second = server.url + "/second";
	const char *locations[] = {first.c_str(), second.c_str()};
	ASSERT_EQ(pl_catalog_read(locations, 2, nullptr, nullptr, &catalog,
		&error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(catalog.index.channel_count, 3u);
	ASSERT_EQ(catalog.index.repository_count, 2u);
	EXPECT_EQ(catalog.index.repositories[0], server.url + "/primary");
	EXPECT_EQ(catalog.index.repositories[1], server.url + "/mirror");
	EXPECT_STREQ(catalog.index.channels[0].name, "live");
	EXPECT_EQ(catalog.index.channels[0].location,
		server.url + "/nested/channel");
	ASSERT_NE(catalog.channels[0].display, nullptr);
	EXPECT_STREQ(catalog.channels[0].display->name.text, "Live Server");
	EXPECT_TRUE(catalog.channels[0].display->icon.has_refresh_seconds);
	EXPECT_EQ(catalog.channels[0].display->icon.refresh_seconds, 42u);
	EXPECT_STREQ(catalog.index.channels[1].name, "missing");
	EXPECT_EQ(catalog.channels[1].display, nullptr);
	EXPECT_EQ(catalog.channels[1].error.status, PUBLISHER_NOT_FOUND);
	EXPECT_EQ(std::strstr(catalog.channels[1].error.message, "secret"),
		nullptr);
	EXPECT_STREQ(catalog.index.channels[2].name, "plain");
	EXPECT_EQ(catalog.channels[2].display, nullptr);
	EXPECT_EQ(catalog.channels[2].error.status, PUBLISHER_OK);
	EXPECT_EQ(server.requests("/shadow"), 0u);
	EXPECT_EQ(server.requests("/nested/snapshot"), 0u);
	EXPECT_EQ(server.requests("/snapshots/stable.json"), 0u);
}

TEST_F(LauncherCatalog, RejectsFailedIndexMergeAndCancelsCardReads)
{
	server.respond("/index", 200, R"({"schema":"publisher.launcher-index/1",
		"channels":{"live":"/channel"}})");
	server.respond("/bad", 200, "{}");
	const auto index = server.url + "/index";
	const auto bad = server.url + "/bad";
	const char *locations[] = {index.c_str(), bad.c_str()};
	EXPECT_EQ(pl_catalog_read(locations, 2, nullptr, nullptr, &catalog,
		&error), PUBLISHER_INTEGRITY);
	EXPECT_EQ(catalog.index.channel_count, 0u);
	EXPECT_EQ(server.requests("/channel"), 0u);
	auto cancel = [](const publisher_progress *event, void *) {
		return std::strstr(event->path, "/channel") ? 0 : 1;
	};
	EXPECT_EQ(pl_catalog_read(locations, 1, cancel, nullptr, &catalog,
		&error), PUBLISHER_CANCELLED);
	EXPECT_EQ(catalog.index.channel_count, 0u);
	EXPECT_EQ(catalog.channels, nullptr);
	EXPECT_EQ(pl_catalog_read(nullptr, 0, nullptr, nullptr, &catalog,
		&error), PUBLISHER_OK);
}

TEST_F(LauncherCatalog, ReadsBoundedRemoteNamesAsSingleLines)
{
	const auto url = "HTTP" + server.url.substr(4) + "/name?token=%2F";
	server.redirect("/name?token=%2F", "/names/live");
	server.respond("/names/live", 200, " \t\r\n" u8"Étoile" " \r\n");
	ASSERT_EQ(pl_read_display_name(url.c_str(), nullptr, nullptr, &bytes,
		&error), PUBLISHER_OK) << error.message;
	EXPECT_STREQ((const char *)publisher_buffer_data(bytes), u8"Étoile");
	EXPECT_EQ(publisher_buffer_size(bytes), std::strlen(u8"Étoile"));
	publisher_buffer_free(&bytes);
	for (const auto &body : {std::string("N\0ame", 5), std::string("\xff"),
				 std::string("Two\nlines")}) {
		server.respond("/names/live", 200, body);
		EXPECT_EQ(pl_read_display_name(url.c_str(), nullptr, nullptr,
			&bytes, &error), PUBLISHER_INTEGRITY);
		EXPECT_EQ(bytes, nullptr);
	}
	server.respond("/names/live", 200, std::string(4097, 'a'));
	EXPECT_NE(pl_read_display_name(url.c_str(), nullptr, nullptr, &bytes,
		&error), PUBLISHER_OK);
	EXPECT_EQ(bytes, nullptr);
}

TEST_F(LauncherCatalog, RejectsInvalidOrOversizedIconHeaders)
{
	const auto url = server.url + "/icon";
	const char header[] = "\x89PNG\r\n\x1a\n\0\0\0\x0dIHDR"
		"\0\0\0\x01\0\0\0\x01\x08\x06\0\0\0\x1f\x15\xc4\x89";
	std::string png(header, sizeof(header) - 1);
	server.respond("/icon", 200, png);
	ASSERT_EQ(pl_read_display_icon(url.c_str(), nullptr, nullptr, &bytes,
		&error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(std::string((const char *)publisher_buffer_data(bytes),
		publisher_buffer_size(bytes)), png);
	publisher_buffer_free(&bytes);
	png[18] = 4;
	server.respond("/icon", 200, png);
	EXPECT_EQ(pl_read_display_icon(url.c_str(), nullptr, nullptr, &bytes,
		&error), PUBLISHER_INTEGRITY);
	EXPECT_EQ(bytes, nullptr);
	server.respond("/icon", 200, "not a PNG");
	EXPECT_EQ(pl_read_display_icon(url.c_str(), nullptr, nullptr, &bytes,
		&error), PUBLISHER_INTEGRITY);
	EXPECT_EQ(bytes, nullptr);
	EXPECT_EQ(pl_read_display_icon("file:///icon", nullptr, nullptr, &bytes,
		&error), PUBLISHER_INVALID);
}

int main(int argc, char **argv)
{
	testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}
