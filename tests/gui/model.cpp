#include "../../gui/model.h"
#include <gtest/gtest.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

class GuiReleaseInspector : public testing::Test
{
protected:
	void TearDown() override
	{
		gui_release_inspector_clear(&state);
		publisher_release_free(&first);
		publisher_release_free(&second);
	}

	void release(const char *name, publisher_release **out)
	{
		publisher_release_info info = {};
		info.name = name;
		publisher_buffer *encoded = nullptr;
		ASSERT_EQ(publisher_release_encode(&info, &encoded, &error),
			PUBLISHER_OK) << error.message;
		publisher_status status = publisher_release_decode(
			publisher_buffer_data(encoded),
			publisher_buffer_size(encoded), out, &error);
		publisher_buffer_free(&encoded);
		ASSERT_EQ(status, PUBLISHER_OK) << error.message;
	}

	gui_release_inspector state = {};
	publisher_release *first = nullptr;
	publisher_release *second = nullptr;
	publisher_error error = {};
};

TEST_F(GuiReleaseInspector, SelectionCopiesItsKeysAndQueuesOneRead)
{
	char workspace[] = "/workspace";
	char name[] = "alpha";
	ASSERT_EQ(gui_release_inspector_select(&state, workspace, name, 0,
		&error), PUBLISHER_OK) << error.message;
	workspace[1] = 'X';
	name[0] = 'X';
	EXPECT_STREQ(state.workspace, "/workspace");
	EXPECT_STREQ(state.name, "alpha");
	EXPECT_TRUE(state.pending);
	EXPECT_FALSE(state.loading);
	uint64_t generation = gui_release_inspector_started(&state);
	ASSERT_NE(generation, 0u);
	EXPECT_EQ(state.generation, generation);
	EXPECT_EQ(state.inflight_generation, generation);
	EXPECT_FALSE(state.pending);
	EXPECT_TRUE(state.loading);
	EXPECT_EQ(gui_release_inspector_started(&state), 0u);
	ASSERT_EQ(gui_release_inspector_select(&state, "/workspace", "alpha",
		0, &error), PUBLISHER_OK);
	EXPECT_EQ(state.generation, generation);
	EXPECT_FALSE(state.pending);
}

TEST_F(GuiReleaseInspector, MatchingCompletionTransfersAndRefreshRetainsData)
{
	ASSERT_EQ(gui_release_inspector_select(&state, "/workspace", "alpha",
		0, &error), PUBLISHER_OK);
	uint64_t generation = gui_release_inspector_started(&state);
	ASSERT_NO_FATAL_FAILURE(release("alpha", &first));
	publisher_release *owned = first;
	ASSERT_TRUE(gui_release_inspector_complete(&state, "/workspace",
		"alpha", generation, PUBLISHER_OK, nullptr, &first));
	EXPECT_EQ(first, nullptr);
	EXPECT_EQ(state.manifest, owned);
	EXPECT_EQ(state.loaded_generation, generation);
	EXPECT_FALSE(state.loading);
	EXPECT_FALSE(state.pending);
	state.page = 1;
	ASSERT_EQ(gui_release_inspector_line_add(&state,
		GUI_RELEASE_LINE_ARGUMENT, 0, "escaped", 7), PUBLISHER_OK);
	ASSERT_EQ(gui_release_inspector_select(&state, "/workspace", "alpha",
		1, &error), PUBLISHER_OK);
	EXPECT_GT(state.generation, generation);
	EXPECT_EQ(state.manifest, owned);
	EXPECT_EQ(state.page, 1);
	generation = gui_release_inspector_started(&state);
	publisher_error failure = {};
	failure.status = PUBLISHER_IO;
	strcpy(failure.message, "Cannot read this manifest");
	ASSERT_TRUE(gui_release_inspector_complete(&state, "/workspace",
		"alpha", generation, failure.status, &failure, &first));
	EXPECT_EQ(state.manifest, owned);
	EXPECT_EQ(state.error.status, PUBLISHER_IO);
	EXPECT_FALSE(state.loading);
	EXPECT_FALSE(state.pending);
	EXPECT_EQ(gui_release_inspector_started(&state), 0u);
	ASSERT_EQ(gui_release_inspector_select(&state, "/workspace", "alpha",
		0, &error), PUBLISHER_OK);
	EXPECT_FALSE(state.pending);
	ASSERT_EQ(gui_release_inspector_select(&state, "/workspace", "alpha",
		1, &error), PUBLISHER_OK);
	generation = gui_release_inspector_started(&state);
	ASSERT_NO_FATAL_FAILURE(release("alpha", &second));
	ASSERT_TRUE(gui_release_inspector_complete(&state, "/workspace",
		"alpha", generation, PUBLISHER_OK, nullptr, &second));
	EXPECT_EQ(second, nullptr);
	ASSERT_NE(state.manifest, nullptr);
	EXPECT_EQ(state.error.status, PUBLISHER_OK);
	EXPECT_EQ(state.count, 0u);
	EXPECT_EQ(state.page, 1);
}

