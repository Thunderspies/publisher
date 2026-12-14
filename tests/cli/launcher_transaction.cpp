#include "../support.hpp"
#include "../../launcher/state.h"
#include "../../launcher/transaction.h"

#include <gtest/gtest.h>

namespace {

class LauncherTransaction : public testing::Test {
protected:
	publisher_test::TemporaryDirectory temp;
	publisher_error error{};
	pl_fs *fs = nullptr;
	pl_transaction *transaction = nullptr;
	publisher_release *target = nullptr;
	char identity[128]{};

	void SetUp() override
	{
		ASSERT_EQ(pl_fs_open(temp.path.u8string().c_str(), 0, &fs,
			&error), PUBLISHER_OK) << error.message;
		ASSERT_EQ(pl_fs_identity(fs, identity, &error), PUBLISHER_OK)
			<< error.message;
		ASSERT_EQ(pl_fs_lock(fs, &error), PUBLISHER_OK)
			<< error.message;
		pl_inventory base{};
		ASSERT_EQ(pl_state_save(fs, identity, &base, &error),
			PUBLISHER_OK) << error.message;
		publisher_release_info info{};
		info.name = "pinned";
		publisher_buffer *bytes = nullptr;
		ASSERT_EQ(publisher_release_encode(&info, &bytes, &error),
			PUBLISHER_OK) << error.message;
		auto status = publisher_release_decode(
			publisher_buffer_data(bytes),
			publisher_buffer_size(bytes), &target, &error);
		publisher_buffer_free(&bytes);
		ASSERT_EQ(status, PUBLISHER_OK) << error.message;
	}

	void TearDown() override
	{
		pl_transaction_close(&transaction);
		publisher_release_free(&target);
		pl_fs_close(&fs);
	}

	void begin()
	{
		ASSERT_EQ(pl_transaction_begin(fs, identity, target,
			&transaction, &error), PUBLISHER_OK) << error.message;
		ASSERT_NE(transaction, nullptr);
	}

	void reopen()
	{
		pl_transaction_close(&transaction);
		ASSERT_EQ(pl_transaction_open(fs, identity, &transaction,
			&error), PUBLISHER_OK) << error.message;
		ASSERT_NE(transaction, nullptr);
	}

	void add(uint32_t phase)
	{
		pl_transaction_operation operation = {};
		operation.kind = PL_TXN_ARCHIVE;
		operation.phase = phase;
		operation.path = "piggs/assets.hogg";
		operation.staged = "stage/assets.hogg";
		operation.identity = "file:1:10";
		operation.old_identity = "file:1:10";
		operation.stamp = "updated";
		operation.old_stamp = "initial";
		operation.prepare_id[3] = 41;
		ASSERT_EQ(pl_transaction_add(transaction, &operation, &error),
			PUBLISHER_OK) << error.message;
	}

