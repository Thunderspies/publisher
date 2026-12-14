#include "../../cli/progress.h"
#include <gtest/gtest.h>
#include <algorithm>
#include <codecvt>
#include <locale>
#include <string>
#include <string.h>

static std::u32string terminal_line(const std::string &text)
{
	std::wstring_convert<std::codecvt_utf8<char32_t>, char32_t> utf8;
	std::u32string row;
	size_t column = 0;
	for (char32_t value : utf8.from_bytes(text)) {
		if (value == U'\r') {
			column = 0;
		} else if (value == U'\n') {
			row.clear();
			column = 0;
		} else {
			if (row.size() <= column)
				row.resize(column + 1, U' ');
			row[column++] = value;
		}
	}
	while (!row.empty() && row.back() == U' ')
		row.pop_back();
	return row;
}

class CliProgress : public testing::Test {
protected:
	void SetUp() override
	{
		stream = tmpfile();
		ASSERT_NE(stream, nullptr);
		configure("commit", "candidate001");
	}

	void TearDown() override
	{
		cli_progress_clear(&state);
		if (stream)
			fclose(stream);
	}

	void configure(const char *command, const char *target = nullptr,
		int preview = 0, int terminal = 0, size_t width = 80)
	{
		cli_progress_clear(&state);
		cli_progress_configure(&state, stream, command, target, preview,
			terminal, width);
	}

	std::string output()
	{
		fflush(stream);
		rewind(stream);
		std::string text;
		char buffer[4096];
		size_t count;
		while ((count = fread(buffer, 1, sizeof(buffer), stream)))
			text.append(buffer, count);
		fseek(stream, 0, SEEK_END);
		return text;
	}

	size_t lines()
	{
		std::string text = output();
		return std::count(text.begin(), text.end(), '\n');
	}

	void event(const char *phase, const char *path, uint64_t completed,
		uint64_t total, uint64_t now, int available = 1)
	{
		publisher_progress progress = {phase, path, completed, total};
		cli_progress_update(&state, &progress, now, available);
	}

	cli_progress_state state{};
	FILE *stream = nullptr;
};

TEST_F(CliProgress, CommandDeadlineSurvivesFileAndPhaseChanges)
{
	event("capture", "textures/first.texture", 0, 100, 0);
	EXPECT_EQ(lines(), 1);
	event("copy", "files/objects/private-digest", 100, 100, 1);
	event("capture", "textures/second.texture", 0, 100, 2);
	event("capture", "textures/second.texture", 25, 100, 249);
	EXPECT_EQ(lines(), 1);
	event("capture", "textures/second.texture", 50, 100, 250);
	EXPECT_EQ(lines(), 2);
	EXPECT_NE(output().find("textures/second.texture"), std::string::npos);
	cli_progress_finish(&state);
	EXPECT_EQ(lines(), 2);
}

TEST_F(CliProgress, ExplicitAddProgressDescribesRequestedFilesAndSaving)
{
	configure("add", "bin/first.bin");
	event("validate", "/private/source/tree", 0, 2, 0);
	EXPECT_EQ(output(), "Checking requested files\n");
	event("add", "bin/first.bin", 0, 2, 250);
	event("save", "/private/.publisher/cache.sqlite3", 2, 2, 500);
	cli_progress_finish(&state);
	EXPECT_EQ(output(), "Checking requested files\n"
		"Adding file 1 of 2: bin/first.bin\nFinishing addition\n");
}

TEST_F(CliProgress, FileCompletionWaitsForDeadlineOrBoundary)
{
	event("capture", "textures/hero.texture", 0, 100, 0);
	event("capture", "textures/hero.texture", 100, 100, 1);
	EXPECT_EQ(lines(), 1);
	cli_progress_finish(&state);
	EXPECT_EQ(lines(), 2);
	EXPECT_NE(output().find("100 B / 100 B"), std::string::npos);
	cli_progress_finish(&state);
	EXPECT_EQ(lines(), 2);
}

TEST_F(CliProgress, ThousandFileFloodKeepsOnlyFirstAndLatestFrames)
{
	event("capture", "textures/first.texture", 0, 100, 0);
	for (int i = 0; i < 1000; ++i) {
		std::string path = "textures/file-" + std::to_string(i);
		event("capture", path.c_str(), 0, 100, 100);
		event("capture", path.c_str(), 100, 100, 100);
		event("publish", "objects/private-digest", 0, 1, 100);
		event("copy", "private/files/objects/digest", 100, 100, 100);
		event("record", path.c_str(), 0, 1, 100);
	}
	EXPECT_EQ(lines(), 1);
	cli_progress_finish(&state);
	EXPECT_EQ(lines(), 2);
	EXPECT_NE(output().find("textures/file-999"), std::string::npos);
	EXPECT_EQ(output().find("private"), std::string::npos);
}

