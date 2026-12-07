/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION &
 * AFFILIATES. All rights reserved. SPDX-License-Identifier: Apache-2.0
 */
#include "OpenOCDLauncher.hpp"

#include <unistd.h>

#include <sdbusplus/message/native_types.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using openocd_launcher::boardFiles;
using openocd_launcher::boardName;
using openocd_launcher::cpuCount;
using openocd_launcher::ManagedObjects;
using openocd_launcher::productNames;
using openocd_launcher::selectBoard;

namespace
{

constexpr auto fruInterface = "xyz.openbmc_project.FruDevice";
constexpr auto cpuInterface = "xyz.openbmc_project.Inventory.Item.Cpu";

const std::vector<std::string> forkBoards = {
    "grace-c1.cfg",   "grace-c2.cfg",   "vera-e5010.cfg",  "vera-e5020.cfg",
    "vera-p5035.cfg", "vera-pg558.cfg", "vera-pg558x2.cfg"};

} // namespace

TEST(BoardName, CutsRevisionAndLowercases)
{
    EXPECT_EQ(boardName("P5035-A02"), "p5035");
    EXPECT_EQ(boardName("PG558"), "pg558");
    EXPECT_EQ(boardName(" PG558 "), "pg558");
    EXPECT_EQ(boardName(""), "");
}

TEST(ProductNames, ReadsFruBoardProductNames)
{
    ManagedObjects frus = {
        {sdbusplus::object_path("/xyz/openbmc_project/FruDevice/P3809"),
         {{fruInterface, {{"BOARD_PRODUCT_NAME", "P3809"}, {"BUS", ""}}}}},
        {sdbusplus::object_path("/xyz/openbmc_project/FruDevice/PG558"),
         {{fruInterface, {{"BOARD_PRODUCT_NAME", "PG558"}}}}},
        {sdbusplus::object_path("/xyz/openbmc_project/FruDevice/PG558_0"),
         {{fruInterface, {{"BOARD_PRODUCT_NAME", "PG558"}}}}}};
    EXPECT_EQ(productNames(frus),
              (std::vector<std::string>{"P3809", "PG558", "PG558"}));
}

TEST(ProductNames, SkipsObjectsWithoutABoardName)
{
    ManagedObjects frus = {
        {sdbusplus::object_path("/xyz/openbmc_project/FruDevice/1"),
         {{fruInterface, {{"PRODUCT_PRODUCT_NAME", "X"}}}}},
        {sdbusplus::object_path("/xyz/openbmc_project/FruDevice/2"),
         {{"org.freedesktop.DBus.Properties", {}}}}};
    EXPECT_TRUE(productNames(frus).empty());
    EXPECT_TRUE(productNames({}).empty());
}

TEST(CpuCount, CountsCpuRecordsUnderSystemCpu)
{
    ManagedObjects inventory = {
        {sdbusplus::object_path(
             "/xyz/openbmc_project/inventory/system/cpu/CPU_0"),
         {{cpuInterface, {}}}},
        {sdbusplus::object_path(
             "/xyz/openbmc_project/inventory/system/cpu/CPU_1"),
         {{cpuInterface, {}}, {"xyz.openbmc_project.Inventory.Item", {}}}},
        // Not a CPU record.
        {sdbusplus::object_path(
             "/xyz/openbmc_project/inventory/system/cpu/CPU_0/Core_0"),
         {{"xyz.openbmc_project.Inventory.Item.CpuCore", {}}}},
        // A CPU interface outside .../system/cpu/.
        {sdbusplus::object_path(
             "/xyz/openbmc_project/inventory/system/board/CPU"),
         {{cpuInterface, {}}}}};
    EXPECT_EQ(cpuCount(inventory), 2U);
    EXPECT_EQ(cpuCount({}), 0U);
}

