/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION &
 * AFFILIATES. All rights reserved. SPDX-License-Identifier: Apache-2.0
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
#pragma once

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <system_error>

inline constexpr auto leakLatchDir = "/var/lib/leak-detect";

/* Both leak daemons are installed and both scan the same directory, so each
 * latch records the daemon that wrote it and a prune pass skips the others.
 */
inline constexpr auto discreteLeakLatchOwner = "discreteleakdetectsensor";
inline constexpr auto analogLeakLatchOwner = "leakdetectsensor";

inline bool syncLeakLatchDir(const char* dir)
{
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
    int fd = ::open(dir, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
    {
        return false;
    }
    if (::fsync(fd) < 0)
    {
        ::close(fd);
        return false;
    }
    ::close(fd);
    return true;
}

/* An empty owner is a latch with none recorded; nullopt is a latch that could
 * not be read at all, which a prune pass must not treat as unowned.
 */
inline std::optional<std::string> readLeakLatchOwner(
    const std::filesystem::path& latch)
{
    std::ifstream in(latch);
    if (!in.is_open())
    {
        std::cerr << "Failed to open leak latch " << latch << "\n";
        return std::nullopt;
    }

    std::string owner;
    std::getline(in, owner);
    if (in.bad())
    {
        std::cerr << "Failed to read leak latch owner from " << latch << "\n";
        return std::nullopt;
    }
    return owner;
}

/* Assert or clear the persistent latch for one detector.
 *
 * Read by phosphor-state-manager and x86-power-control before powering the
 * host on, which happens before this daemon is configured and can answer on
 * D-Bus. writeFailed throttles the error log to one line per transition.
 */
inline void writeLeakLatch(const std::string& name, bool latchWanted,
                           bool& writeFailed, const std::string& owner,
                           const char* dir = leakLatchDir)
{
    const std::filesystem::path latch = std::filesystem::path(dir) / name;

    std::error_code ec;
    const bool present = std::filesystem::exists(latch, ec);

    /* Retry when the latch is wanted and present but its last write or sync
     * failed: the file existing is not proof that it reached the flash.
     */
    if (latchWanted == present && !(latchWanted && writeFailed))
    {
        return;
    }

    if (!latchWanted)
    {
        if (!std::filesystem::remove(latch, ec) && ec)
        {
            std::cerr << "Failed to clear leak latch " << latch << ": "
                      << ec.message() << "\n";
            return;
        }
        syncLeakLatchDir(dir);
        return;
    }

    std::filesystem::create_directories(dir, ec);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
    int fd = ::open(latch.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC,
                    S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH);
    if (fd < 0)
    {
        if (!writeFailed)
        {
            writeFailed = true;
            std::cerr << "Failed to write leak latch " << latch << "\n";
        }
        return;
    }

    const std::string record = owner + "\n";
    if (::write(fd, record.c_str(), record.size()) !=
        static_cast<ssize_t>(record.size()))
    {
        ::close(fd);
        if (!writeFailed)
        {
            writeFailed = true;
            std::cerr << "Failed to write leak latch owner to " << latch
                      << "\n";
        }
        return;
    }

    if (::fsync(fd) < 0)
    {
        ::close(fd);
        if (!writeFailed)
        {
            writeFailed = true;
            std::cerr << "Failed to sync leak latch " << latch << "\n";
        }
        return;
    }

    ::close(fd);

    if (!syncLeakLatchDir(dir))
    {
        if (!writeFailed)
        {
            writeFailed = true;
            std::cerr << "Failed to sync leak latch directory " << dir << "\n";
        }
        return;
    }

    writeFailed = false;
}

/* Drop latches that no live detector owns.
 *
 * A detector removed from the configuration, a renamed hwmon attribute or a
 * stray file would otherwise refuse power on forever.
 *
 * The detector set must be the settled one. EntityManager publishes
 * configurations incrementally, so an early pass sees a subset, and a latch
 * pruned against that subset is the evidence the boot after a reset needs.
 * Callers reach this through schedulePruneOrphanLeakLatches; an empty set is
 * refused here as well, since it is never evidence of an orphan. A latch left
 * behind by a detector that is gone for good refuses power on until it is
 * removed by hand, which is the safe way to be wrong here.
 */
template <typename Container>
inline void pruneOrphanLeakLatches(const Container& liveNames,
                                   const std::string& owner,
                                   const char* dir = leakLatchDir)
{
    if (liveNames.empty())
    {
        return;
    }

    std::error_code ec;
    std::filesystem::directory_iterator it(dir, ec);
    if (ec)
    {
        return;
    }

    bool removed = false;
    for (const auto& entry : it)
    {
        const std::string latchName = entry.path().filename().string();
        if (liveNames.find(latchName) != liveNames.end())
        {
            continue;
        }

        const std::optional<std::string> latchOwner =
            readLeakLatchOwner(entry.path());
        if (!latchOwner)
        {
            continue;
        }
        if (!latchOwner->empty() && *latchOwner != owner)
        {
            continue;
        }

        if (!std::filesystem::remove(entry.path(), ec))
        {
            std::cerr << "Failed to remove leak latch " << latchName << ": "
                      << ec.message() << "\n";
            continue;
        }
        removed = true;
        std::cerr << "Removed leak latch with no detector: " << latchName
                  << "\n";
    }

    if (removed)
    {
        syncLeakLatchDir(dir);
    }
}

/* Prune once the configuration has settled.
 *
 * Each pass restarts the timer, so the prune runs against the last set seen
 * after the passes stop rather than against whatever EntityManager had
 * published when the daemon first looked. Pruning late costs nothing: a latch
 * is read early in the next boot, so a sweep can only ever help a later one.
 */
inline constexpr auto leakLatchSettleSeconds = 30;

template <typename Timer, typename Container>
inline void schedulePruneOrphanLeakLatches(
    Timer& timer, const Container& liveNames, const std::string& owner,
    const char* dir = leakLatchDir)
{
    auto names = std::make_shared<std::set<std::string>>(liveNames.begin(),
                                                         liveNames.end());
    timer.expires_after(std::chrono::seconds(leakLatchSettleSeconds));
    timer.async_wait([names, owner, dir](const auto& ec) {
        if (ec)
        {
            return;
        }
        pruneOrphanLeakLatches(*names, owner, dir);
    });
}