TEST_F(GuiReleaseInspector, ReturningToAlphaRejectsItsOlderGeneration)
{
	ASSERT_EQ(gui_release_inspector_select(&state, "/workspace", "alpha",
		0, &error), PUBLISHER_OK);
	uint64_t old = gui_release_inspector_started(&state);
	ASSERT_EQ(gui_release_inspector_select(&state, "/workspace", "beta",
		0, &error), PUBLISHER_OK);
	ASSERT_EQ(gui_release_inspector_select(&state, "/workspace", "alpha",
		0, &error), PUBLISHER_OK);
	ASSERT_GT(state.generation, old);
	ASSERT_TRUE(state.loading);
	ASSERT_TRUE(state.pending);
	ASSERT_NO_FATAL_FAILURE(release("alpha", &first));
	EXPECT_FALSE(gui_release_inspector_complete(&state, "/workspace",
		"alpha", old, PUBLISHER_OK, nullptr, &first));
	EXPECT_NE(first, nullptr);
	EXPECT_EQ(state.manifest, nullptr);
	EXPECT_FALSE(state.loading);
	EXPECT_TRUE(state.pending);
	uint64_t current = gui_release_inspector_started(&state);
	ASSERT_EQ(current, state.generation);
	ASSERT_TRUE(gui_release_inspector_complete(&state, "/workspace",
		"alpha", current, PUBLISHER_OK, nullptr, &first));
	EXPECT_EQ(first, nullptr);
	ASSERT_NE(state.manifest, nullptr);
}

TEST_F(GuiReleaseInspector, CancellationIsTerminalUntilExplicitRetry)
{
	ASSERT_EQ(gui_release_inspector_select(&state, "/workspace", "alpha",
		0, &error), PUBLISHER_OK);
	uint64_t old = gui_release_inspector_started(&state);
	gui_release_inspector_cancel(&state);
	EXPECT_TRUE(state.cancelled);
	EXPECT_FALSE(state.pending);
	EXPECT_TRUE(state.loading);
	EXPECT_GT(state.generation, old);
	publisher_error cancellation = {};
	cancellation.status = PUBLISHER_CANCELLED;
	EXPECT_FALSE(gui_release_inspector_complete(&state, "/workspace",
		"alpha", old, cancellation.status, &cancellation, &first));
	EXPECT_FALSE(state.loading);
	EXPECT_TRUE(state.cancelled);
	EXPECT_EQ(gui_release_inspector_started(&state), 0u);
	ASSERT_EQ(gui_release_inspector_select(&state, "/workspace", "alpha",
		0, &error), PUBLISHER_OK);
	EXPECT_FALSE(state.pending);
	ASSERT_EQ(gui_release_inspector_select(&state, "/workspace", "alpha",
		1, &error), PUBLISHER_OK);
	EXPECT_FALSE(state.cancelled);
	EXPECT_TRUE(state.pending);
	EXPECT_NE(gui_release_inspector_started(&state), 0u);
}

TEST_F(GuiReleaseInspector, WorkspaceAndManifestNamesMustMatchTheTarget)
{
	ASSERT_EQ(gui_release_inspector_select(&state, "/one", "alpha", 0,
		&error), PUBLISHER_OK);
	uint64_t generation = gui_release_inspector_started(&state);
	ASSERT_NO_FATAL_FAILURE(release("alpha", &first));
	EXPECT_FALSE(gui_release_inspector_complete(&state, "/two", "alpha",
		generation, PUBLISHER_OK, nullptr, &first));
	EXPECT_NE(first, nullptr);
	EXPECT_EQ(state.manifest, nullptr);
	ASSERT_EQ(gui_release_inspector_select(&state, "/one", "alpha", 1,
		&error), PUBLISHER_OK);
	generation = gui_release_inspector_started(&state);
	ASSERT_NO_FATAL_FAILURE(release("beta", &second));
	ASSERT_TRUE(gui_release_inspector_complete(&state, "/one", "alpha",
		generation, PUBLISHER_OK, nullptr, &second));
	EXPECT_NE(second, nullptr);
	EXPECT_EQ(state.manifest, nullptr);
	EXPECT_NE(state.error.status, PUBLISHER_OK);
}