TEST(BoardFiles, ListsTheDirectory)
{
    auto dir = std::filesystem::temp_directory_path() /
               ("openocd-launcher-test-" + std::to_string(getpid()));
    std::filesystem::create_directories(dir);
    std::ofstream(dir / "vera-pg558.cfg").put('\n');
    std::ofstream(dir / "vera-pg558x2.cfg").put('\n');
    std::filesystem::create_directory(dir / "vera-p5035.cfg");
    std::filesystem::create_symlink("vera-pg558.cfg", dir / "link-pg558.cfg");
    std::filesystem::create_symlink("missing.cfg", dir / "dangling-e5010.cfg");

    auto files = boardFiles(dir);
    std::ranges::sort(files);
    // Directories and dangling links are skipped; links to files count.
    EXPECT_EQ(files,
              (std::vector<std::string>{"link-pg558.cfg", "vera-pg558.cfg",
                                        "vera-pg558x2.cfg"}));

    std::filesystem::remove_all(dir);
    EXPECT_TRUE(boardFiles(dir).empty());
}

TEST(SelectBoard, TwoCpuBoardsPickTheX2File)
{
    EXPECT_EQ(selectBoard({"P3809", "PG558", "PG558"}, 2, forkBoards),
              "vera-pg558x2.cfg");
}

TEST(SelectBoard, OneCpuBoardPicksThePlainFile)
{
    EXPECT_EQ(selectBoard({"P3809", "PG558"}, 1, forkBoards), "vera-pg558.cfg");
}

TEST(SelectBoard, FallsBackToThePlainFile)
{
    EXPECT_EQ(selectBoard({"P5035-A02"}, 2, forkBoards), "vera-p5035.cfg");
    EXPECT_EQ(selectBoard({"P5035-A02"}, 1, forkBoards), "vera-p5035.cfg");
}

TEST(SelectBoard, PrefersTheCpuCountFile)
{
    auto boards = forkBoards;
    boards.emplace_back("vera-p5035x1.cfg");
    EXPECT_EQ(selectBoard({"P5035-A02"}, 1, boards), "vera-p5035x1.cfg");
    EXPECT_EQ(selectBoard({"P5035-A02"}, 2, boards), "vera-p5035.cfg");
}

TEST(SelectBoard, SkipsEmptyNames)
{
    EXPECT_EQ(selectBoard({"", "P5035-A02", ""}, 2, forkBoards),
              "vera-p5035.cfg");
}

TEST(SelectBoard, NoCpusFails)
{
    auto board = selectBoard({"PG558"}, 0, forkBoards);
    ASSERT_FALSE(board);
    EXPECT_EQ(board.error(), "no Cpu inventory");
}

TEST(SelectBoard, UnknownBoardFails)
{
    auto board = selectBoard({"PG568", "P3809"}, 2, forkBoards);
    ASSERT_FALSE(board);
    EXPECT_EQ(board.error(),
              "no board file for boards [p3809 pg568] with 2 CPUs");
}

TEST(SelectBoard, TwoMatchingBoardsFail)
{
    auto board = selectBoard({"PG558", "P5035-A02"}, 2, forkBoards);
    ASSERT_FALSE(board);
    EXPECT_EQ(board.error(),
              "ambiguous board files [vera-p5035.cfg vera-pg558x2.cfg]");
}

TEST(SelectBoard, OneFileMatchedByTwoBoardsIsNotAmbiguous)
{
    // "-pg558x2.cfg" is pg558's two-CPU suffix and pg558x2's plain one.
    EXPECT_EQ(selectBoard({"PG558", "PG558X2"}, 2, {"vera-pg558x2.cfg"}),
              "vera-pg558x2.cfg");
}

TEST(SelectBoard, TwoFilesForOneBoardFail)
{
    auto boards = forkBoards;
    boards.emplace_back("grace-pg558.cfg");
    EXPECT_FALSE(selectBoard({"PG558"}, 1, boards));
}

TEST(SelectBoard, NoBoardFilesFail)
{
    EXPECT_FALSE(selectBoard({"PG558"}, 1, {}));
}