TEST_F(CliProgress, WarningBoundaryKeepsTheCommandDeadline)
{
	event("capture", "textures/first.texture", 0, 100, 0);
	event("capture", "textures/second.texture", 0, 100, 100);
	cli_progress_finish(&state);
	EXPECT_EQ(lines(), 2);
	event("capture", "textures/third.texture", 0, 100, 101);
	event("capture", "textures/third.texture", 10, 100, 249);
	EXPECT_EQ(lines(), 2);
	event("capture", "textures/third.texture", 20, 100, 250);
	EXPECT_EQ(lines(), 3);
}

TEST_F(CliProgress, MissingClockKeepsOnlyStartAndBoundaries)
{
	event("capture", "textures/first.texture", 0, 100, 0, 0);
	for (int i = 0; i < 1000; ++i)
		event("copy", "private/digest", i, 1000, 0, 0);
	EXPECT_EQ(lines(), 1);
	cli_progress_finish(&state);
	EXPECT_EQ(lines(), 2);
}

TEST_F(CliProgress, RegressedClockDoesNotForceAnIntermediateFrame)
{
	event("capture", "textures/hero.texture", 0, 100, 1000);
	event("capture", "textures/hero.texture", 25, 100, 900);
	event("capture", "textures/hero.texture", 50, 100, 1149);
	EXPECT_EQ(lines(), 1);
	event("capture", "textures/hero.texture", 75, 100, 1150);
	EXPECT_EQ(lines(), 2);
}

TEST_F(CliProgress, PendingStalledTransferIsFlushedBeforeCancellation)
{
	configure("init", "base001");
	event("initialize", "/work/private/workspace", 0, 1, 0);
	event("metadata", "snapshots/base001.json", 0, 0, 1);
	event("transfer", "snapshots/base001.json", 0, 0, 2);
	EXPECT_EQ(lines(), 1);
	cli_progress_finish(&state);
	fputs("publisher: cancelled: Operation cancelled\n", stream);
	std::string text = output();
	size_t reading = text.find("Reading release metadata");
	size_t cancelled = text.find("publisher: cancelled:");
	EXPECT_NE(reading, std::string::npos);
	EXPECT_LT(reading, cancelled);
	EXPECT_EQ(text.find("snapshots/"), std::string::npos);
	EXPECT_EQ(text.find("Completed"), std::string::npos);
}

TEST_F(CliProgress, ByteUnitsAndUnknownTotalsAreReadable)
{
	configure("add");
	event("capture", "textures/hero.texture", 1536, 1048576, 0);
	EXPECT_NE(output().find("1.5 KiB / 1.0 MiB"), std::string::npos);
	event("copy", "private/digest", 1073741824, 0, 250);
	std::string text = output();
	EXPECT_NE(text.find("1.0 GiB"), std::string::npos);
	EXPECT_EQ(text.find("private"), std::string::npos);
	EXPECT_EQ(text.find("0/0"), std::string::npos);
	EXPECT_EQ(text.find('%'), std::string::npos);
}

TEST_F(CliProgress, VerificationKeepsExactCountsWithoutPrivatePaths)
{
	configure("verify", "mod001");
	event("verify-local", "capture history", 7, 0, 0);
	event("verify-external", "textures/external.texture", 9, 0, 250);
	event("metadata", "versions/private-version.json", 0, 0, 500);
	event("transfer", "objects/private-digest", 1024, 2048, 750);
	event("hash", "/work/mod/files/objects/private-digest", 2048, 2048,
		1000);
	std::string text = output();
	EXPECT_NE(text.find("7 local versions checked"), std::string::npos);
	EXPECT_NE(text.find("9 external references unchecked"),
		std::string::npos);
	EXPECT_EQ(text.find("private"), std::string::npos);
	EXPECT_EQ(text.find("capture history"), std::string::npos);
	EXPECT_EQ(text.find("7 B"), std::string::npos);
}

TEST_F(CliProgress, SelectionPositionRemainsReadable)
{
	configure("status");
	event("status", "textures/first.texture", 0, 1000, 0);
	event("status", "textures/second.texture", 1, 1000, 500);
	std::string text = output();
	EXPECT_NE(text.find("selection 1 of 1000"), std::string::npos);
	EXPECT_NE(text.find("selection 2 of 1000"), std::string::npos);
}