TEST_F(GuiReleaseInspector, RemovalPreservesPageAndWorkspaceChangeResets)
{
	ASSERT_EQ(gui_release_inspector_select(&state, "/one", "alpha", 0,
		&error), PUBLISHER_OK);
	uint64_t generation = gui_release_inspector_started(&state);
	ASSERT_NO_FATAL_FAILURE(release("alpha", &first));
	ASSERT_TRUE(gui_release_inspector_complete(&state, "/one", "alpha",
		generation, PUBLISHER_OK, nullptr, &first));
	state.page = 1;
	EXPECT_FALSE(gui_release_inspector_remove(&state, "/two", "alpha"));
	EXPECT_NE(state.manifest, nullptr);
	EXPECT_TRUE(gui_release_inspector_remove(&state, "/one", "alpha"));
	EXPECT_EQ(state.manifest, nullptr);
	EXPECT_EQ(state.name, nullptr);
	EXPECT_STREQ(state.workspace, "/one");
	EXPECT_EQ(state.page, 1);
	EXPECT_EQ(state.error.status, PUBLISHER_NOT_FOUND);
	ASSERT_EQ(gui_release_inspector_select(&state, "/one", "beta", 0,
		&error), PUBLISHER_OK);
	EXPECT_EQ(state.page, 1);
	ASSERT_EQ(gui_release_inspector_select(&state, "/two", "beta", 0,
		&error), PUBLISHER_OK);
	EXPECT_EQ(state.page, 0);
	EXPECT_STREQ(state.workspace, "/two");
}

TEST_F(GuiReleaseInspector, DisplayLinesOwnTheirBytesAndClearBeforeTeardown)
{
	char display[] = "path \\u{0A} continuation";
	ASSERT_EQ(gui_release_inspector_line_add(&state,
		GUI_RELEASE_LINE_VERSION, 4, display, strlen(display)),
		PUBLISHER_OK);
	display[0] = 'X';
	ASSERT_EQ(state.count, 1u);
	EXPECT_STREQ(state.lines[0].text, "path \\u{0A} continuation");
	EXPECT_EQ(state.lines[0].index, 4u);
	EXPECT_EQ(state.lines[0].kind, GUI_RELEASE_LINE_VERSION);
	char embedded[] = {'a', 0, 'b'};
	EXPECT_EQ(gui_release_inspector_line_add(&state,
		GUI_RELEASE_LINE_TEXT, 0, embedded, sizeof(embedded)),
		PUBLISHER_INVALID);
	EXPECT_EQ(state.count, 1u);
	gui_release_inspector_lines_clear(&state);
	EXPECT_EQ(state.lines, nullptr);
	EXPECT_EQ(state.count, 0u);
	EXPECT_EQ(state.capacity, 0u);
	gui_release_inspector_clear(&state);
	EXPECT_EQ(state.workspace, nullptr);
	EXPECT_EQ(state.manifest, nullptr);
}

TEST(GuiModelKeys, CrossFolderChecksSurviveFilteringAndOrdering)
{
	gui_keys keys{};
	char first[] = "data/bin/first.txt";
	ASSERT_EQ(gui_keys_add(&keys, first), PUBLISHER_OK);
	ASSERT_EQ(gui_keys_add(&keys, "plugins/helper.dll"), PUBLISHER_OK);
	ASSERT_EQ(gui_keys_add(&keys, first), PUBLISHER_OK);
	first[0] = 'X';
	EXPECT_EQ(keys.count, 2u);
	EXPECT_TRUE(gui_keys_contains(&keys, "data/bin/first.txt"));
	const char *asset_folder[] = {
		"data/bin/first.txt", "data/bin/other.txt"
	};
	EXPECT_EQ(gui_keys_hidden(&keys, asset_folder, 2), 1u);
	const char *loose_folder[] = {"plugins/helper.dll"};
	EXPECT_EQ(gui_keys_hidden(&keys, loose_folder, 1), 1u);
	EXPECT_EQ(gui_keys_hidden(&keys, nullptr, 0), 2u);
	const char *reordered[] = {"plugins/helper.dll", "data/bin/first.txt"};
	EXPECT_EQ(gui_keys_hidden(&keys, reordered, 2), 0u);
	EXPECT_TRUE(gui_keys_contains(&keys, reordered[0]));
	EXPECT_TRUE(gui_keys_contains(&keys, reordered[1]));
	EXPECT_EQ(keys.count, 2u);
	gui_keys_clear(&keys);
	EXPECT_EQ(keys.items, nullptr);
	EXPECT_EQ(keys.count, 0u);
	EXPECT_EQ(keys.capacity, 0u);
}

