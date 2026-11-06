// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
// All rights reserved.

#include "LeakLatch.hpp"

#include <unistd.h>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>

#include <gtest/gtest.h>

namespace
{

namespace fs = std::filesystem;

constexpr auto owner = "test-leak-daemon";

size_t countLines(const std::string& haystack, const std::string& needle)
{
    size_t count = 0;
    for (size_t at = haystack.find(needle); at != std::string::npos;
         at = haystack.find(needle, at + needle.size()))
    {
        count++;
    }
    return count;
}

/* The helpers take the latch directory so these run in a private temporary
 * one. Pointing them at /var/lib/leak-detect would delete the latches that
 * refuse power on after a leak.
 */
class LeakLatchTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        dir = fs::temp_directory_path() /
              ("leak-latch-test-" + std::to_string(::getpid()));
        fs::remove_all(dir);
        fs::create_directories(dir);
        dirStr = dir.string();
    }

    void TearDown() override
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }

    bool latchExists(const std::string& name) const
    {
        std::error_code ec;
        return fs::exists(dir / name, ec);
    }

    const char* latchDir() const
    {
        return dirStr.c_str();
    }

    void setDir(const fs::path& path)
    {
        dir = path;
        dirStr = dir.string();
    }

    fs::path dir;
    std::string dirStr;
};

TEST_F(LeakLatchTest, AssertsAndClearsLatch)
{
    const std::string name = "test_leakage_assert";
    bool writeFailed = false;

    writeLeakLatch(name, true, writeFailed, owner, latchDir());
    EXPECT_TRUE(latchExists(name));
    EXPECT_FALSE(writeFailed);

    writeLeakLatch(name, false, writeFailed, owner, latchDir());
    EXPECT_FALSE(latchExists(name));
}

TEST_F(LeakLatchTest, AssertingTwiceIsIdempotent)
{
    const std::string name = "test_leakage_idempotent";
    bool writeFailed = false;

    writeLeakLatch(name, true, writeFailed, owner, latchDir());
    writeLeakLatch(name, true, writeFailed, owner, latchDir());
    EXPECT_TRUE(latchExists(name));
    EXPECT_FALSE(writeFailed);
}

TEST_F(LeakLatchTest, ClearingAnAbsentLatchIsANoOp)
{
    const std::string name = "test_leakage_absent";
    bool writeFailed = false;

    writeLeakLatch(name, false, writeFailed, owner, latchDir());
    EXPECT_FALSE(latchExists(name));
}

TEST_F(LeakLatchTest, LatchRecordsItsOwner)
{
    const std::string name = "test_leakage_owner";
    bool writeFailed = false;

    writeLeakLatch(name, true, writeFailed, owner, latchDir());
    ASSERT_TRUE(latchExists(name));
    EXPECT_EQ(readLeakLatchOwner(dir / name), owner);
}

TEST_F(LeakLatchTest, PruneRemovesOnlyUnknownDetectors)
{
    const std::string live = "test_leakage_live";
    const std::string orphan = "test_leakage_orphan";

    bool writeFailed = false;
    writeLeakLatch(live, true, writeFailed, owner, latchDir());
    writeLeakLatch(orphan, true, writeFailed, owner, latchDir());
    ASSERT_TRUE(latchExists(live));
    ASSERT_TRUE(latchExists(orphan));

    pruneOrphanLeakLatches(std::set<std::string>{live}, owner, latchDir());

    EXPECT_TRUE(latchExists(live));
    EXPECT_FALSE(latchExists(orphan));
}

/* Both leak daemons prune the same directory with only their own detector
 * names, so one must not delete the other's live latch.
 */
TEST_F(LeakLatchTest, PruneKeepsAnotherDaemonsLatch)
{
    const std::string mine = "test_leakage_mine";
    const std::string theirs = "test_leakage_theirs";

    bool writeFailed = false;
    writeLeakLatch(mine, true, writeFailed, owner, latchDir());
    writeLeakLatch(theirs, true, writeFailed, "other-leak-daemon", latchDir());
    ASSERT_TRUE(latchExists(theirs));

    pruneOrphanLeakLatches(std::set<std::string>{mine}, owner, latchDir());

    EXPECT_TRUE(latchExists(mine));
    EXPECT_TRUE(latchExists(theirs));
}

TEST_F(LeakLatchTest, PruneOnMissingDirectoryDoesNotThrow)
{
    EXPECT_NO_THROW(
        pruneOrphanLeakLatches(std::set<std::string>{}, owner, latchDir()));
}

/* createSensors runs once before EntityManager publishes the configuration, so
 * the detector set is empty on that pass. Pruning there deleted every latch on
 * each boot and let a leaking host power on.
 */
TEST_F(LeakLatchTest, PruneWithNoDetectorsKeepsLatches)
{
    const std::string latched = "test_leakage_before_config";

    bool writeFailed = false;
    writeLeakLatch(latched, true, writeFailed, owner, latchDir());
    ASSERT_TRUE(latchExists(latched));

    pruneOrphanLeakLatches(std::set<std::string>{}, owner, latchDir());

    EXPECT_TRUE(latchExists(latched));
}

/* An unwritable directory must leave writeFailed set, and report it once
 * rather than on every poll.
 */
