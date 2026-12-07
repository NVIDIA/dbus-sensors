/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION &
 * AFFILIATES. All rights reserved. SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <sdbusplus/message/native_types.hpp>

#include <cstddef>
#include <expected>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace openocd_launcher
{

// Only string properties are read; other types unpack as an empty string.
using ManagedObjects = std::map<
    sdbusplus::object_path,
    std::map<std::string, std::map<std::string, std::variant<std::string>>>>;

/** Board name of a FRU BOARD_PRODUCT_NAME: "P5035-A02" -> "p5035". */
std::string boardName(std::string_view productName);

/** BOARD_PRODUCT_NAME of every FruDevice object. */
std::vector<std::string> productNames(const ManagedObjects& frus);

/** Number of Item.Cpu objects under /xyz/openbmc_project/inventory/system/cpu/.
 */
size_t cpuCount(const ManagedObjects& inventory);

/** File names in dir; empty if it cannot be read. */
std::vector<std::string> boardFiles(const std::filesystem::path& dir);

/**
 * Pick the OpenOCD board file for the FRU product names and the CPU count:
 * the first of "*-<board>x<numCpus>.cfg" and "*-<board>.cfg" among
 * boardFiles. Exactly one file must match over all boards.
 */
std::expected<std::string, std::string> selectBoard(
    const std::vector<std::string>& productNames, size_t numCpus,
    const std::vector<std::string>& boardFiles);

} // namespace openocd_launcher
