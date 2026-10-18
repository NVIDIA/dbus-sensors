#pragma once

/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
 * All rights reserved. SPDX-License-Identifier: Apache-2.0
 *
 * mmap reader for /tmp/Sensors.shm. Mapping is lazy so satellitesensor
 * can start before the vHMC writer creates a ready header.
 */

#include "vHMCShmLayout.hpp"

#include <sys/types.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace vhmc_shm
{

inline constexpr std::chrono::milliseconds mapRetryInterval{500};

// The writer rewrites every configured record on each poll (1 s), with
// available=0 when its own source read fails, so a record that has not
// changed for this long belongs to a writer that still holds its lock but has
// stopped making progress (a hung D-Bus call, SIGSTOP, a frozen cgroup). Same
// default as the POC vhmc-shm-reader (UnavailableThresholdMs).
inline constexpr std::chrono::milliseconds defaultStaleTimeout{10000};

// Change-based staleness for one record. Only compares the writer's own
// fields for change (seq, lastUpdated) and measures age on the reader's
// steady_clock, so a wall-clock step on the host or in the container (which
// keeps CAP_SYS_TIME) can neither fake nor hide staleness. Tested directly so
// the reader does not grow a fake clock.
class RecordFreshness
{
    uint32_t lastSeq = 0;
    uint64_t lastStamp = 0;
    std::chrono::steady_clock::time_point lastChange;
    bool seen = false;

  public:
    // True once the record is unchanged for longer than timeout. A zero or
    // negative timeout disables the check.
    bool isStale(uint32_t seq, uint64_t stamp,
                 std::chrono::milliseconds timeout,
                 std::chrono::steady_clock::time_point now)
    {
        if (!seen || seq != lastSeq || stamp != lastStamp)
        {
            seen = true;
            lastSeq = seq;
            lastStamp = stamp;
            lastChange = now;
            return false;
        }
        return timeout.count() > 0 && now - lastChange > timeout;
    }
};
inline constexpr std::chrono::seconds writerWaitLogAfter{60};
inline constexpr std::chrono::seconds writerWaitLogEvery{600};

// Wait-log cadence. Tested directly so the reader does not grow a fake clock.
inline bool shouldLogWriterWait(std::chrono::seconds waited,
                                std::chrono::steady_clock::time_point lastLog,
                                std::chrono::steady_clock::time_point now)
{
    if (waited < writerWaitLogAfter)
    {
        return false;
    }
    if (lastLog != std::chrono::steady_clock::time_point{} &&
        now - lastLog < writerWaitLogEvery)
    {
        return false;
    }
    return true;
}

class vHMCShmReader
{
    int fd = -1;
    uint8_t* mapBase = nullptr;
    size_t mapSize = 0;
    ShmHeader* header = nullptr;
    SensorRecord* records = nullptr;
    uint32_t mappedEpoch = 0;
    bool seenWriter = false;
    bool fileMissingLogged = false;
    bool waitLogEmitted = false;
    dev_t lastFailDev = 0;
    ino_t lastFailIno = 0;
    off_t lastFailSize = -1;
    std::chrono::steady_clock::time_point retryMapAfter;
    std::chrono::steady_clock::time_point waitUnreadySince;
    std::chrono::steady_clock::time_point lastWaitLog;
    std::string shmPath;
    // One entry per mapped record; reset whenever the file is (re)mapped.
    std::vector<RecordFreshness> freshness;

    void unmap();
    bool tryMap();
    bool ensureMapped();
    void maybeLogWriterWait();

  public:
    explicit vHMCShmReader(const std::string& path = {});
    ~vHMCShmReader();

    vHMCShmReader(const vHMCShmReader&) = delete;
    vHMCShmReader& operator=(const vHMCShmReader&) = delete;
    vHMCShmReader(vHMCShmReader&&) = delete;
    vHMCShmReader& operator=(vHMCShmReader&&) = delete;

    // staleTimeout: return SensorError::Stale once the record has not been
    // rewritten for this long; zero disables the check.
    SensorError readSensor(
        SensorId id, SensorRecord& outRecord,
        std::chrono::milliseconds staleTimeout = defaultStaleTimeout);
    bool hasSeenWriter() const;
    uint32_t currentEpoch() const;
};

} // namespace vhmc_shm
