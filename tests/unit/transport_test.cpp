#include "../catalog_fixture.hpp"
#include "../support.hpp"
#include "../fingerprint_support.hpp"
#include <publisher/publisher.h>
#include <gtest/gtest.h>
#include <cstring>
#include <vector>

namespace {

TEST(Diagnostics, RestoresPreviousThreadLogger)
{
	int calls = 0;
	publisher_logger logger = {
		[](const publisher_diagnostic *, void *) {}, &calls};
	auto previous = publisher_set_thread_logger(logger);
	auto active = publisher_set_thread_logger(previous);
	EXPECT_EQ(active.write, logger.write);
	EXPECT_EQ(active.state, &calls);
	EXPECT_EQ(previous.write, nullptr);
}

struct ProgressEvent {
	std::string phase;
	std::string path;
	uint64_t completed;
	uint64_t total;
};

static int record_progress(const publisher_progress *event, void *opaque)
{
	auto *events = static_cast<std::vector<ProgressEvent> *>(opaque);
	events->push_back({event->phase, event->path,
		event->completed, event->total});
	return 1;
}

static int cancel_progress(const publisher_progress *, void *)
{
	return 0;
}

struct IdleCancellation {
	publisher_test::HttpServer *server;
	std::string path;
	bool after_headers = false;
	std::chrono::steady_clock::time_point observed{};
	bool cancelled = false;
};

static int cancel_idle(const publisher_progress *, void *opaque)
{
	auto *state = static_cast<IdleCancellation *>(opaque);
	bool ready = state->after_headers ?
		state->server->wait_for_headers(state->path,
			std::chrono::milliseconds(0)) :
		state->server->requests(state->path) != 0;
	if (!ready)
		return 1;
	if (state->after_headers) {
		auto now = std::chrono::steady_clock::now();
		if (state->observed.time_since_epoch().count() == 0)
			state->observed = now;
		if (now - state->observed < std::chrono::milliseconds(100))
			return 1;
	}
	state->cancelled = true;
	return 0;
}

static bool valid_utf8(const char *text)
{
	const auto *bytes = reinterpret_cast<const unsigned char *>(text);
	while (*bytes) {
		unsigned char first = *bytes++;
		if (first < 0x80)
			continue;
		int count = first >= 0xc2 && first <= 0xdf ? 1 :
			first >= 0xe0 && first <= 0xef ? 2 :
			first >= 0xf0 && first <= 0xf4 ? 3 : -1;
		if (count < 0)
			return false;
		unsigned char second = *bytes;
		if ((first == 0xe0 && second < 0xa0) ||
		    (first == 0xed && second >= 0xa0) ||
		    (first == 0xf0 && second < 0x90) ||
		    (first == 0xf4 && second >= 0x90))
			return false;
		for (int i = 0; i < count; ++i) {
			if ((*bytes & 0xc0) != 0x80)
				return false;
			++bytes;
		}
	}
	return true;
}

class Transport : public testing::Test {
protected:
	publisher_test::TemporaryDirectory temporary;
	publisher_error error{};

	std::string empty_release()
	{
		publisher_release_info info{};
		info.name = "empty";
		publisher_buffer *encoded = nullptr;
		publisher_status status = publisher_release_encode(
			&info, &encoded, &error);
		EXPECT_EQ(status, PUBLISHER_OK) << error.message;
		std::string bytes;
		if (status == PUBLISHER_OK) {
			bytes.assign(static_cast<const char *>(
				publisher_buffer_data(encoded)),
				publisher_buffer_size(encoded));
		}
		publisher_buffer_free(&encoded);
		return bytes;
	}