TEST(GuiModelKeys, RangeSelectionUsesVisibleOrderAndPreservesHiddenChecks)
{
	gui_keys keys{};
	ASSERT_EQ(gui_keys_add(&keys, "outside/hidden.txt"), PUBLISHER_OK);
	const char *visible[] = {"charlie", "bravo", "alpha", "delta"};
	ASSERT_EQ(gui_keys_range(&keys, visible, 4, "alpha", "charlie", 1),
		PUBLISHER_OK);
	EXPECT_EQ(keys.count, 4u);
	EXPECT_TRUE(gui_keys_contains(&keys, "outside/hidden.txt"));
	EXPECT_TRUE(gui_keys_contains(&keys, "charlie"));
	EXPECT_TRUE(gui_keys_contains(&keys, "bravo"));
	EXPECT_TRUE(gui_keys_contains(&keys, "alpha"));
	EXPECT_FALSE(gui_keys_contains(&keys, "delta"));
	EXPECT_EQ(gui_keys_hidden(&keys, visible, 4), 1u);
	EXPECT_EQ(gui_keys_range(&keys, visible, 4, "missing", "delta", 0),
		PUBLISHER_INVALID);
	EXPECT_EQ(keys.count, 4u);
	EXPECT_TRUE(gui_keys_contains(&keys, "outside/hidden.txt"));
	ASSERT_EQ(gui_keys_range(&keys, visible, 4, "bravo", "delta", 0),
		PUBLISHER_OK);
	EXPECT_EQ(keys.count, 3u);
	EXPECT_FALSE(gui_keys_contains(&keys, "outside/hidden.txt"));
	EXPECT_FALSE(gui_keys_contains(&keys, "charlie"));
	EXPECT_TRUE(gui_keys_contains(&keys, "delta"));
	ASSERT_EQ(gui_keys_toggle(&keys, "alpha"), PUBLISHER_OK);
	EXPECT_FALSE(gui_keys_contains(&keys, "alpha"));
	ASSERT_EQ(gui_keys_toggle(&keys, "alpha"), PUBLISHER_OK);
	EXPECT_TRUE(gui_keys_contains(&keys, "alpha"));
	gui_keys_clear(&keys);
}

TEST(GuiModelKeys, LargeSelectionRetainsIdentityAfterFilteringAndRemoval)
{
	constexpr size_t inventory_count = 20000;
	std::vector<std::string> names;
	names.reserve(inventory_count);
	for (size_t i = 0; i < inventory_count; ++i)
		names.push_back("folder/" + std::to_string(i % 17) +
			"/file-" + std::to_string(i));
	std::vector<const char *> visible;
	visible.reserve(inventory_count);
	for (const auto &name : names)
		visible.push_back(name.c_str());
	gui_keys keys{};
	ASSERT_EQ(gui_keys_range(&keys, visible.data(), visible.size(),
		visible.front(), visible.back(), 0), PUBLISHER_OK);
	EXPECT_EQ(keys.count, inventory_count);
	for (size_t i = 0; i < inventory_count; i += 3)
		gui_keys_remove(&keys, names[i].c_str());
	for (size_t i = 0; i < inventory_count; ++i)
		EXPECT_EQ(gui_keys_contains(&keys, names[i].c_str()),
			i % 3 != 0) << i;
	std::reverse(visible.begin(), visible.end());
	EXPECT_TRUE(gui_keys_contains(&keys, visible.front()));
	EXPECT_FALSE(gui_keys_contains(&keys, visible.back()));
	std::vector<const char *> filtered;
	for (size_t i = 0; i < inventory_count; ++i)
		if (i % 3 != 0)
			filtered.push_back(names[i].c_str());
	EXPECT_EQ(gui_keys_hidden(&keys, filtered.data(), filtered.size()), 0u);
	for (size_t i = 0; i < inventory_count; i += 3)
		ASSERT_EQ(gui_keys_toggle(&keys, names[i].c_str()),
			PUBLISHER_OK);
	EXPECT_EQ(keys.count, inventory_count);
	gui_keys_remove(&keys, names.front().c_str());
	gui_keys_remove(&keys, names[inventory_count / 2].c_str());
	gui_keys_remove(&keys, names.back().c_str());
	EXPECT_EQ(keys.count, inventory_count - 3);
	EXPECT_FALSE(gui_keys_contains(&keys, names.front().c_str()));
	EXPECT_FALSE(gui_keys_contains(&keys,
		names[inventory_count / 2].c_str()));
	EXPECT_FALSE(gui_keys_contains(&keys, names.back().c_str()));
	EXPECT_TRUE(gui_keys_contains(&keys,
		names[inventory_count - 2].c_str()));
	gui_keys_clear(&keys);
}

