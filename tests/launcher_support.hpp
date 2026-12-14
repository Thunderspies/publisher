#ifndef PUBLISHER_TEST_LAUNCHER_SUPPORT_HPP
#define PUBLISHER_TEST_LAUNCHER_SUPPORT_HPP

#include "support.hpp"
#include "acceptance/cli.hpp"
#include <publisher/publisher.h>
#include <piggle/piggle.h>
#include <vector>

namespace publisher_launcher_test {

namespace fs = std::filesystem;

inline void require(bool condition, const std::string &message)
{
	if (!condition)
		throw std::runtime_error(message);
}

struct Entry {
	publisher_version *version;
	std::string archive;
};

struct Fixture {
	publisher_test::TemporaryDirectory temporary;
	fs::path repository = temporary.path / "File Repository";
	fs::path releases = temporary.path / "Release Repository";
	fs::path install = temporary.path / fs::u8path(u8"Installed Gáme");
	std::vector<Entry> entries;
	publisher_error error{};

	~Fixture()
	{
		for (auto &entry : entries)
			publisher_version_free(&entry.version);
	}

	const publisher_file_info *add(const std::string &name,
		const std::string &bytes, const std::string &archive = "",
		const publisher_header_recipe *recipe = nullptr,
		publisher_compression_policy compression =
			PUBLISHER_COMPRESSION_DEFAULT)
	{
		auto source = temporary.path /
			("source-" + std::to_string(entries.size()));
		publisher_test::write(source, bytes);
		publisher_version *version = nullptr;
		const publisher_header_recipe no_header{
			PUBLISHER_HEADER_NONE, 0, 0};
		if (!recipe && archive.empty())
			recipe = &no_header;
		if (compression == PUBLISHER_COMPRESSION_DEFAULT)
			compression = archive.empty()
				? PUBLISHER_COMPRESSION_NEVER
				: PUBLISHER_COMPRESSION_AUTO;
		auto status = publisher_capture_version(
			repository.u8string().c_str(),
			source.u8string().c_str(),
			name.c_str(), recipe, compression, nullptr,
			nullptr, &version, &error);
		require(status == PUBLISHER_OK, error.message);
		entries.push_back({version, archive});
		return publisher_version_info(version);
	}

	fs::path publish(const std::string &name = "first",
		const std::vector<std::string> &empty_archives = {},
		const char *entrypoint = nullptr,
		const std::vector<const char *> &arguments = {})
	{
		std::vector<publisher_release_entry> selected;
		for (const auto &entry : entries) {
			auto *info = publisher_version_info(entry.version);
			const auto kind = entry.archive.empty()
				? PUBLISHER_LOOSE : PUBLISHER_ASSET;
			selected.push_back({info->name, info->version, kind,
				entry.archive.empty() ? nullptr :
					entry.archive.c_str()});
		}
		std::vector<const char *> archives;
		for (const auto &archive : empty_archives)
			archives.push_back(archive.c_str());
		publisher_release_info release{};
		release.name = name.c_str();
		release.entries = selected.data();
		release.entry_count = selected.size();
		release.archives = archives.data();
		release.archive_count = archives.size();
		release.entrypoint = entrypoint;
		release.run_arguments = arguments.data();
		release.run_argument_count = arguments.size();
		require(publisher_write_release(releases.u8string().c_str(),
			&release, nullptr, nullptr, &error) == PUBLISHER_OK,
			error.message);
		return releases / "snapshots" / (name + ".json");
	}

	fs::path channel(const std::string &name = "live",
		const std::string &release = "first")
	{
		require(publisher_write_channel(releases.u8string().c_str(),
			name.c_str(), release.c_str(), nullptr, nullptr,
			&error) == PUBLISHER_OK, error.message);
		return releases / "channels" / (name + ".json");
	}

	publisher_acceptance::CliResult run(std::vector<std::string> arguments)
	{
		const char *executable = std::getenv("PUBLISHER_TEST_LAUNCHER");
		require(executable && *executable,
			"PUBLISHER_TEST_LAUNCHER must name the built launcher");
		return publisher_acceptance::run_cli(arguments, temporary.path,
			executable);
	}

	publisher_acceptance::CliResult launch(const std::string &source,
		std::vector<std::string> extra = {},
		bool repository_root = true)
	{
		std::vector<std::string> arguments{"install", source,
			"--install", install.u8string(), "--json", "--progress",
			"never"};
		if (repository_root) {
			arguments.push_back("--file-repository");
			arguments.push_back(repository.u8string());
		}
		arguments.insert(arguments.end(), extra.begin(), extra.end());
		return run(arguments);
	}

	publisher_acceptance::CliResult install_index(const std::string &index,
		const std::string &selector, const std::string &name,
		const std::vector<std::string> &extra = {})
	{
		std::vector<std::string> arguments{"install", "--index", index,
			selector, name, "--install", install.u8string(),
			"--json", "--progress", "never"};
		arguments.insert(arguments.end(), extra.begin(), extra.end());
		return run(arguments);
	}
};

struct Archive {
	pg_context *context = nullptr;
	pg_source *source = nullptr;
	pg_error error{};

	explicit Archive(const fs::path &path)
	{
		require(pg_context_open(&context, &error) == PG_OK,
			error.message);
		pg_status status = pg_source_open(context,
			path.u8string().c_str(), nullptr, &source, &error);
		if (status != PG_OK) {
			pg_context_close(&context, nullptr);
			throw std::runtime_error(error.message);
		}
	}

	~Archive()
	{
		pg_source_close(&source, nullptr);
		pg_context_close(&context, nullptr);
	}

	std::string read(const char *name,
		uint32_t representation = PG_READ_LOGICAL_PAYLOAD)
	{
		pg_reader *reader = nullptr;
		require(pg_reader_open_source(source, name, representation,
			&reader, &error) == PG_OK, error.message);
		std::string result;
		pg_status status;
		do {
			char bytes[4096];
			size_t count = 0;
			status = pg_reader_read(reader, bytes, sizeof(bytes),
				&count, &error);
			result.append(bytes, count);
		} while (status == PG_OK);
		pg_reader_close(&reader, nullptr);
		require(status == PG_END, error.message);
		return result;
	}

	size_t count()
	{
		pg_cursor *cursor = nullptr;
		require(pg_source_files(source, nullptr, &cursor, &error) ==
			PG_OK, error.message);
		size_t count = 0;
		pg_file *file = nullptr;
		pg_status status;
		while ((status = pg_cursor_next(cursor, &file, &error)) ==
			PG_OK) {
			++count;
			pg_file_close(&file, nullptr);
		}
		pg_cursor_close(&cursor, nullptr);
		require(status == PG_END, error.message);
		return count;
	}
};

}

#endif