TEST_F(CliProgress, TerminalUpdatesOneLineAndErasesThePreviousTail)
{
	configure("add", nullptr, 0, 1, 160);
	event("capture", "textures/very-long-resource-name.texture", 0, 100,
		0);
	event("capture", "x", 50, 100, 250);
	EXPECT_EQ(lines(), 0);
	std::string before = output();
	EXPECT_NE(before.find('\r'), std::string::npos);
	EXPECT_NE(before.find("   \r"), std::string::npos);
	EXPECT_EQ(before.find('\x1b'), std::string::npos);
	cli_progress_finish(&state);
	EXPECT_EQ(lines(), 1);
	cli_progress_finish(&state);
	EXPECT_EQ(lines(), 1);
}

TEST_F(CliProgress, NarrowTerminalFramesAreBoundedAndValidUtf8)
{
	configure("other", nullptr, 0, 1, 32);
	std::string path;
	for (int i = 0; i < 100; ++i)
		path += u8"\u00e9t\u00e9/";
	event("capture", path.c_str(), 0, 100, 0);
	std::string text = output();
	EXPECT_LE(text.size(), 32);
	std::wstring_convert<std::codecvt_utf8<char32_t>, char32_t> utf8;
	EXPECT_NO_THROW(utf8.from_bytes(text));
	EXPECT_EQ(text.find('\x1b'), std::string::npos);
}

TEST_F(CliProgress, TerminalPreservesByteCountsForLongResourceNames)
{
	configure("add", nullptr, 0, 1, 80);
	std::string path(300, 'x');
	path += "/large.texture";
	event("capture", path.c_str(), 52 * 1048576, 66584576, 0);
	std::string text = output();
	EXPECT_NE(text.find("52.0 MiB / 63.5 MiB"), std::string::npos);
	EXPECT_LE(text.size(), 80);
	EXPECT_EQ(text.find('\n'), std::string::npos);
}

TEST_F(CliProgress, TerminalErasesAsciiTailBeforeShorterUnicodeFrame)
{
	configure("add", nullptr, 0, 1, 160);
	std::string ascii(40, 'Z');
	event("capture", ascii.c_str(), 0, 100, 0);
	std::string unicode;
	for (int i = 0; i < 30; ++i)
		unicode += u8"\u00e9";
	event("capture", unicode.c_str(), 50, 100, 250);
	EXPECT_EQ(terminal_line(output()),
		U"Capturing " + std::u32string(30, U'\u00e9') +
		U": 50 B / 100 B");
	event("capture", "x", 75, 100, 500);
	EXPECT_EQ(terminal_line(output()), U"Capturing x: 75 B / 100 B");
}

TEST_F(CliProgress, LogFramesEscapeControlsAndNeverUseTerminalCodes)
{
	const char *path = "textures/with\nnew\rline\ttab\x1b.texture";
	event("capture", path, 0, 100, 0);
	std::string text = output();
	EXPECT_EQ(lines(), 1);
	EXPECT_EQ(text.find('\r'), std::string::npos);
	EXPECT_EQ(text.find('\t'), std::string::npos);
	EXPECT_EQ(text.find('\x1b'), std::string::npos);
	EXPECT_NE(text.find("\\n"), std::string::npos);
	EXPECT_NE(text.find("\\r"), std::string::npos);
	EXPECT_NE(text.find("\\t"), std::string::npos);
	EXPECT_NE(text.find("\\x1b"), std::string::npos);
}

TEST_F(CliProgress, OwnsPendingFramesAfterBorrowedLabelsChange)
{
	event("capture", "textures/first.texture", 0, 100, 0);
	char path[] = "textures/pending.texture";
	event("capture", path, 50, 100, 1);
	memset(path, 'x', sizeof(path) - 1);
	cli_progress_finish(&state);
	EXPECT_NE(output().find("textures/pending.texture"), std::string::npos);
}

TEST_F(CliProgress, ZeroStateCanBeFinishedAndClearedRepeatedly)
{
	cli_progress_state empty{};
	cli_progress_finish(&empty);
	cli_progress_clear(&empty);
	cli_progress_clear(&empty);
	event(nullptr, nullptr, 0, 0, 0);
	cli_progress_finish(&state);
	EXPECT_EQ(output().find("(null)"), std::string::npos);
	EXPECT_EQ(output().find("0/0"), std::string::npos);
}

TEST_F(CliProgress, RedirectedStreamUsesWidthFallback)
{
	size_t width = 0;
	EXPECT_EQ(cli_progress_terminal(stream, &width), 0);
	EXPECT_EQ(width, 80);
}

TEST_F(CliProgress, PlatformClockIsMonotonic)
{
	uint64_t before = 0, after = 0;
	ASSERT_EQ(cli_progress_milliseconds(&before), 1);
	ASSERT_EQ(cli_progress_milliseconds(&after), 1);
	EXPECT_GE(after, before);
}

int main(int argc, char **argv)
{
	testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}