	void check_metadata_progress(const std::vector<ProgressEvent> &events,
		size_t size)
	{
		std::vector<ProgressEvent> transfers;
		for (const auto &event : events) {
			if (event.phase == "transfer")
				transfers.push_back(event);
		}
		ASSERT_FALSE(transfers.empty());
		EXPECT_EQ(transfers.front().completed, 0u);
		EXPECT_EQ(transfers.back().completed, size);
		uint64_t previous = 0;
		for (const auto &event : transfers) {
			EXPECT_EQ(event.path, "snapshots/empty.bin");
			EXPECT_EQ(event.total, 0u);
			EXPECT_GE(event.completed, previous);
			previous = event.completed;
		}
	}
};

TEST_F(Transport, HttpMetadataReportsProgressWithUnknownTotal)
{
	publisher_test::HttpServer server(temporary.path);
	std::string body = empty_release();
	server.respond("/snapshots/empty.bin", 200, body);
	std::vector<ProgressEvent> events;
	publisher_release *release = nullptr;
	ASSERT_EQ(publisher_read_release(server.url.c_str(), "empty",
		record_progress, &events, &release, &error), PUBLISHER_OK)
		<< error.message;
	publisher_release_free(&release);
	check_metadata_progress(events, body.size());
}

TEST_F(Transport, NativeMetadataReportsProgressWithUnknownTotal)
{
	std::string body = empty_release();
	publisher_test::write(temporary.path / "snapshots/empty.bin", body);
	std::vector<ProgressEvent> events;
	publisher_release *release = nullptr;
	ASSERT_EQ(publisher_read_release(temporary.path.string().c_str(),
		"empty", record_progress, &events, &release, &error),
		PUBLISHER_OK) << error.message;
	publisher_release_free(&release);
	check_metadata_progress(events, body.size());
}

TEST_F(Transport, PreCancelledMetadataReadDoesNotContactProvider)
{
	publisher_test::HttpServer server(temporary.path);
	server.respond("/snapshots/empty.bin", 200, empty_release());
	publisher_release *release = nullptr;
	EXPECT_EQ(publisher_read_release(server.url.c_str(), "empty",
		cancel_progress, nullptr, &release, &error),
		PUBLISHER_CANCELLED);
	EXPECT_EQ(release, nullptr);
	EXPECT_EQ(server.requests(), 0u);
	publisher_release_free(&release);
}

TEST_F(Transport, CancelsReleaseWhileWaitingForHeaders)
{
	publisher_test::HttpServer server(temporary.path);
	std::string path = "/snapshots/empty.bin";
	server.respond(path, 200, empty_release());
	server.gate(path);
	IdleCancellation state{&server, path};
	publisher_release *release = nullptr;
	EXPECT_EQ(publisher_read_release(server.url.c_str(), "empty",
		cancel_idle, &state, &release, &error), PUBLISHER_CANCELLED);
	server.release(path);
	EXPECT_TRUE(state.cancelled);
	EXPECT_EQ(release, nullptr);
	EXPECT_EQ(error.status, PUBLISHER_CANCELLED);
	publisher_release_free(&release);
}

TEST_F(Transport, CancelsChannelWhileWaitingForBody)
{
	publisher_test::HttpServer server(temporary.path);
	std::string path = "/channels/test.json";
	server.respond(path, 200,
		"{\"schema\":\"publisher.channel/1\",\"release\":\"empty\"}\n");
	server.gate(path, true);
	IdleCancellation state{&server, path, true};
	publisher_buffer *release = nullptr;
	EXPECT_EQ(publisher_read_channel(server.url.c_str(), "test",
		cancel_idle, &state, &release, &error), PUBLISHER_CANCELLED);
	server.release(path);
	EXPECT_TRUE(state.cancelled);
	EXPECT_EQ(release, nullptr);
	publisher_buffer_free(&release);
}

TEST_F(Transport, CancellationAfterHttp404DoesNotFallBack)
{
	publisher_test::HttpServer first(temporary.path);
	publisher_test::HttpServer second(temporary.path);
	std::string version = publisher_test::empty_fingerprint("file");
	std::string path = "/versions/" + version + ".json";
	first.respond(path, 404, "missing");
	first.gate(path, true);
	second.respond(path, 503, "must not be requested");
	IdleCancellation state{&first, path, true};
	const char *providers[] = {first.url.c_str(), second.url.c_str()};
	publisher_version *metadata = nullptr;
	EXPECT_EQ(publisher_read_version(providers, 2, "file",
		version.c_str(), cancel_idle, &state, &metadata, &error),
		PUBLISHER_CANCELLED);
	first.release(path);
	EXPECT_TRUE(state.cancelled);
	EXPECT_EQ(metadata, nullptr);
	EXPECT_EQ(second.requests(), 0u);
	EXPECT_EQ(error.http_status, 404);
	publisher_version_free(&metadata);
}

TEST_F(Transport, PackedNativeProviderReadsAndVerifiesExactVersion)
{
	const auto root = temporary.path / "packed";
	const auto input = temporary.path / "source";
	const std::string payload = "packed payload";
	const std::string id(64, 'a');
	const std::string prefix = "bundle prefix";
	publisher_test::write(input, payload);
	publisher_version *captured = nullptr;
	ASSERT_EQ(publisher_capture_version((temporary.path / "loose")
		.u8string().c_str(), input.u8string().c_str(), "game.exe",
		nullptr, PUBLISHER_COMPRESSION_AUTO,
		nullptr, nullptr, &captured, &error), PUBLISHER_OK)
		<< error.message;
	const auto *info = publisher_version_info(captured);
	publisher_buffer *descriptor = nullptr;
	ASSERT_EQ(publisher_version_encode(info, &descriptor, &error),
		PUBLISHER_OK);
	std::string metadata_bytes((const char *)publisher_buffer_data(
		descriptor), publisher_buffer_size(descriptor));
	publisher_buffer_free(&descriptor);
	const auto catalog = publisher_test::catalog_fixture(
		{{id, prefix.size() + payload.size(), true}},
		{{info->sha256, 0, prefix.size(), payload.size()}},
		{{info->version, metadata_bytes}});
	publisher_test::write(root / "catalog.bin", catalog);
	publisher_test::write(root / "packs" / (id + ".hogg"),
		prefix + payload);
	std::string location = root.u8string();
	const char *providers[] = {location.c_str()};
	publisher_version *metadata = nullptr;
	EXPECT_EQ(publisher_read_version(providers, 1, "game.exe",
		info->version, nullptr, nullptr, &metadata, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_verify_version(providers, 1, captured, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	publisher_version_providers used{};
	std::string loose = (temporary.path / "loose").u8string();
	const char *ordered[] = {location.c_str(), loose.c_str()};
	EXPECT_EQ(publisher_verify_exact_version(ordered, 2, nullptr,
		info->version, nullptr, nullptr, &used, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(used.metadata, 0u);
	EXPECT_EQ(used.payload, 0u);
	EXPECT_EQ(used.header, SIZE_MAX);
	publisher_test::write(root / "packs" / (id + ".hogg"),
		prefix + std::string(payload.size(), 'x'));
	EXPECT_EQ(publisher_verify_exact_version(ordered, 2, nullptr,
		info->version, nullptr, nullptr, &used, &error),
		PUBLISHER_INTEGRITY);
	EXPECT_EQ(used.metadata, SIZE_MAX);
	EXPECT_EQ(used.payload, SIZE_MAX);
	EXPECT_EQ(used.header, SIZE_MAX);
	EXPECT_EQ(publisher_verify_version(providers, 1, captured, nullptr,
		nullptr, &error), PUBLISHER_INTEGRITY);
	publisher_version_free(&metadata);
	const std::string invalid[] = {catalog.substr(0, catalog.size() - 1),
		catalog + 'x', catalog.substr(0, 8) + std::string(4, '\xff') +
		catalog.substr(12)};
	for (const auto &bytes : invalid) {
		publisher_test::write(root / "catalog.bin", bytes);
		EXPECT_EQ(publisher_read_version(providers, 1, "game.exe",
			info->version, nullptr, nullptr, &metadata, &error),
			PUBLISHER_INTEGRITY);
		EXPECT_EQ(metadata, nullptr);
	}
	publisher_version_free(&captured);
}

TEST_F(Transport, ExactVersionReportsIndependentProviderOrder)
{
	const auto input = temporary.path / "source";
	const auto common = temporary.path / "common";
	const auto standard = temporary.path / "standard";
	const auto regional = temporary.path / "regional";
	publisher_test::write(input, "head and payload");
	publisher_header_recipe recipe{PUBLISHER_HEADER_PREFIX, 4, 0};
	publisher_version *captured = nullptr;
	ASSERT_EQ(publisher_capture_version(common.u8string().c_str(),
		input.u8string().c_str(), "item.bin", &recipe,
		PUBLISHER_COMPRESSION_NEVER, nullptr, nullptr, &captured,
		&error), PUBLISHER_OK) << error.message;
	const auto *info = publisher_version_info(captured);
	const std::string version = info->version;
	const auto payload = std::filesystem::path("objects") / info->sha256;
	const auto header = common / "objects" / info->header_sha256;
	publisher_version_free(&captured);
	const auto metadata = std::filesystem::path("versions") /
		(version + ".json");
	publisher_test::write(regional / payload,
		publisher_test::read(common / payload));
	publisher_test::write(standard / metadata,
		publisher_test::read(common / metadata));
	const std::string a = regional.u8string(), b = standard.u8string(),
		c = common.u8string();
	const char *roots[] = {a.c_str(), b.c_str(), c.c_str()};
	publisher_version_providers used{};
	auto verify = [&]() {
		return publisher_verify_exact_version(roots, 3, "ITEM.bin",
			version.c_str(), nullptr, nullptr, &used, &error);
	};
	ASSERT_EQ(verify(), PUBLISHER_OK) << error.message;
	EXPECT_EQ(used.metadata, 1u);
	EXPECT_EQ(used.payload, 0u);
	EXPECT_EQ(used.header, 2u);
	std::swap(roots[1], roots[2]);
	ASSERT_EQ(verify(), PUBLISHER_OK) << error.message;
	EXPECT_EQ(used.metadata, 1u);
	EXPECT_EQ(used.payload, 0u);
	EXPECT_EQ(used.header, 1u);
	ASSERT_TRUE(std::filesystem::remove(header));
	EXPECT_EQ(verify(), PUBLISHER_NOT_FOUND);
	EXPECT_NE(strstr(error.message, "cached header"), nullptr);
	EXPECT_EQ(used.metadata, SIZE_MAX);
	EXPECT_EQ(used.payload, SIZE_MAX);
	EXPECT_EQ(used.header, SIZE_MAX);
}

TEST_F(Transport, ExactVersionStopsAtPermissionFailureOrCancellation)
{
	publisher_test::HttpServer first(temporary.path);
	publisher_test::HttpServer second(temporary.path);
	auto version = publisher_test::empty_fingerprint("file");
	first.respond("/versions/" + version + ".json", 403, "");
	const char *roots[] = {first.url.c_str(), second.url.c_str()};
	publisher_version_providers used{};
	EXPECT_EQ(publisher_verify_exact_version(roots, 2, "file",
		version.c_str(), nullptr, nullptr, nullptr, &error),
		PUBLISHER_INVALID);
	EXPECT_EQ(publisher_verify_exact_version(roots, 2, "file",
		version.c_str(), cancel_progress, nullptr, &used, nullptr),
		PUBLISHER_CANCELLED);
	EXPECT_EQ(used.metadata, SIZE_MAX);
	EXPECT_EQ(used.payload, SIZE_MAX);
	EXPECT_EQ(used.header, SIZE_MAX);
	EXPECT_EQ(first.requests(), 0u);
	EXPECT_EQ(publisher_verify_exact_version(roots, 2, "file",
		version.c_str(), nullptr, nullptr, &used, &error),
		PUBLISHER_NETWORK);
	EXPECT_EQ(error.http_status, 403);
	EXPECT_EQ(second.requests(), 0u);
}

TEST_F(Transport, LogsRedactedHttpFailuresWithoutAnErrorOutput)
{
	for (int code : {403, 404, 501}) {
		publisher_test::HttpServer server(temporary.path);
		server.respond("/snapshots/empty.bin", code, "failed");
		std::string root = server.url;
		root.insert(root.find("://") + 3, "login:password@");
		publisher_diagnostic event{};
		auto old = publisher_set_thread_logger({
			[](const publisher_diagnostic *e, void *state) {
				if (!strcmp(e->operation, "http"))
					*(publisher_diagnostic *)state = *e;
			}, &event});
		publisher_release *release = nullptr;
		auto status = publisher_read_release(root.c_str(), "empty",
			nullptr, nullptr, &release, nullptr);
		publisher_set_thread_logger(old);
		EXPECT_EQ(status, code == 404 ? PUBLISHER_NOT_FOUND :
			PUBLISHER_NETWORK);
		EXPECT_STREQ(event.reason, "http_status");
		EXPECT_STREQ(event.domain, "curl");
		EXPECT_EQ(event.http_status, code);
		EXPECT_EQ(event.location, server.url + "/snapshots/empty.bin");
		EXPECT_STREQ(event.level, code == 404 ? "debug" : "error");
		publisher_release_free(&release);
	}
}

TEST_F(Transport, HttpFailureIdentifiesEndpointAndResponseStatus)
{
	publisher_test::HttpServer server(temporary.path);
	server.respond("/snapshots/empty.bin", 503, "unavailable");
	publisher_release *release = nullptr;
	EXPECT_EQ(publisher_read_release(server.url.c_str(), "empty",
		nullptr, nullptr, &release, &error), PUBLISHER_NETWORK);
	EXPECT_EQ(release, nullptr);
	EXPECT_EQ(error.status, PUBLISHER_NETWORK);
	EXPECT_EQ(error.http_status, 503);
	EXPECT_NE(std::strstr(error.message, server.url.c_str()), nullptr);
	EXPECT_NE(std::strstr(error.message, "snapshots/empty.bin"), nullptr);
	EXPECT_NE(std::strstr(error.message, "503"), nullptr);
	publisher_release_free(&release);
}

TEST_F(Transport, HttpDiagnosticsRedactCredentialsQueryAndFragment)
{
	publisher_test::HttpServer server(temporary.path);
	std::string root = server.url;
	root.insert(root.find("://") + 3, "login:password@");
	root += "/private?token=topsecret#hiddenfragment";
	publisher_release *release = nullptr;
	EXPECT_EQ(publisher_read_release(root.c_str(), "empty", nullptr,
		nullptr, &release, &error), PUBLISHER_NOT_FOUND);
	EXPECT_EQ(release, nullptr);
	EXPECT_EQ(error.http_status, 404);
	EXPECT_NE(std::strstr(error.message, server.url.c_str()), nullptr);
	for (const char *secret : {"login", "password", "token",
		"topsecret", "hiddenfragment"})
		EXPECT_EQ(std::strstr(error.message, secret), nullptr);
	EXPECT_TRUE(valid_utf8(error.message));
	publisher_release_free(&release);
}

TEST_F(Transport, ConnectionFailureRetainsCurlCodeAndEndpoint)
{
	std::string root;
	{
		publisher_test::HttpServer server(temporary.path);
		root = server.url;
	}
	publisher_release *release = nullptr;
	EXPECT_EQ(publisher_read_release(root.c_str(), "empty", nullptr,
		nullptr, &release, &error), PUBLISHER_NETWORK);
	EXPECT_EQ(release, nullptr);
	EXPECT_GT(error.native_code, 0);
	EXPECT_EQ(error.http_status, 0);
	EXPECT_NE(std::strstr(error.message, root.c_str()), nullptr);
	EXPECT_NE(std::strstr(error.message, "snapshots/empty.bin"), nullptr);
	publisher_release_free(&release);
}

TEST_F(Transport, LongUnicodeEndpointKeepsUtf8AndFailureCause)
{
	publisher_test::HttpServer server(temporary.path);
	std::string root = server.url + "/";
	for (int i = 0; i < 200; ++i)
		root += "雪";
	publisher_release *release = nullptr;
	EXPECT_EQ(publisher_read_release(root.c_str(), "empty", nullptr,
		nullptr, &release, &error), PUBLISHER_NOT_FOUND);
	EXPECT_EQ(error.http_status, 404);
	EXPECT_NE(std::strstr(error.message, server.url.c_str()), nullptr);
	EXPECT_NE(std::strstr(error.message, "404"), nullptr);
	EXPECT_TRUE(valid_utf8(error.message));
	EXPECT_LT(std::strlen(error.message), sizeof(error.message));
	publisher_release_free(&release);
}

TEST_F(Transport, ConcurrentMetadataCallsKeepCallbackStateIndependent)
{
	publisher_test::HttpServer first(temporary.path);
	publisher_test::HttpServer second(temporary.path);
	std::string path = "/snapshots/empty.bin";
	std::string body = empty_release();
	first.respond(path, 200, body);
	first.gate(path);
	second.respond(path, 200, body);
	IdleCancellation cancelled{&first, path};
	publisher_status first_status = PUBLISHER_OK;
	publisher_error first_error{};
	std::thread worker([&] {
		publisher_release *release = nullptr;
		first_status = publisher_read_release(
			first.url.c_str(), "empty",
			cancel_idle, &cancelled, &release, &first_error);
		publisher_release_free(&release);
	});
	bool requested = first.wait_for_request(path);
	std::vector<ProgressEvent> events;
	publisher_release *release = nullptr;
	publisher_status second_status = publisher_read_release(
		second.url.c_str(), "empty", record_progress, &events,
		&release, &error);
	publisher_release_free(&release);
	worker.join();
	first.release(path);
	EXPECT_TRUE(requested);
	EXPECT_EQ(first_status, PUBLISHER_CANCELLED) << first_error.message;
	EXPECT_EQ(second_status, PUBLISHER_OK) << error.message;
	check_metadata_progress(events, body.size());
}

}