TEST_F(LeakLatchTest, WriteFailureIsRecordedAndLoggedOnce)
{
    setDir(fs::path("/proc/leak-latch-not-creatable"));
    const std::string name = "test_leakage_unwritable";
    bool writeFailed = false;

    std::ostringstream captured;
    std::streambuf* saved = std::cerr.rdbuf(captured.rdbuf());
    writeLeakLatch(name, true, writeFailed, owner, latchDir());
    const bool firstFailed = writeFailed;
    writeLeakLatch(name, true, writeFailed, owner, latchDir());
    std::cerr.rdbuf(saved);

    EXPECT_TRUE(firstFailed);
    EXPECT_TRUE(writeFailed);
    EXPECT_FALSE(latchExists(name));
    EXPECT_EQ(countLines(captured.str(), "Failed to write leak latch"), 1U);
}

/* The retry itself: a latch whose last write failed is present, so the
 * want == present test alone would skip it forever. It has to be written
 * again, because the file existing is not proof that it reached the flash.
 */
TEST_F(LeakLatchTest, RetriesALatchWhoseWriteFailed)
{
    const std::string name = "test_leakage_retry";
    {
        std::ofstream stale(dir / name);
        stale << "\n";
    }
    ASSERT_TRUE(latchExists(name));
    const std::optional<std::string> staleOwner =
        readLeakLatchOwner(dir / name);
    ASSERT_EQ(staleOwner, "");

    bool writeFailed = true;
    writeLeakLatch(name, true, writeFailed, owner, latchDir());

    EXPECT_FALSE(writeFailed);
    EXPECT_EQ(readLeakLatchOwner(dir / name), owner);
}

/* The other side of that test: a latch known durable is left alone, so an
 * armed detector does not rewrite it on every poll.
 */
TEST_F(LeakLatchTest, DoesNotRewriteADurableLatch)
{
    const std::string name = "test_leakage_durable";
    {
        std::ofstream marker(dir / name);
        marker << "untouched\n";
    }

    bool writeFailed = false;
    writeLeakLatch(name, true, writeFailed, owner, latchDir());

    EXPECT_FALSE(writeFailed);
    EXPECT_EQ(readLeakLatchOwner(dir / name), "untouched");
}

/* A latch that cannot be read says nothing about who owns it, so a prune pass
 * has to keep it rather than treat it as unowned and delete the evidence.
 */
TEST_F(LeakLatchTest, PruneKeepsALatchItCannotRead)
{
    const std::string unreadable = "test_leakage_unreadable";
    std::filesystem::create_directory(dir / unreadable);
    ASSERT_TRUE(std::filesystem::exists(dir / unreadable));

    EXPECT_FALSE(readLeakLatchOwner(dir / unreadable).has_value());

    pruneOrphanLeakLatches(std::set<std::string>{"test_leakage_live"}, owner,
                           latchDir());

    EXPECT_TRUE(std::filesystem::exists(dir / unreadable));
}

/* Stands in for boost::asio::steady_timer so the settle behavior can be
 * driven without an io_context. The two asio names are kept verbatim because
 * the production caller is a real steady_timer, so they cannot be camelCase.
 */
class FakeTimer
{
  public:
    // NOLINTNEXTLINE(readability-identifier-naming)
    void expires_after(std::chrono::seconds delay)
    {
        delay_ = delay;
        if (handler_)
        {
            auto canceled = std::move(handler_);
            handler_ = nullptr;
            canceled(std::make_error_code(std::errc::operation_canceled));
        }
    }

    template <typename Handler>
    // NOLINTNEXTLINE(readability-identifier-naming)
    void async_wait(Handler handler)
    {
        handler_ = std::move(handler);
    }

    void fire()
    {
        auto ready = std::move(handler_);
        handler_ = nullptr;
        ready(std::error_code{});
    }

    std::chrono::seconds delay() const
    {
        return delay_;
    }

  private:
    std::chrono::seconds delay_{0};
    std::function<void(const std::error_code&)> handler_;
};

/* EntityManager publishes detectors incrementally. A pass that has seen only
 * the first of them must not prune the second one's latch, which is the
 * evidence the boot after a reset depends on.
 */
TEST_F(LeakLatchTest, PruneWaitsForTheConfigurationToSettle)
{
    const std::string first = "test_leakage_first";
    const std::string late = "test_leakage_late";

    bool writeFailed = false;
    writeLeakLatch(first, true, writeFailed, owner, latchDir());
    writeLeakLatch(late, true, writeFailed, owner, latchDir());
    ASSERT_TRUE(latchExists(first));
    ASSERT_TRUE(latchExists(late));

    FakeTimer timer;
    schedulePruneOrphanLeakLatches(timer, std::set<std::string>{first}, owner,
                                   latchDir());
    EXPECT_EQ(timer.delay(), std::chrono::seconds(leakLatchSettleSeconds));

    EXPECT_TRUE(latchExists(first));
    EXPECT_TRUE(latchExists(late));

    schedulePruneOrphanLeakLatches(timer, std::set<std::string>{first, late},
                                   owner, latchDir());
    timer.fire();

    EXPECT_TRUE(latchExists(first));
    EXPECT_TRUE(latchExists(late));
}

/* Once settled, a latch with no detector behind it is still swept.
 */
TEST_F(LeakLatchTest, PruneRunsOnceTheConfigurationSettles)
{
    const std::string live = "test_leakage_settled_live";
    const std::string orphan = "test_leakage_settled_orphan";

    bool writeFailed = false;
    writeLeakLatch(live, true, writeFailed, owner, latchDir());
    writeLeakLatch(orphan, true, writeFailed, owner, latchDir());

    FakeTimer timer;
    schedulePruneOrphanLeakLatches(timer, std::set<std::string>{live}, owner,
                                   latchDir());
    timer.fire();

    EXPECT_TRUE(latchExists(live));
    EXPECT_FALSE(latchExists(orphan));
}

} // namespace