TEST(GuiModelAdditions, CopiesSourcesAndKeepsOptionsWithTheRightFile)
{
	gui_additions additions{};
	char source[] = "data/first.txt";
	ASSERT_EQ(gui_additions_add(&additions, source,
		PUBLISHER_COMPRESSION_NEVER, GUI_HEADER_NEVER), PUBLISHER_OK);
	source[0] = 'X';
	ASSERT_EQ(gui_additions_add(&additions, "second.exe",
		PUBLISHER_COMPRESSION_AUTO), PUBLISHER_OK);
	ASSERT_EQ(gui_additions_add(&additions, "third.txt",
		PUBLISHER_COMPRESSION_AUTO), PUBLISHER_OK);
	ASSERT_EQ(gui_additions_add(&additions, "data/first.txt",
		PUBLISHER_COMPRESSION_AUTO), PUBLISHER_OK);
	ASSERT_EQ(additions.count, 3u);
	EXPECT_STREQ(additions.items[0].source, "data/first.txt");
	EXPECT_EQ(additions.items[0].compression, PUBLISHER_COMPRESSION_NEVER);
	EXPECT_EQ(additions.items[0].header_policy, GUI_HEADER_NEVER);
	gui_additions_remove(&additions, "second.exe");
	ASSERT_EQ(additions.count, 2u);
	EXPECT_STREQ(additions.items[1].source, "third.txt");
	EXPECT_EQ(additions.items[1].compression, PUBLISHER_COMPRESSION_AUTO);
	EXPECT_EQ(additions.items[1].header_policy, GUI_HEADER_AUTO);
	EXPECT_FALSE(gui_additions_contains(&additions, "second.exe"));
	gui_additions_clear(&additions);
	EXPECT_EQ(additions.items, nullptr);
	EXPECT_EQ(additions.count, 0u);
	EXPECT_EQ(additions.capacity, 0u);
}

TEST(GuiModelAdditions, InvalidOptionsLeaveCollectionUnchanged)
{
	gui_additions additions{};
	EXPECT_EQ(gui_additions_add(&additions, "file",
		PUBLISHER_COMPRESSION_DEFAULT), PUBLISHER_INVALID);
	EXPECT_EQ(gui_additions_add(&additions, nullptr,
		PUBLISHER_COMPRESSION_AUTO), PUBLISHER_INVALID);
	EXPECT_EQ(gui_additions_add(&additions, "",
		PUBLISHER_COMPRESSION_NEVER), PUBLISHER_INVALID);
	EXPECT_EQ(gui_additions_add(&additions, "file",
		PUBLISHER_COMPRESSION_AUTO, 2), PUBLISHER_INVALID);
	EXPECT_EQ(additions.count, 0u);
	gui_additions_clear(&additions);
}

TEST(GuiModelAdditions, HeaderPolicySurvivesRemovalAndDefaultInitialization)
{
	gui_add_request omitted = {"first.bin",
		PUBLISHER_COMPRESSION_AUTO};
	EXPECT_EQ(omitted.header_policy, GUI_HEADER_AUTO);
	gui_additions additions{};
	ASSERT_EQ(gui_additions_add(&additions, "first.bin",
		PUBLISHER_COMPRESSION_AUTO), PUBLISHER_OK);
	ASSERT_EQ(gui_additions_add(&additions, "second.bin",
		PUBLISHER_COMPRESSION_AUTO, GUI_HEADER_NEVER), PUBLISHER_OK);
	gui_additions_remove(&additions, "first.bin");
	ASSERT_EQ(additions.count, 1u);
	EXPECT_STREQ(additions.items[0].source, "second.bin");
	EXPECT_EQ(additions.items[0].header_policy, GUI_HEADER_NEVER);
	gui_additions_clear(&additions);
}

TEST(GuiModelFilter, MatchesAsciiCaseWithoutChangingUtf8Names)
{
	const char *value = "data/caf\xc3\xa9/COSTUME.texture";
	EXPECT_TRUE(gui_filter_matches(value, ""));
	EXPECT_TRUE(gui_filter_matches(value, "costume.TEXTURE"));
	EXPECT_TRUE(gui_filter_matches(value, "CAF\xc3\xa9"));
	EXPECT_FALSE(gui_filter_matches(value, "plugins"));
	EXPECT_STREQ(value, "data/caf\xc3\xa9/COSTUME.texture");
}

TEST(GuiModelVersions, FullIdentityKeysDistinguishVersionsAcrossReordering)
{
	std::string first(128, 'a');
	std::string second = first;
	second[127] = 'b';
	char *first_key = gui_version_key("bin/file.txt", first.c_str());
	char *second_key = gui_version_key("bin/file.txt", second.c_str());
	ASSERT_NE(first_key, nullptr);
	ASSERT_NE(second_key, nullptr);
	EXPECT_STRNE(first_key, second_key);
	gui_keys keys{};
	ASSERT_EQ(gui_keys_add(&keys, first_key), PUBLISHER_OK);
	const char *visible[] = {second_key, first_key};
	EXPECT_FALSE(gui_keys_contains(&keys, visible[0]));
	EXPECT_TRUE(gui_keys_contains(&keys, visible[1]));
	EXPECT_EQ(gui_keys_hidden(&keys, visible, 2), 0u);
	free(first_key);
	free(second_key);
	gui_keys_clear(&keys);
}