	void save_target()
	{
		pl_inventory inventory{};
		inventory.release = target;
		ASSERT_EQ(pl_state_save(pl_transaction_target(transaction),
			identity, &inventory, &error),
			PUBLISHER_OK) << error.message;
	}
};

TEST_F(LauncherTransaction, PinnedSnapshotCanTransferToResumingCaller)
{
	ASSERT_EQ(pl_transaction_begin(fs, identity, target, &transaction,
		&error, false, false), PUBLISHER_OK) << error.message;
	EXPECT_EQ(pl_transaction_release(transaction), nullptr);
	reopen();
	auto *pinned = pl_transaction_take_release(transaction);
	ASSERT_NE(pinned, nullptr);
	EXPECT_EQ(pl_transaction_release(transaction), nullptr);
	pl_transaction_close(&transaction);
	EXPECT_STREQ(publisher_release_info_get(pinned)->name, "pinned");
	publisher_release_free(&pinned);
}

TEST_F(LauncherTransaction, PinsAndReopensDurableWork)
{
	const auto original = publisher_test::read(temp.path / "state.json");
	begin();
	ASSERT_FALSE(std::filesystem::exists(temp.path / "state.json"));
	EXPECT_EQ(publisher_test::read(temp.path /
		"transaction/base/state.json"), original);
	add(PL_TXN_RESERVED);
	ASSERT_EQ(pl_transaction_checkpoint(transaction, &error), PUBLISHER_OK)
		<< error.message;
	add(PL_TXN_READY);
	reopen();
	ASSERT_EQ(pl_transaction_operation_count(transaction), 1u);
	const auto *operation = pl_transaction_operation_at(transaction, 0);
	ASSERT_NE(operation, nullptr);
	EXPECT_EQ(operation->phase, PL_TXN_RESERVED);
	EXPECT_STREQ(operation->path, "piggs/assets.hogg");
	EXPECT_STREQ(operation->stamp, "updated");
	EXPECT_EQ(operation->prepare_id[3], 41);
	const auto *release = pl_transaction_release(transaction);
	ASSERT_NE(release, nullptr);
	EXPECT_STREQ(publisher_release_info_get(release)->name, "pinned");
	EXPECT_EQ(pl_transaction_verify_release(transaction, target, &error),
		PUBLISHER_OK);
	add(PL_TXN_READY);
	EXPECT_EQ(pl_transaction_commit(transaction, &error),
		PUBLISHER_INTEGRITY);
	save_target();
	ASSERT_EQ(pl_transaction_commit(transaction, &error), PUBLISHER_OK)
		<< error.message;
	reopen();
	EXPECT_TRUE(pl_transaction_committed(transaction));
	EXPECT_EQ(pl_transaction_operation_count(transaction), 2u);
	EXPECT_EQ(pl_transaction_discard(&transaction, &error),
		PUBLISHER_INVALID);
	add(PL_TXN_APPLIED);
	save_target();
	ASSERT_EQ(pl_transaction_complete(&transaction, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(transaction, nullptr);
	EXPECT_FALSE(std::filesystem::exists(temp.path / "transaction"));
	pl_inventory completed{};
	EXPECT_EQ(pl_state_load(fs, identity, &completed, &error), PUBLISHER_OK)
		<< error.message;
	ASSERT_NE(completed.release, nullptr);
	EXPECT_STREQ(publisher_release_info_get(completed.release)->name,
		"pinned");
	pl_inventory_free(&completed);
}

TEST_F(LauncherTransaction, IgnoresUnpublishedFrameAndRestoresBase)
{
	const auto original = publisher_test::read(temp.path / "state.json");
	begin();
	add(PL_TXN_RESERVED);
	ASSERT_EQ(pl_transaction_checkpoint(transaction, &error), PUBLISHER_OK)
		<< error.message;
	pl_transaction_close(&transaction);
	publisher_test::write(temp.path / "transaction/journal/frame.next",
		"interrupted");
	reopen();
	EXPECT_EQ(pl_transaction_operation_count(transaction), 1u);
	ASSERT_EQ(pl_transaction_discard(&transaction, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(transaction, nullptr);
	EXPECT_EQ(publisher_test::read(temp.path / "state.json"), original);
	EXPECT_FALSE(std::filesystem::exists(temp.path / "transaction"));
}

TEST_F(LauncherTransaction, RejectsDamagedFrameAndDifferentInstallation)
{
	begin();
	add(PL_TXN_RESERVED);
	ASSERT_EQ(pl_transaction_checkpoint(transaction, &error), PUBLISHER_OK)
		<< error.message;
	pl_transaction_close(&transaction);
	EXPECT_EQ(pl_transaction_open(fs, "different", &transaction, &error),
		PUBLISHER_CONFLICT);
	EXPECT_EQ(transaction, nullptr);
	const auto frame = temp.path /
		"transaction/journal/00000000000000000000";
	publisher_test::write(frame, "damaged");
	EXPECT_EQ(pl_transaction_open(fs, identity, &transaction, &error),
		PUBLISHER_INTEGRITY);
	EXPECT_EQ(transaction, nullptr);
	EXPECT_EQ(publisher_test::read(frame), "damaged");
	EXPECT_TRUE(std::filesystem::exists(
		temp.path / "transaction/base/state.json"));
	EXPECT_FALSE(std::filesystem::exists(temp.path / "state.json"));
}

TEST_F(LauncherTransaction, FinishesDurableTerminalDecisionOnReopen)
{
	begin();
	save_target();
	ASSERT_EQ(pl_transaction_commit(transaction, &error), PUBLISHER_OK)
		<< error.message;
	const auto unexpected = temp.path / "state.json";
	publisher_test::write(unexpected, "unexpected state");
	EXPECT_EQ(pl_transaction_complete(&transaction, &error),
		PUBLISHER_INTEGRITY);
	EXPECT_EQ(transaction, nullptr);
	ASSERT_TRUE(std::filesystem::remove(unexpected));
	ASSERT_EQ(pl_transaction_open(fs, identity, &transaction, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(transaction, nullptr);
	EXPECT_FALSE(std::filesystem::exists(temp.path / "transaction"));
	EXPECT_TRUE(std::filesystem::exists(unexpected));
}

TEST_F(LauncherTransaction, ReopensReplacementRestagedAfterCommit)
{
	begin();
	pl_transaction_operation operation = {};
	operation.kind = PL_TXN_REPLACE;
	operation.phase = PL_TXN_READY;
	operation.path = "game.exe";
	operation.staged = "stage/game.exe";
	operation.identity = "file:1:11";
	ASSERT_EQ(pl_transaction_add(transaction, &operation, &error),
		PUBLISHER_OK);
	save_target();
	ASSERT_EQ(pl_transaction_commit(transaction, &error), PUBLISHER_OK)
		<< error.message;
	operation.identity = "file:1:12";
	ASSERT_EQ(pl_transaction_add(transaction, &operation, &error),
		PUBLISHER_OK);
	ASSERT_EQ(pl_transaction_checkpoint(transaction, &error), PUBLISHER_OK)
		<< error.message;
	reopen();
	ASSERT_TRUE(pl_transaction_committed(transaction));
	ASSERT_EQ(pl_transaction_operation_count(transaction), 2u);
	const auto *current = pl_transaction_operation_at(transaction, 1);
	ASSERT_NE(current, nullptr);
	EXPECT_STREQ(current->identity, "file:1:12");
	EXPECT_STREQ(current->staged, "stage/game.exe");
}

TEST_F(LauncherTransaction, PreservesRepairModeAcrossReopen)
{
	ASSERT_EQ(pl_transaction_begin(fs, identity, target, &transaction,
		&error, true), PUBLISHER_OK) << error.message;
	reopen();
	EXPECT_TRUE(pl_transaction_repair(transaction));
}

} // namespace
