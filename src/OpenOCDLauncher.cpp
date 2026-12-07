/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION &
 * AFFILIATES. All rights reserved. SPDX-License-Identifier: Apache-2.0
 */
#include "OpenOCDLauncher.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <iterator>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace openocd_launcher
{

namespace
{

constexpr auto fruInterface = "xyz.openbmc_project.FruDevice";
constexpr auto cpuInterface = "xyz.openbmc_project.Inventory.Item.Cpu";
constexpr std::string_view cpuPath =
    "/xyz/openbmc_project/inventory/system/cpu/";

std::string join(const auto& items)
{
    std::string out;
    for (const auto& item : items)
    {
        out += (out.empty() ? "" : " ") + item;
    }
    return out;
}

} // namespace

std::string boardName(std::string_view productName)
{
    std::string name(productName.substr(0, productName.find('-')));
    std::erase_if(name, [](unsigned char c) { return std::isspace(c); });
    std::ranges::transform(name, name.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return name;
}

std::vector<std::string> productNames(const ManagedObjects& frus)
{
    std::vector<std::string> names;
    for (const auto& [path, interfaces] : frus)
    {
        auto fru = interfaces.find(fruInterface);
        if (fru == interfaces.end())
        {
            continue;
        }
        if (auto name = fru->second.find("BOARD_PRODUCT_NAME");
            name != fru->second.end())
        {
            names.push_back(std::get<std::string>(name->second));
        }
    }
    return names;
}

size_t cpuCount(const ManagedObjects& inventory)
{
    return static_cast<size_t>(
        std::ranges::count_if(inventory, [](const auto& object) {
            return object.first.str.starts_with(cpuPath) &&
                   object.second.contains(cpuInterface);
        }));
}

std::vector<std::string> boardFiles(const std::filesystem::path& dir)
{
    std::vector<std::string> files;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec))
    {
        if (entry.is_regular_file(ec))
        {
            files.push_back(entry.path().filename());
        }
    }
    return files;
}

std::expected<std::string, std::string> selectBoard(
    const std::vector<std::string>& productNames, size_t numCpus,
    const std::vector<std::string>& boardFiles)
{
    if (numCpus == 0)
    {
        return std::unexpected("no Cpu inventory");
    }

    std::set<std::string> boards;
    for (const auto& productName : productNames)
    {
        if (auto board = boardName(productName); !board.empty())
        {
            boards.insert(board);
        }
    }

    std::set<std::string> matches;
    for (const auto& board : boards)
    {
        for (const auto& suffix : {std::format("-{}x{}.cfg", board, numCpus),
                                   std::format("-{}.cfg", board)})
        {
            auto before = matches.size();
            std::ranges::copy_if(
                boardFiles, std::inserter(matches, matches.end()),
                [&suffix](const auto& file) { return file.ends_with(suffix); });
            if (matches.size() != before)
            {
                break;
            }
        }
    }

    if (matches.size() == 1)
    {
        return *matches.begin();
    }
    if (matches.empty())
    {
        return std::unexpected(
            std::format("no board file for boards [{}] with {} CPUs",
                        join(boards), numCpus));
    }
    return std::unexpected(
        std::format("ambiguous board files [{}]", join(matches)));
}

} // namespace openocd_launcher