TEST(GuiModelVersions, MarkersUseMetadataHalfAndExtendForDistinctCollisions)
{
	std::string first(64, 'a');
	first += "0123456789ab" + std::string(52, '0');
	std::string second = first;
	second[64 + 13] = '1';
	std::string third = first;
	third[64] = 'f';
	const char *alone[] = {first.c_str(), first.c_str(), third.c_str()};
	char marker[65] = {};
	gui_version_marker(first.c_str(), alone, 3, marker);
	EXPECT_STREQ(marker, "0123456789ab");
	const char *colliding[] = {
		first.c_str(), second.c_str(), third.c_str()
	};
	gui_version_marker(first.c_str(), colliding, 3, marker);
	EXPECT_EQ(strlen(marker), 14u);
	EXPECT_EQ(std::string(marker), first.substr(64, 14));
	char other[65] = {};
	gui_version_marker(second.c_str(), colliding, 3, other);
	EXPECT_STRNE(marker, other);
	EXPECT_EQ(first.substr(0, 64), std::string(64, 'a'));
	gui_version_marker("invalid", nullptr, 0, marker);
	EXPECT_STREQ(marker, "");
}

TEST(GuiModelReview, OnlySameWorkspaceNameAndDraftRevisionRemainReviewed)
{
	gui_review review{};
	char workspace[] = "/workspace/one";
	char name[] = "release-one";
	ASSERT_EQ(gui_review_set(&review, workspace, name, 7), PUBLISHER_OK);
	workspace[1] = 'X';
	name[0] = 'X';
	EXPECT_TRUE(gui_review_matches(&review, "/workspace/one",
		"release-one", 7));
	EXPECT_FALSE(gui_review_matches(&review, "/workspace/two",
		"release-one", 7));
	EXPECT_FALSE(gui_review_matches(&review, "/workspace/one",
		"release-two", 7));
	EXPECT_FALSE(gui_review_matches(&review, "/workspace/one",
		"release-one", 8));
	EXPECT_EQ(gui_review_set(&review, nullptr, "release-two", 8),
		PUBLISHER_INVALID);
	EXPECT_TRUE(gui_review_matches(&review, "/workspace/one",
		"release-one", 7));
	gui_review_clear(&review);
	EXPECT_FALSE(gui_review_matches(&review, "/workspace/one",
		"release-one", 7));
	EXPECT_EQ(review.workspace, nullptr);
	EXPECT_EQ(review.name, nullptr);
}

TEST(GuiModelActivity, OwnsPartialOutcomesAndRetryRequiresOriginalContext)
{
	gui_activity activity{};
	char source[] = "/source/one";
	char workspace[] = "/workspace/one";
	char repository[] = "/repository/one";
	char first[] = "data/stored.txt";
	char second[] = "data/failed.txt";
	char third[] = "game.exe";
	char logical[] = "renamed/failed.txt";
	gui_add_result results[3] = {};
	results[0].source = first;
	results[0].compression = PUBLISHER_COMPRESSION_AUTO;
	results[0].state = GUI_ADD_SUCCEEDED;
	results[0].attempted = 1;
	results[1].source = second;
	results[1].name = logical;
	results[1].compression = PUBLISHER_COMPRESSION_NEVER;
	results[1].header_policy = GUI_HEADER_NEVER;
	results[1].state = GUI_ADD_FAILED;
	results[1].attempted = 1;
	results[1].status = PUBLISHER_IO;
	results[1].error.status = PUBLISHER_IO;
	strcpy(results[1].error.message, "Cannot read selected source");
	results[2].source = third;
	results[2].compression = PUBLISHER_COMPRESSION_AUTO;
	results[2].state = GUI_ADD_UNATTEMPTED;
	gui_request request{};
	request.command = GUI_ADD;
	gui_snapshot snapshot{};
	snapshot.command = GUI_ADD;
	snapshot.source = source;
	snapshot.workspace = workspace;
	snapshot.repository = repository;
	snapshot.status = PUBLISHER_IO;
	snapshot.error = results[1].error;
	snapshot.add_results = results;
	snapshot.add_result_count = 3;
	ASSERT_EQ(gui_activity_append(&activity, &request, &snapshot),
		PUBLISHER_OK);
	ASSERT_EQ(activity.count, 1u);
	first[0] = 'X';
	second[0] = 'X';
	third[0] = 'X';
	logical[0] = 'X';
	source[1] = 'X';
	workspace[1] = 'X';
	repository[1] = 'X';
	results[1].error.message[0] = 'X';
	results[1].header_policy = GUI_HEADER_AUTO;
	results[1].compression = PUBLISHER_COMPRESSION_AUTO;
	const gui_activity_record &record = activity.records[0];
	ASSERT_EQ(record.count, 3u);
	EXPECT_STREQ(record.items[1].label, "data/failed.txt");
	EXPECT_STREQ(record.items[1].error.message,
		"Cannot read selected source");
	EXPECT_TRUE(gui_activity_can_retry(&record, "/source/one",
		"/workspace/one", "/repository/one"));
	EXPECT_FALSE(gui_activity_can_retry(&record, "/source/two",
		"/workspace/one", "/repository/one"));
	EXPECT_FALSE(gui_activity_can_retry(&record, "/source/one",
		"/workspace/one", "/repository/public"));
	gui_additions retry{};
	EXPECT_EQ(gui_activity_retry_additions(&record, "/source/one",
		"/workspace/one", "/repository/public", &retry),
		PUBLISHER_INVALID);
	EXPECT_EQ(retry.count, 0u);
	ASSERT_EQ(gui_activity_retry_additions(&record, "/source/one",
		"/workspace/one", "/repository/one", &retry), PUBLISHER_OK);
	ASSERT_EQ(retry.count, 2u);
	EXPECT_STREQ(retry.items[0].source, "data/failed.txt");
	EXPECT_STREQ(retry.items[0].name, "renamed/failed.txt");
	EXPECT_EQ(retry.items[0].compression, PUBLISHER_COMPRESSION_NEVER);
	EXPECT_EQ(retry.items[0].header_policy, GUI_HEADER_NEVER);
	EXPECT_STREQ(retry.items[1].source, "game.exe");
	EXPECT_EQ(retry.items[1].compression, PUBLISHER_COMPRESSION_AUTO);
	EXPECT_EQ(retry.items[1].header_policy, GUI_HEADER_AUTO);
	gui_additions_clear(&retry);
	EXPECT_EQ(retry.items, nullptr);
	EXPECT_EQ(retry.count, 0u);
	EXPECT_NE(gui_activity_retry_additions(&record, "/source/one",
		"/workspace/two", "/repository/one", &retry), PUBLISHER_OK);
	gui_request refresh{};
	refresh.command = GUI_REFRESH;
	gui_snapshot refreshed{};
	refreshed.command = GUI_REFRESH;
	refreshed.status = PUBLISHER_OK;
	ASSERT_EQ(gui_activity_append(&activity, &refresh, &refreshed),
		PUBLISHER_OK);
	ASSERT_GE(activity.count, 1u);
	EXPECT_STREQ(activity.records[0].items[1].label, "data/failed.txt");
	EXPECT_TRUE(gui_activity_can_retry(activity.records, "/source/one",
		"/workspace/one", "/repository/one"));
	gui_activity_clear(&activity);
	EXPECT_EQ(activity.records, nullptr);
	EXPECT_EQ(activity.count, 0u);
}

TEST(GuiModelActivity, RejectedCaptureKeepsTheReviewedRepositoryDestination)
{
	gui_activity activity{};
	char expected[] = "/repository/private";
	gui_request request{};
	request.command = GUI_ADD;
	request.repository = expected;
	gui_snapshot snapshot{};
	snapshot.command = GUI_ADD;
	snapshot.status = PUBLISHER_CONFLICT;
	snapshot.repository = (char *)"/repository/public";
	ASSERT_EQ(gui_activity_append(&activity, &request, &snapshot),
		PUBLISHER_OK);
	expected[1] = 'X';
	ASSERT_EQ(activity.count, 1u);
	EXPECT_STREQ(activity.records[0].repository, "/repository/private");
	EXPECT_FALSE(gui_activity_can_retry(activity.records, "/source",
		"/workspace", "/repository/public"));
	gui_activity_clear(&activity);
}

TEST(GuiModelActivity, CreationCapturesRetryOnlyAfterTheRepositoryWasCreated)
{
	gui_activity activity{};
	gui_request request{};
	request.command = GUI_REPOSITORY_CREATE;
	request.name = "private";
	gui_add_result item{};
	item.source = (char *)"data/failed.texture";
	item.state = GUI_ADD_FAILED;
	gui_snapshot snapshot{};
	snapshot.command = GUI_REPOSITORY_CREATE;
	snapshot.status = PUBLISHER_INTEGRITY;
	snapshot.source = (char *)"/source";
	snapshot.workspace = (char *)"/workspace";
	snapshot.repository = (char *)"/old";
	snapshot.add_results = &item;
	snapshot.add_result_count = 1;
	ASSERT_EQ(gui_activity_append(&activity, &request, &snapshot),
		PUBLISHER_OK);
	EXPECT_FALSE(gui_activity_can_retry(activity.records, "/source",
		"/workspace", "/old"));
	snapshot.repository_created = 1;
	snapshot.repository = (char *)"/workspace/files/private";
	ASSERT_EQ(gui_activity_append(&activity, &request, &snapshot),
		PUBLISHER_OK);
	EXPECT_TRUE(gui_activity_can_retry(activity.records + 1, "/source",
		"/workspace", "/workspace/files/private"));
	gui_activity_clear(&activity);
}

TEST(GuiModelActivity, BatchOutcomesAreRetainedWithoutOfferingCaptureRetry)
{
	gui_activity activity{};
	char first[] = "one.txt";
	char second[] = "two.txt";
	gui_selection_result results[3] = {};
	results[0].name = first;
	results[0].state = GUI_ITEM_SUCCEEDED;
	results[0].attempted = 1;
	results[1].name = second;
	results[1].state = GUI_ITEM_FAILED;
	results[1].attempted = 1;
	results[1].status = PUBLISHER_INTEGRITY;
	results[1].error.status = PUBLISHER_INTEGRITY;
	strcpy(results[1].error.message, "Corrupt exact metadata");
	results[2].name = const_cast<char *>("three.txt");
	results[2].state = GUI_ITEM_UNATTEMPTED;
	gui_request request{};
	request.command = GUI_SELECT_BATCH;
	gui_snapshot snapshot{};
	snapshot.command = GUI_SELECT_BATCH;
	snapshot.status = PUBLISHER_INTEGRITY;
	snapshot.error = results[1].error;
	snapshot.selection_results = results;
	snapshot.selection_result_count = 3;
	ASSERT_EQ(gui_activity_append(&activity, &request, &snapshot),
		PUBLISHER_OK);
	first[0] = 'X';
	second[0] = 'X';
	ASSERT_EQ(activity.count, 1u);
	const auto &record = activity.records[0];
	ASSERT_EQ(record.count, 3u);
	EXPECT_STREQ(record.items[0].label, "one.txt");
	EXPECT_EQ(record.items[0].state, GUI_ADD_SUCCEEDED);
	EXPECT_EQ(record.items[1].state, GUI_ADD_FAILED);
	EXPECT_EQ(record.items[2].state, GUI_ADD_UNATTEMPTED);
	EXPECT_STREQ(record.items[1].error.message, "Corrupt exact metadata");
	EXPECT_FALSE(gui_activity_can_retry(&record, nullptr, nullptr,
		nullptr));
	gui_activity_clear(&activity);
}

TEST(GuiModelActivity, VerificationAndPromotionRetainTheirExactTargets)
{
	gui_activity activity{};
	char verified[] = "release-one";
	gui_request request{};
	request.command = GUI_VERIFY;
	request.release = verified;
	gui_snapshot snapshot{};
	snapshot.command = GUI_VERIFY;
	snapshot.status = PUBLISHER_OK;
	snapshot.verified_local_count = 3;
	ASSERT_EQ(gui_activity_append(&activity, &request, &snapshot),
		PUBLISHER_OK);
	request.release = nullptr;
	ASSERT_EQ(gui_activity_append(&activity, &request, &snapshot),
		PUBLISHER_OK);
	char channel[] = "live";
	char promoted[] = "release-two";
	request = {};
	request.command = GUI_CHANNEL_SET;
	request.name = channel;
	request.release = promoted;
	snapshot.command = GUI_CHANNEL_SET;
	ASSERT_EQ(gui_activity_append(&activity, &request, &snapshot),
		PUBLISHER_OK);
	verified[0] = 'X';
	channel[0] = 'X';
	promoted[0] = 'X';
	ASSERT_EQ(activity.count, 3u);
	EXPECT_STREQ(activity.records[0].target, "release-one");
	EXPECT_STREQ(activity.records[1].target, "Current draft");
	EXPECT_STREQ(activity.records[2].target, "live -> release-two");
	EXPECT_EQ(activity.records[0].verified_local_count, 3u);
	gui_activity_clear(&activity);
}

TEST(GuiModelActivity, DestinationOperationsOwnTheirExactArchiveTargets)
{
	gui_activity activity{};
	char archive[] = "piggs/private.hogg";
	gui_request request{};
	request.archive = archive;
	gui_snapshot snapshot{};
	for (gui_command command : {GUI_ARCHIVE_ADD, GUI_ARCHIVE_REMOVE,
		GUI_SELECT_DESTINATION}) {
		request.command = snapshot.command = command;
		ASSERT_EQ(gui_activity_append(&activity, &request, &snapshot),
			PUBLISHER_OK);
	}
	archive[0] = 'X';
	ASSERT_EQ(activity.count, 3u);
	for (size_t i = 0; i < activity.count; ++i)
		EXPECT_STREQ(activity.records[i].target, "piggs/private.hogg");
	request.archive = nullptr;
	ASSERT_EQ(gui_activity_append(&activity, &request, &snapshot),
		PUBLISHER_OK);
	EXPECT_STREQ(activity.records[3].target, "Loose files");
	gui_activity_clear(&activity);
}

}
